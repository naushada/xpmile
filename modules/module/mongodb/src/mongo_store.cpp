#include "mongo_store.hpp"

#include <chrono>

#include <bsoncxx/builder/basic/array.hpp>
#include <bsoncxx/builder/basic/document.hpp>
#include <bsoncxx/builder/basic/kvp.hpp>
#include <bsoncxx/decimal128.hpp>
#include <bsoncxx/json.hpp>
#include <bsoncxx/oid.hpp>
#include <bsoncxx/validate.hpp>
#include <mongocxx/exception/operation_exception.hpp>

namespace ds {
namespace {

using bsoncxx::builder::basic::kvp;
namespace basic = bsoncxx::builder::basic;

struct BadInput : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// ── names ─────────────────────────────────────────────────────────────────────

/// A dotted field path with no empty part and nothing that starts with '$'.
void check_path(const std::string &path) {
  std::size_t start = 0;
  while (true) {
    const std::size_t end = path.find('.', start);
    const std::size_t len =
        (end == std::string::npos ? path.size() : end) - start;
    if (len == 0 || path[start] == '$')
      throw BadInput("bad field name");
    if (end == std::string::npos)
      return;
    start = end + 1;
  }
}

/// Keys of stored documents are plain names.
void check_stored(const Value &v) {
  if (const auto *doc = std::get_if<Document>(&v.v)) {
    for (const auto &[key, child] : *doc) {
      if (key.empty() || key[0] == '$' || key.find('.') != std::string::npos)
        throw BadInput("bad field name");
      check_stored(child);
    }
  } else if (const auto *arr = std::get_if<Array>(&v.v)) {
    for (const auto &child : *arr)
      check_stored(child);
  }
}

// ── Value -> BSON ─────────────────────────────────────────────────────────────

basic::document to_bson(const Document &d);
basic::array to_bson(const Array &a);

/// Call @p put with the BSON form of @p value.
template <typename Put> void with_bson(const Value &value, Put &&put) {
  std::visit(
      [&](const auto &x) {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, std::nullptr_t>) {
          put(bsoncxx::types::b_null{});
        } else if constexpr (std::is_same_v<T, bool>) {
          put(bsoncxx::types::b_bool{x});
        } else if constexpr (std::is_same_v<T, std::int64_t>) {
          put(bsoncxx::types::b_int64{x});
        } else if constexpr (std::is_same_v<T, double>) {
          put(bsoncxx::types::b_double{x});
        } else if constexpr (std::is_same_v<T, std::string>) {
          put(x);
        } else if constexpr (std::is_same_v<T, Timestamp>) {
          put(bsoncxx::types::b_date{std::chrono::milliseconds{x.ms}});
        } else if constexpr (std::is_same_v<T, Decimal>) {
          put(bsoncxx::types::b_decimal128{bsoncxx::decimal128{x.text}});
        } else if constexpr (std::is_same_v<T, Bytes>) {
          put(bsoncxx::types::b_binary{
              bsoncxx::binary_sub_type::k_binary,
              static_cast<std::uint32_t>(x.data.size()), x.data.data()});
        } else if constexpr (std::is_same_v<T, Array>) {
          const auto arr = to_bson(x);
          put(bsoncxx::types::b_array{arr.view()});
        } else {
          const auto doc = to_bson(x);
          put(bsoncxx::types::b_document{doc.view()});
        }
      },
      value.v);
}

void add(basic::document &doc, const std::string &key, const Value &v) {
  with_bson(v, [&](const auto &b) { doc.append(kvp(key, b)); });
}

basic::document to_bson(const Document &d) {
  basic::document out;
  for (const auto &[key, value] : d)
    add(out, key, value);
  return out;
}

basic::array to_bson(const Array &a) {
  basic::array out;
  for (const auto &value : a)
    with_bson(value, [&](const auto &b) { out.append(b); });
  return out;
}

// ── BSON -> Value ─────────────────────────────────────────────────────────────

template <typename Element> Value from_bson(const Element &e);

Document from_bson_document(const bsoncxx::document::view &view) {
  Document out;
  for (const auto &e : view)
    out.emplace(std::string(e.key().data(), e.key().size()), from_bson(e));
  return out;
}

template <typename Element> Value from_bson(const Element &e) {
  switch (e.type()) {
  case bsoncxx::type::k_bool:
    return Value(e.get_bool().value);
  case bsoncxx::type::k_int32:
    return Value(static_cast<std::int64_t>(e.get_int32().value));
  case bsoncxx::type::k_int64:
    return Value(static_cast<std::int64_t>(e.get_int64().value));
  case bsoncxx::type::k_double:
    return Value(e.get_double().value);
  case bsoncxx::type::k_utf8: {
    const auto s = e.get_utf8().value;
    return Value(std::string(s.data(), s.size()));
  }
  case bsoncxx::type::k_oid:
    return Value(e.get_oid().value.to_string());
  case bsoncxx::type::k_date:
    return Value(Timestamp{e.get_date().value.count()});
  case bsoncxx::type::k_decimal128:
    return Value(Decimal{e.get_decimal128().value.to_string()});
  case bsoncxx::type::k_binary: {
    const auto b = e.get_binary();
    return Value(Bytes{{b.bytes, b.bytes + b.size}});
  }
  case bsoncxx::type::k_document:
    return Value(from_bson_document(e.get_document().value));
  case bsoncxx::type::k_array: {
    Array out;
    for (const auto &child : e.get_array().value)
      out.push_back(from_bson(child));
    return Value(std::move(out));
  }
  default:
    return Value(nullptr);
  }
}

// ── filters and changes ───────────────────────────────────────────────────────

/// An id written before this layer is an ObjectId: match both forms.
bool looks_like_object_id(const Value &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  return s && s->size() == 24 &&
         s->find_first_not_of("0123456789abcdef") == std::string::npos;
}

basic::document filter_document(const std::vector<Filter::Condition> &all);

basic::document condition_document(const Filter::Condition &c) {
  check_path(c.field);
  basic::document test;
  if (c.field == "_id" &&
      (c.op == Filter::Op::Equals || c.op == Filter::Op::OneOf ||
       c.op == Filter::Op::NotEqual)) {
    basic::array ids;
    bool any_oid = false;
    for (const auto &v : c.values) {
      with_bson(v, [&](const auto &b) { ids.append(b); });
      if (looks_like_object_id(v)) {
        ids.append(bsoncxx::types::b_oid{
            bsoncxx::oid{std::get<std::string>(v.v)}});
        any_oid = true;
      }
    }
    if (any_oid || c.op == Filter::Op::OneOf) {
      const std::string op = c.op == Filter::Op::NotEqual ? "$nin" : "$in";
      test.append(kvp(op, bsoncxx::types::b_array{ids.view()}));
      basic::document out;
      out.append(kvp(c.field, bsoncxx::types::b_document{test.view()}));
      return out;
    }
  }

  switch (c.op) {
  case Filter::Op::Equals:
    add(test, "$eq", c.values.at(0)); // $eq: never read as an operator
    break;
  case Filter::Op::OneOf:
    add(test, "$in", Value(c.values));
    break;
  case Filter::Op::AtLeast:
    add(test, "$gte", c.values.at(0));
    break;
  case Filter::Op::AtMost:
    add(test, "$lte", c.values.at(0));
    break;
  case Filter::Op::NotEqual:
    add(test, "$ne", c.values.at(0));
    break;
  case Filter::Op::Absent:
    add(test, "$exists", Value(false));
    break;
  case Filter::Op::Element: {
    if (c.element.empty())
      throw BadInput("empty element condition");
    const auto each = filter_document(c.element);
    test.append(kvp("$elemMatch", bsoncxx::types::b_document{each.view()}));
    break;
  }
  }
  basic::document out;
  out.append(kvp(c.field, bsoncxx::types::b_document{test.view()}));
  return out;
}

basic::document filter_document(const std::vector<Filter::Condition> &all) {
  basic::document out;
  if (all.empty())
    return out;
  basic::array list;
  for (const auto &c : all) {
    const auto one = condition_document(c);
    list.append(bsoncxx::types::b_document{one.view()});
  }
  out.append(kvp("$and", bsoncxx::types::b_array{list.view()}));
  return out;
}

bsoncxx::document::value filter_or_throw(const Filter &f) {
  auto doc = filter_document(f.conditions());
  return doc.extract();
}

/// True if one path is the other, or lies inside it.
bool overlaps(const std::string &a, const std::string &b) {
  const std::string &shorter = a.size() <= b.size() ? a : b;
  const std::string &longer = a.size() <= b.size() ? b : a;
  return longer.compare(0, shorter.size(), shorter) == 0 &&
         (longer.size() == shorter.size() || longer[shorter.size()] == '.');
}

bsoncxx::document::value update_or_throw(const Change &change) {
  const auto &steps = change.steps();
  if (steps.empty())
    throw BadInput("nothing to change");
  basic::document set, inc, push;
  bool has_set = false, has_inc = false, has_push = false;
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const auto &s = steps[i];
    check_path(s.field);
    check_stored(s.value);
    if (overlaps(s.field, "_id"))
      throw BadInput("_id cannot change");
    for (std::size_t j = 0; j < i; ++j)
      if (overlaps(s.field, steps[j].field))
        throw BadInput("field changed twice");
    switch (s.op) {
    case Change::Op::Set:
      add(set, s.field, s.value);
      has_set = true;
      break;
    case Change::Op::Increment:
      add(inc, s.field, s.value);
      has_inc = true;
      break;
    case Change::Op::Append:
      add(push, s.field, s.value);
      has_push = true;
      break;
    }
  }
  basic::document out;
  if (has_set)
    out.append(kvp("$set", bsoncxx::types::b_document{set.view()}));
  if (has_inc)
    out.append(kvp("$inc", bsoncxx::types::b_document{inc.view()}));
  if (has_push)
    out.append(kvp("$push", bsoncxx::types::b_document{push.view()}));
  return out.extract();
}

bsoncxx::document::value projection(const Fields &fields) {
  if (!fields.include.empty() && !fields.exclude.empty())
    throw BadInput("include or exclude fields, not both");
  basic::document out;
  for (const auto &f : fields.include) {
    check_path(f);
    out.append(kvp(f, 1));
  }
  for (const auto &f : fields.exclude) {
    check_path(f);
    out.append(kvp(f, 0));
  }
  return out.extract();
}

Document with_id(const Document &d) {
  Document out = d;
  const auto it = out.find("_id");
  if (it == out.end())
    out.emplace("_id", Value(bsoncxx::oid{}.to_string()));
  else if (!std::holds_alternative<std::string>(it->second.v))
    throw BadInput("_id must be text");
  check_stored(Value(out));
  return out;
}

/**
 * Run @p op on a pooled connection and turn what it throws into a status.
 * Server messages can quote stored values, so only the error code is kept.
 */
template <typename T, typename Op>
Result<T> run(MongodbClient &client, const Collection &c, Op &&op) {
  Result<T> out;
  if (!client.pool() || c.ns.empty() || c.name.empty()) {
    out.status = client.pool() ? Status::Invalid : Status::Unavailable;
    out.error = client.pool() ? "collection needs a namespace and a name"
                              : "no database connection";
    return out;
  }
  try {
    auto conn = client.pool()->acquire();
    // "xpmile" is the installation's own database, whatever the connection
    // address calls it.
    const std::string &main_db = client.get_database();
    auto collection = conn->database(
        c.ns == "xpmile" && !main_db.empty() ? main_db : c.ns)[c.name];
    op(collection, out);
  } catch (const BadInput &e) {
    out.status = Status::Invalid;
    out.error = e.what();
  } catch (const mongocxx::operation_exception &e) {
    // With a reply from the server the request was wrong; without one the
    // server was not reached.
    out.status = e.raw_server_error() ? Status::Invalid : Status::Unavailable;
    out.error = "database error " + std::to_string(e.code().value());
  } catch (const std::exception &) {
    out.status = Status::Invalid;
    out.error = "request could not be encoded";
  }
  return out;
}

bool refused(const Filter &f) {
  return f.matches_everything() && !f.explicitly_all();
}

template <typename T> Result<T> invalid(const char *why) {
  return {Status::Invalid, {}, why};
}

} // namespace

std::vector<std::uint8_t> mongo_encode(const Document &d) {
  const auto doc = to_bson(d);
  const auto view = doc.view();
  return {view.data(), view.data() + view.length()};
}

std::string mongo_json(const Document &d) {
  return bsoncxx::to_json(to_bson(d).view(), bsoncxx::ExtendedJsonMode::k_relaxed);
}

Document mongo_decode(const std::vector<std::uint8_t> &bytes) {
  // The smallest document is 5 bytes. libbson aborts the process on no data.
  if (bytes.size() < 5)
    throw std::runtime_error("not a BSON document");
  const auto view = bsoncxx::validate(bytes.data(), bytes.size());
  if (!view)
    throw std::runtime_error("not a BSON document");
  return from_bson_document(*view);
}

std::optional<bsoncxx::document::value> mongo_filter(const Filter &f) {
  try {
    return filter_or_throw(f);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

std::optional<bsoncxx::document::value> mongo_update(const Change &c) {
  try {
    return update_or_throw(c);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

Result<Document> MongoStore::find_one(const Collection &c, const Filter &f,
                                      const Fields &fields) {
  return run<Document>(m_client, c, [&](auto &collection, auto &out) {
    const auto wanted = projection(fields);
    mongocxx::options::find opts;
    opts.projection(wanted.view());
    const auto found = collection.find_one(filter_or_throw(f).view(), opts);
    if (found)
      out.value = from_bson_document(found->view());
    else
      out.status = Status::NotFound;
  });
}

Result<std::vector<Document>> MongoStore::find_many(const Collection &c,
                                                    const Filter &f,
                                                    const Fields &fields) {
  return run<std::vector<Document>>(
      m_client, c, [&](auto &collection, auto &out) {
        const auto wanted = projection(fields);
        const auto query = filter_or_throw(f);
        mongocxx::options::find opts;
        opts.projection(wanted.view());
        for (const auto &doc : collection.find(query.view(), opts))
          out.value.push_back(from_bson_document(doc));
      });
}

Result<std::string> MongoStore::insert_one(const Collection &c,
                                           const Document &d) {
  return run<std::string>(m_client, c, [&](auto &collection, auto &out) {
    const Document doc = with_id(d);
    collection.insert_one(to_bson(doc).view());
    out.value = std::get<std::string>(doc.at("_id").v);
  });
}

Result<std::size_t> MongoStore::insert_many(const Collection &c,
                                            const std::vector<Document> &d) {
  return run<std::size_t>(m_client, c, [&](auto &collection, auto &out) {
    if (d.empty())
      return;
    std::vector<bsoncxx::document::value> docs;
    for (const auto &one : d)
      docs.push_back(to_bson(with_id(one)).extract());
    mongocxx::options::insert opts;
    opts.ordered(false); // a failing record does not stop the others
    try {
      const auto result = collection.insert_many(docs, opts);
      if (result)
        out.value = static_cast<std::size_t>(result->inserted_count());
    } catch (const mongocxx::operation_exception &e) {
      if (!e.raw_server_error())
        throw;
      const auto n = e.raw_server_error()->view()["nInserted"];
      if (n && n.type() == bsoncxx::type::k_int32)
        out.value = static_cast<std::size_t>(n.get_int32().value);
      out.error = "some records were not inserted";
    }
  });
}

Result<std::size_t> MongoStore::update(const Collection &c, const Filter &f,
                                       const Change &change) {
  if (refused(f))
    return invalid<std::size_t>("an update needs a filter");
  return run<std::size_t>(m_client, c, [&](auto &collection, auto &out) {
    const auto result = collection.update_many(filter_or_throw(f).view(),
                                               update_or_throw(change).view());
    if (result)
      out.value = static_cast<std::size_t>(result->matched_count());
  });
}

Result<std::size_t> MongoStore::remove(const Collection &c, const Filter &f) {
  if (refused(f))
    return invalid<std::size_t>("a removal needs a filter");
  return run<std::size_t>(m_client, c, [&](auto &collection, auto &out) {
    const auto result = collection.delete_many(filter_or_throw(f).view());
    if (result)
      out.value = static_cast<std::size_t>(result->deleted_count());
  });
}

Result<bool> MongoStore::claim_once(const Collection &c, const std::string &id,
                                    const std::string &field) {
  return run<bool>(m_client, c, [&](auto &collection, auto &out) {
    const auto filter = filter_or_throw(
        Filter{}.equals("_id", Value(id)).absent(field));
    const auto update = update_or_throw(Change{}.set(field, Value(true)));
    // One server-side operation: never read then write.
    const auto result = collection.update_one(filter.view(), update.view());
    out.value = result && result->modified_count() == 1;
  });
}

Result<std::string> MongoStore::next_number(const std::string &prefix) {
  const std::string number = m_client.next_awbno(prefix);
  if (number.empty())
    return {Status::Unavailable, {}, "no number"};
  return {Status::Ok, number, {}};
}

Result<std::string> MongoStore::put_file(const std::string &name,
                                         const std::string &content_type,
                                         const std::vector<std::uint8_t> &data) {
  const std::string id = m_client.store_file(name, content_type, data);
  if (id.empty())
    return {Status::Unavailable, {}, "file not stored"};
  return {Status::Ok, id, {}};
}

Result<std::vector<std::uint8_t>>
MongoStore::get_file(const std::string &name) {
  auto data = m_client.fetch_file(name);
  if (data.empty())
    return {Status::NotFound, {}, {}};
  return {Status::Ok, std::move(data), {}};
}

Result<std::vector<std::uint8_t>>
MongoStore::get_file_by_id(const std::string &id) {
  auto data = m_client.fetch_file_by_id(id);
  if (data.empty())
    return {Status::NotFound, {}, {}};
  return {Status::Ok, std::move(data), {}};
}

Result<bool> MongoStore::remove_file(const std::string &id) {
  return {Status::Ok, m_client.delete_file(id), {}};
}

} // namespace ds
