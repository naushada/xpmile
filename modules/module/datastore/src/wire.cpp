#include "wire.hpp"

#include "mongo_store.hpp" // the BSON codec

namespace ds::wire {
namespace {

const std::string &str(const Document &d, const char *key) {
  return std::get<std::string>(d.at(key));
}
std::int64_t num(const Document &d, const char *key) {
  return std::get<std::int64_t>(d.at(key));
}
const Array &arr(const Document &d, const char *key) {
  return std::get<Array>(d.at(key));
}
const Document &doc(const Value &v) { return std::get<Document>(v); }

Array strings(const std::vector<std::string> &in) {
  Array out;
  for (const auto &s : in)
    out.emplace_back(s);
  return out;
}
std::vector<std::string> strings(const Array &in) {
  std::vector<std::string> out;
  for (const auto &v : in)
    out.push_back(std::get<std::string>(v));
  return out;
}

Array encode(const std::vector<Filter::Condition> &conditions) {
  Array out;
  for (const auto &c : conditions)
    out.emplace_back(Document{{"op", static_cast<int>(c.op)},
                              {"f", c.field},
                              {"values", c.values},
                              {"element", encode(c.element)}});
  return out;
}

Filter conditions(const Array &list) {
  Filter f;
  for (const auto &item : list) {
    const Document &c = doc(item);
    const std::string &field = str(c, "f");
    const Array &values = arr(c, "values");
    switch (static_cast<Filter::Op>(num(c, "op"))) {
    case Filter::Op::Equals:   f.equals(field, values.at(0)); break;
    case Filter::Op::OneOf:    f.one_of(field, values); break;
    case Filter::Op::AtLeast:  f.at_least(field, values.at(0)); break;
    case Filter::Op::AtMost:   f.at_most(field, values.at(0)); break;
    case Filter::Op::NotEqual: f.not_equal(field, values.at(0)); break;
    case Filter::Op::Absent:   f.absent(field); break;
    case Filter::Op::Element:  f.element(field, conditions(arr(c, "element"))); break;
    default: throw std::invalid_argument("unknown condition");
    }
  }
  return f;
}

Collection collection(const Document &r) { return {str(r, "ns"), str(r, "coll")}; }

Fields fields(const Document &r) {
  return {strings(arr(r, "include")), strings(arr(r, "exclude"))};
}

Value as_value(Document d) { return Value(std::move(d)); }
Value as_value(const std::vector<Document> &list) {
  Array out;
  for (const auto &d : list)
    out.emplace_back(d);
  return Value(std::move(out));
}
Value as_value(std::string s) { return Value(std::move(s)); }
Value as_value(std::size_t n) { return Value(static_cast<std::int64_t>(n)); }
Value as_value(bool b) { return Value(b); }
Value as_value(std::vector<std::uint8_t> data) {
  return Value(Bytes{std::move(data)});
}

template <typename T> Document reply(Result<T> r) {
  return {{"status", static_cast<int>(r.status)},
          {"error", r.error},
          {"value", as_value(std::move(r.value))}};
}

/// Decoding throws before the store is touched.
Document run(IDataStore &store, const Document &r) {
  if (num(r, "v") != kVersion)
    throw std::invalid_argument("unsupported version");
  const std::string &op = str(r, "op");

  if (op == "find_one") {
    const auto c = collection(r);
    const auto f = decode_filter(doc(r.at("filter")));
    return reply(store.find_one(c, f, fields(r)));
  }
  if (op == "find_many") {
    const auto c = collection(r);
    const auto f = decode_filter(doc(r.at("filter")));
    return reply(store.find_many(c, f, fields(r)));
  }
  if (op == "insert_one")
    return reply(store.insert_one(collection(r), doc(r.at("doc"))));
  if (op == "insert_many") {
    std::vector<Document> docs;
    for (const auto &item : arr(r, "docs"))
      docs.push_back(doc(item));
    return reply(store.insert_many(collection(r), docs));
  }
  if (op == "update") {
    const auto c = collection(r);
    const auto f = decode_filter(doc(r.at("filter")));
    return reply(store.update(c, f, decode_change(doc(r.at("change")))));
  }
  if (op == "remove") {
    const auto c = collection(r);
    return reply(store.remove(c, decode_filter(doc(r.at("filter")))));
  }
  if (op == "claim_once")
    return reply(store.claim_once(collection(r), str(r, "id"), str(r, "field")));
  if (op == "next_number")
    return reply(store.next_number(str(r, "prefix")));
  if (op == "add_document")
    return reply(store.add_document(str(r, "company"), doc(r.at("doc"))));
  if (op == "find_documents")
    return reply(store.find_documents(str(r, "company"),
                                      decode_filter(doc(r.at("filter")))));
  if (op == "put_file")
    return reply(store.put_file(str(r, "name"), str(r, "type"),
                                std::get<Bytes>(r.at("data")).data));
  if (op == "get_file")
    return reply(store.get_file(str(r, "name")));
  if (op == "get_file_by_id")
    return reply(store.get_file_by_id(str(r, "id")));
  if (op == "remove_file")
    return reply(store.remove_file(str(r, "id")));
  throw std::invalid_argument("unknown operation");
}

std::vector<std::uint8_t> refusal(const char *why) {
  return mongo_encode({{"status", static_cast<int>(Status::Invalid)},
                       {"error", why},
                       {"value", nullptr}});
}

} // namespace

Document encode(const Filter &f) {
  return {{"all", f.explicitly_all()}, {"c", encode(f.conditions())}};
}

Filter decode_filter(const Document &d) {
  if (std::get<bool>(d.at("all")))
    return Filter::all();
  return conditions(arr(d, "c"));
}

Document encode(const Change &c) {
  Array steps;
  for (const auto &s : c.steps())
    steps.emplace_back(Document{
        {"op", static_cast<int>(s.op)}, {"f", s.field}, {"value", s.value}});
  return {{"steps", std::move(steps)}};
}

Change decode_change(const Document &d) {
  Change c;
  for (const auto &item : arr(d, "steps")) {
    const Document &s = doc(item);
    switch (static_cast<Change::Op>(num(s, "op"))) {
    case Change::Op::Set:       c.set(str(s, "f"), s.at("value")); break;
    case Change::Op::Increment: c.increment(str(s, "f"), num(s, "value")); break;
    case Change::Op::Append:    c.append(str(s, "f"), s.at("value")); break;
    default: throw std::invalid_argument("unknown change");
    }
  }
  return c;
}

std::vector<std::uint8_t> serve(IDataStore &store,
                                const std::vector<std::uint8_t> &request) {
  Document result;
  try {
    result = run(store, mongo_decode(request));
  } catch (const std::exception &) {
    return refusal("bad request");
  }
  try {
    return mongo_encode(result);
  } catch (const std::exception &) {
    return refusal("result too large");
  }
}

} // namespace ds::wire
