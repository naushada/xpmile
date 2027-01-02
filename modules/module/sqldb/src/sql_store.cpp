#include "sql_store.hpp"

#include "json.hpp"
#include "sql_query.hpp"

#include <libpq-fe.h>
#include <openssl/rand.h>

#include <cstdio>
#include <mutex>
#include <set>

namespace sqldb {
namespace {

using Fields = std::map<std::string, ds::Field>;

/// A failed statement. The server's message can quote values, so only its code
/// is kept.
struct Failure : std::runtime_error {
  ds::Status  status;
  std::string code;
  Failure(ds::Status s, std::string sqlstate)
      : std::runtime_error("database error " + sqlstate), status(s), code(std::move(sqlstate)) {}
};

using Answer = std::unique_ptr<PGresult, void (*)(PGresult *)>;

Answer run(PGconn *db, const std::string &sql, const Params &params = {}) {
  std::vector<const char *> values;
  for (const auto &p : params)
    values.push_back(p ? p->c_str() : nullptr);
  Answer answer(PQexecParams(db, sql.c_str(), static_cast<int>(values.size()), nullptr,
                             values.data(), nullptr, nullptr, 0),
                PQclear);
  const ExecStatusType status = PQresultStatus(answer.get());
  if (status == PGRES_COMMAND_OK || status == PGRES_TUPLES_OK)
    return answer;
  const char *state = PQresultErrorField(answer.get(), PG_DIAG_SQLSTATE);
  const bool lost   = PQstatus(db) != CONNECTION_OK || !state;
  throw Failure(lost ? ds::Status::Unavailable : ds::Status::Invalid, state ? state : "none");
}

std::size_t affected(const Answer &answer) {
  const char *n = PQcmdTuples(answer.get());
  return *n ? std::stoull(n) : 0;
}

std::string new_id() {
  unsigned char bytes[12];
  if (RAND_bytes(bytes, sizeof bytes) != 1)
    throw Failure(ds::Status::Unavailable, "no random numbers");
  char out[25];
  for (int i = 0; i < 12; ++i)
    std::snprintf(out + 2 * i, 3, "%02x", bytes[i]);
  return out;
}

std::vector<std::uint8_t> unhex(const std::string &text) { // "\x0a1b"
  const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  std::vector<std::uint8_t> out;
  for (std::size_t i = 2; i + 1 < text.size(); i += 2)
    out.push_back(static_cast<std::uint8_t>(nibble(text[i]) * 16 + nibble(text[i + 1])));
  return out;
}

ds::Value from_json(const nlohmann::json &j) {
  if (j.is_boolean())
    return ds::Value(j.get<bool>());
  if (j.is_number_integer())
    return ds::Value(j.get<std::int64_t>());
  if (j.is_number())
    return ds::Value(j.get<double>());
  if (j.is_string())
    return ds::Value(j.get<std::string>());
  if (j.is_array()) {
    ds::Array out;
    for (const auto &item : j)
      out.push_back(from_json(item));
    return ds::Value(std::move(out));
  }
  if (j.is_object()) {
    ds::Document out;
    for (const auto &item : j.items())
      out.emplace(item.key(), from_json(item.value()));
    return ds::Value(std::move(out));
  }
  return ds::Value(nullptr);
}

ds::Value from_text(const std::string &text, ds::Type type) {
  switch (type) {
  case ds::Type::String: return ds::Value(text);
  case ds::Type::Int: return ds::Value(static_cast<std::int64_t>(std::stoll(text)));
  case ds::Type::Decimal: return ds::Value(ds::Decimal{text});
  case ds::Type::Bool: return ds::Value(text == "t");
  case ds::Type::Timestamp: return ds::Value(ds::Timestamp{std::stoll(text)});
  case ds::Type::Bytes: return ds::Value(ds::Bytes{unhex(text)});
  case ds::Type::Json: return from_json(nlohmann::json::parse(text));
  case ds::Type::Object:
  case ds::Type::Array: break;
  }
  return ds::Value(nullptr);
}

/// A column and where its value sits in a document.
struct Leaf {
  std::string              column;
  std::vector<std::string> path;
  ds::Type                 type;
  bool                     lower = false;
};
struct Branch {
  const ds::Field         *field;
  std::vector<std::string> path;
};

void walk(const Fields &fields, const std::string &prefix, std::vector<std::string> &path,
          std::vector<Leaf> &leaves, std::vector<Branch> &arrays) {
  for (const auto &[name, field] : fields) {
    if (name == "_id")
      continue;
    path.push_back(name);
    if (field.type == ds::Type::Object)
      walk(field.fields, prefix + name + "__", path, leaves, arrays);
    else if (field.type == ds::Type::Array)
      arrays.push_back({&field, path});
    else
      leaves.push_back({prefix + name, path, field.type, field.lower_case});
    path.pop_back();
  }
}

struct Layout {
  std::vector<Leaf>   leaves;
  std::vector<Branch> arrays;
  Layout(const Fields &fields) {
    std::vector<std::string> path;
    walk(fields, "", path, leaves, arrays);
  }
};

/// The value at @p path, or null.
const ds::Value *at(const ds::Document &d, const std::vector<std::string> &path) {
  const ds::Document *level = &d;
  for (std::size_t i = 0;; ++i) {
    const auto found = level->find(path[i]);
    if (found == level->end())
      return nullptr;
    if (i + 1 == path.size())
      return &found->second;
    level = std::get_if<ds::Document>(&found->second);
    if (!level)
      return nullptr;
  }
}

void put(ds::Document &d, const std::vector<std::string> &path, std::size_t from, ds::Value value) {
  if (from + 1 == path.size()) {
    d.emplace(path[from], std::move(value));
    return;
  }
  auto &child = d.emplace(path[from], ds::Value(ds::Document{})).first->second;
  put(std::get<ds::Document>(child), path, from + 1, std::move(value));
}

/// What one call works with.
struct Records {
  const ds::Schema  &schema;
  const ISqlDialect &dialect;

  std::string name(const std::string &table) const {
    return dialect.quote(schema.ns) + "." + dialect.quote(table);
  }
  std::string own() const { return name(schema.collection); }

  std::string selected(const Leaf &leaf) const {
    const std::string column = dialect.quote(leaf.column);
    return leaf.type == ds::Type::Timestamp ? dialect.ms_from_timestamp(column) : column;
  }

  /// Fills @p d from the columns of @p row that start at @p first.
  static void read_row(const Answer &rows, int row, int first, const std::vector<Leaf> &leaves,
                       ds::Document &d) {
    for (std::size_t i = 0; i < leaves.size(); ++i) {
      const int column = first + static_cast<int>(i);
      if (!PQgetisnull(rows.get(), row, column))
        put(d, leaves[i].path, 0, from_text(PQgetvalue(rows.get(), row, column), leaves[i].type));
    }
  }

  /// The records matching @p condition, whole.
  std::vector<ds::Document> read(PGconn *db, const std::string &condition, const Params &params,
                                 bool one) const {
    const Layout layout(schema.fields);
    std::string columns = "t.\"_id\"";
    for (const auto &leaf : layout.leaves)
      columns += ", " + selected(leaf);
    const std::string matching = " FROM " + own() + " t WHERE " + condition;
    const Answer rows =
        run(db, "SELECT " + columns + matching + (one ? " ORDER BY t.\"_id\" LIMIT 1" : ""), params);

    std::vector<ds::Document>    out;
    std::map<std::string, std::size_t> by_id;
    for (int row = 0; row < PQntuples(rows.get()); ++row) {
      const std::string id = PQgetvalue(rows.get(), row, 0);
      ds::Document d{{"_id", ds::Value(id)}};
      read_row(rows, row, 1, layout.leaves, d);
      by_id.emplace(id, out.size());
      out.push_back(std::move(d));
    }
    if (out.empty())
      return out;

    for (const auto &branch : layout.arrays) {
      const Layout element(branch.field->fields);
      std::vector<Leaf> leaves = element.leaves;
      if (branch.field->of)
        leaves = {{"value", {"value"}, *branch.field->of, false}};
      std::string wanted = "\"parent_id\"";
      for (const auto &leaf : leaves)
        wanted += ", " + selected(leaf);
      // With one record, ask for its rows; otherwise for the rows of all that match.
      const std::string which =
          one ? "\"parent_id\" = " + dialect.placeholder(1)
              : "\"parent_id\" IN (SELECT t.\"_id\"" + matching + ")";
      const Answer children = run(db,
          "SELECT " + wanted + " FROM " + name(branch.field->table) + " WHERE " + which +
              " ORDER BY \"parent_id\", \"position\"",
          one ? Params{std::get<std::string>(out[0].at("_id"))} : params);

      std::map<std::size_t, ds::Array> arrays;
      for (int row = 0; row < PQntuples(children.get()); ++row) {
        const auto parent = by_id.find(PQgetvalue(children.get(), row, 0));
        if (parent == by_id.end())
          continue;
        ds::Document d;
        read_row(children, row, 1, leaves, d);
        if (!branch.field->of)
          arrays[parent->second].push_back(ds::Value(std::move(d)));
        else if (d.count("value"))
          arrays[parent->second].push_back(d.at("value"));
      }
      for (auto &[index, array] : arrays)
        put(out[index], branch.path, 0, ds::Value(std::move(array)));
    }
    return out;
  }

  /// Inserts one element of @p array at @p position, an expression or a number.
  void insert_element(PGconn *db, const ds::Field &array, const std::string &parent,
                      const std::string &position, const ds::Value &element) const {
    Params params{parent};
    std::string columns = "\"parent_id\", \"position\"";
    std::string values  = dialect.placeholder(1) + ", " + position;
    if (array.of) {
      columns += ", \"value\"";
      values += ", " + bind_value(element, *array.of, false, params, dialect);
    } else {
      const auto &record = std::get<ds::Document>(element);
      for (const auto &leaf : Layout(array.fields).leaves)
        if (const ds::Value *v = at(record, leaf.path)) {
          columns += ", " + dialect.quote(leaf.column);
          values += ", " + bind_value(*v, leaf.type, leaf.lower, params, dialect);
        }
    }
    run(db, "INSERT INTO " + name(array.table) + " (" + columns + ") VALUES (" + values + ")",
        params);
  }

  /// Makes the rows of @p array exactly @p value, which may be absent or null.
  void replace_array(PGconn *db, const ds::Field &array, const std::string &parent,
                     const ds::Value *value) const {
    run(db, "DELETE FROM " + name(array.table) + " WHERE \"parent_id\" = " + dialect.placeholder(1),
        {parent});
    const auto *items = value ? std::get_if<ds::Array>(value) : nullptr;
    if (!items)
      return;
    for (std::size_t i = 0; i < items->size(); ++i)
      insert_element(db, array, parent, std::to_string(i), (*items)[i]);
  }

  std::string insert(PGconn *db, const ds::Document &d) const {
    const auto given     = d.find("_id");
    const std::string id = given == d.end() ? new_id() : std::get<std::string>(given->second);
    const Layout layout(schema.fields);
    Params params{id};
    std::string columns = "\"_id\"";
    std::string values  = dialect.placeholder(1);
    for (const auto &leaf : layout.leaves)
      if (const ds::Value *v = at(d, leaf.path)) {
        columns += ", " + dialect.quote(leaf.column);
        values += ", " + bind_value(*v, leaf.type, leaf.lower, params, dialect);
      }
    run(db, "INSERT INTO " + own() + " (" + columns + ") VALUES (" + values + ")", params);
    for (const auto &branch : layout.arrays)
      if (const ds::Value *v = at(d, branch.path))
        replace_array(db, *branch.field, id, v);
    return id;
  }

  /// Applies @p change to the record @p id.
  void change(PGconn *db, const std::string &id, const ds::Change &change) const {
    Params params;
    std::string sets;
    const auto set = [&](const std::string &column, const std::string &to) {
      sets += (sets.empty() ? "" : ", ") + dialect.quote(column) + " = " + to;
    };
    for (const auto &step : change.steps()) {
      const Location where = locate(schema, step.field);
      if (where.array && !where.whole_array)
        throw BadQuery("'" + step.field + "' is inside an array");
      if (step.op == ds::Change::Op::Append) {
        if (!where.array)
          throw BadQuery("'" + step.field + "' is not an array");
        insert_element(db, *where.array, id,
                       "(SELECT COALESCE(MAX(\"position\") + 1, 0) FROM " +
                           name(where.array->table) + " WHERE \"parent_id\" = " +
                           dialect.placeholder(1) + ")",
                       step.value);
      } else if (step.op == ds::Change::Op::Increment) {
        if (where.array || !where.field || where.field->type != ds::Type::Int)
          throw BadQuery("'" + step.field + "' is not an int");
        set(where.column, "COALESCE(" + dialect.quote(where.column) + ", 0) + " +
                              bind_value(step.value, ds::Type::Int, false, params, dialect));
      } else if (where.array) {
        replace_array(db, *where.array, id, &step.value);
      } else if (where.field->type == ds::Type::Object) {
        // Every member is set; one not given becomes NULL.
        const Layout layout(where.field->fields);
        const auto *record = std::get_if<ds::Document>(&step.value);
        for (const auto &leaf : layout.leaves) {
          const ds::Value *v = record ? at(*record, leaf.path) : nullptr;
          set(where.column + "__" + leaf.column,
              bind_value(v ? *v : ds::Value(nullptr), leaf.type, leaf.lower, params, dialect));
        }
        for (const auto &branch : layout.arrays)
          replace_array(db, *branch.field, id, record ? at(*record, branch.path) : nullptr);
      } else {
        set(where.column, bind_value(step.value, where.field->type, where.field->lower_case, params,
                               dialect));
      }
    }
    if (sets.empty())
      return;
    params.push_back(id);
    run(db, "UPDATE " + own() + " SET " + sets + " WHERE \"_id\" = " +
                dialect.placeholder(params.size()),
        params);
  }
};

/// True if one path is the other, or lies inside it.
bool overlaps(const std::string &a, const std::string &b) {
  const std::string &shorter = a.size() <= b.size() ? a : b;
  const std::string &longer  = a.size() <= b.size() ? b : a;
  return longer.compare(0, shorter.size(), shorter) == 0 &&
         (longer.size() == shorter.size() || longer[shorter.size()] == '.');
}

const char *refused_change(const ds::Change &change) {
  const auto &steps = change.steps();
  if (steps.empty())
    return "nothing to change";
  for (std::size_t i = 0; i < steps.size(); ++i) {
    if (overlaps(steps[i].field, "_id"))
      return "_id cannot change";
    for (std::size_t j = 0; j < i; ++j)
      if (overlaps(steps[i].field, steps[j].field))
        return "field changed twice";
  }
  return nullptr;
}

/// Leaves only, or removes, the field at @p path; arrays are followed.
void erase(ds::Document &d, const std::string &path) {
  const std::size_t dot = path.find('.');
  const auto found      = d.find(path.substr(0, dot));
  if (found == d.end())
    return;
  if (dot == std::string::npos) {
    d.erase(found);
    return;
  }
  if (auto *child = std::get_if<ds::Document>(&found->second))
    erase(*child, path.substr(dot + 1));
  else if (auto *array = std::get_if<ds::Array>(&found->second))
    for (auto &item : *array)
      if (auto *record = std::get_if<ds::Document>(&item))
        erase(*record, path.substr(dot + 1));
}

/// The parts of @p d named by @p paths.
ds::Document only(const ds::Document &d, const std::vector<std::string> &paths) {
  ds::Document out;
  std::map<std::string, std::vector<std::string>> inner;
  std::set<std::string> whole;
  for (const auto &path : paths) {
    const std::size_t dot = path.find('.');
    if (dot == std::string::npos)
      whole.insert(path);
    else
      inner[path.substr(0, dot)].push_back(path.substr(dot + 1));
  }
  for (const auto &[name, value] : d) {
    if (whole.count(name)) {
      out.emplace(name, value);
      continue;
    }
    const auto rest = inner.find(name);
    if (rest == inner.end())
      continue;
    if (const auto *child = std::get_if<ds::Document>(&value))
      out.emplace(name, ds::Value(only(*child, rest->second)));
    else if (const auto *array = std::get_if<ds::Array>(&value)) {
      ds::Array items;
      for (const auto &item : *array)
        if (const auto *record = std::get_if<ds::Document>(&item))
          items.push_back(ds::Value(only(*record, rest->second)));
      out.emplace(name, ds::Value(std::move(items)));
    }
  }
  return out;
}

void project(ds::Document &d, const ds::Fields &fields) {
  if (!fields.include.empty()) {
    auto paths = fields.include;
    paths.push_back("_id");
    d = only(d, paths);
  }
  for (const auto &path : fields.exclude)
    erase(d, path);
}

bool matches_nothing_by_mistake(const ds::Filter &f) {
  return f.matches_everything() && !f.explicitly_all();
}

} // namespace

struct SqlStore::Impl {
  std::string            uri;
  const ds::Schemas     &schemas;
  const ISqlDialect     &dialect;
  std::mutex             mutex;
  std::vector<PGconn *>  idle;

  Impl(std::string u, const ds::Schemas &s, const ISqlDialect &d)
      : uri(std::move(u)), schemas(s), dialect(d) {}
  ~Impl() {
    for (PGconn *db : idle)
      PQfinish(db);
  }

  /// A connection for one call, returned to the pool if it is still good.
  struct Lease {
    Impl   &pool;
    PGconn *db = nullptr;
    explicit Lease(Impl &p) : pool(p) {
      {
        std::lock_guard<std::mutex> lock(pool.mutex);
        if (!pool.idle.empty()) {
          db = pool.idle.back();
          pool.idle.pop_back();
        }
      }
      if (db && PQstatus(db) != CONNECTION_OK) {
        PQfinish(db);
        db = nullptr;
      }
      if (db)
        return;
      db = PQconnectdb(pool.uri.c_str());
      if (PQstatus(db) != CONNECTION_OK) {
        PQfinish(db);
        throw Failure(ds::Status::Unavailable, "no connection");
      }
    }
    ~Lease() {
      // A call that failed leaves its transaction open.
      if (PQtransactionStatus(db) != PQTRANS_IDLE)
        PQclear(PQexec(db, "ROLLBACK"));
      if (PQstatus(db) != CONNECTION_OK) {
        PQfinish(db);
        return;
      }
      std::lock_guard<std::mutex> lock(pool.mutex);
      pool.idle.push_back(db);
    }
  };

  /// Runs @p op on a connection and turns what it throws into a status.
  template <typename T, typename Op> ds::Result<T> call(Op &&op) {
    ds::Result<T> out;
    try {
      Lease lease(*this);
      op(lease.db, out);
    } catch (const Failure &e) {
      out = {e.status, {}, e.what()};
    } catch (const BadQuery &e) {
      out = {ds::Status::Invalid, {}, e.what()};
    } catch (const std::exception &) {
      out = {ds::Status::Invalid, {}, "request could not be encoded"};
    }
    return out;
  }

  /// The same, for an operation on a collection that has a schema.
  template <typename T, typename Op> ds::Result<T> on(const ds::Collection &c, Op &&op) {
    const auto found = schemas.find(c.ns + "." + c.name);
    if (found == schemas.end())
      return {ds::Status::Invalid, {}, "there is no schema for " + c.ns + "." + c.name};
    const Records table{found->second, dialect};
    return call<T>([&](PGconn *db, ds::Result<T> &out) { op(table, db, out); });
  }
};

SqlStore::SqlStore(std::string uri, const ds::Schemas &schemas, const ISqlDialect &dialect)
    : impl_(std::make_unique<Impl>(std::move(uri), schemas, dialect)) {}

SqlStore::~SqlStore() = default;

ds::Result<ds::Document> SqlStore::find_one(const ds::Collection &c, const ds::Filter &f,
                                            const ds::Fields &fields) {
  if (!fields.include.empty() && !fields.exclude.empty())
    return {ds::Status::Invalid, {}, "include or exclude fields, not both"};
  return impl_->on<ds::Document>(c, [&](const Records &table, PGconn *db, auto &out) {
    Params params;
    const std::string where = where_clause(table.schema, f, params, table.dialect);
    run(db, "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY"); // arrays match their record
    auto found = table.read(db, where, params, true);
    run(db, "COMMIT");
    if (found.empty()) {
      out.status = ds::Status::NotFound;
      return;
    }
    out.value = std::move(found[0]);
    project(out.value, fields);
  });
}

ds::Result<std::vector<ds::Document>> SqlStore::find_many(const ds::Collection &c,
                                                          const ds::Filter &f,
                                                          const ds::Fields &fields) {
  if (!fields.include.empty() && !fields.exclude.empty())
    return {ds::Status::Invalid, {}, "include or exclude fields, not both"};
  return impl_->on<std::vector<ds::Document>>(c, [&](const Records &table, PGconn *db, auto &out) {
    Params params;
    const std::string where = where_clause(table.schema, f, params, table.dialect);
    run(db, "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
    out.value = table.read(db, where, params, false);
    run(db, "COMMIT");
    for (auto &d : out.value)
      project(d, fields);
  });
}

ds::Result<std::string> SqlStore::insert_one(const ds::Collection &c, const ds::Document &d) {
  return impl_->on<std::string>(c, [&](const Records &table, PGconn *db, auto &out) {
    if (const auto why = ds::check_insert(table.schema, d); !why.empty())
      throw BadQuery(why);
    run(db, "BEGIN");
    out.value = table.insert(db, d);
    run(db, "COMMIT");
  });
}

ds::Result<std::size_t> SqlStore::insert_many(const ds::Collection &c,
                                              const std::vector<ds::Document> &d) {
  return impl_->on<std::size_t>(c, [&](const Records &table, PGconn *db, auto &out) {
    run(db, "BEGIN");
    for (const auto &record : d) {
      if (!ds::check_insert(table.schema, record).empty()) {
        out.error = "some records were not inserted";
        continue;
      }
      run(db, "SAVEPOINT one");
      try {
        table.insert(db, record);
        run(db, "RELEASE SAVEPOINT one");
        ++out.value;
      } catch (const Failure &e) {
        if (e.status != ds::Status::Invalid)
          throw;
        run(db, "ROLLBACK TO SAVEPOINT one");
        out.error = "some records were not inserted";
      } catch (const BadQuery &) {
        run(db, "ROLLBACK TO SAVEPOINT one");
        out.error = "some records were not inserted";
      }
    }
    run(db, "COMMIT");
  });
}

ds::Result<std::size_t> SqlStore::update(const ds::Collection &c, const ds::Filter &f,
                                         const ds::Change &change) {
  if (matches_nothing_by_mistake(f))
    return {ds::Status::Invalid, 0, "an update needs a filter"};
  if (const char *why = refused_change(change))
    return {ds::Status::Invalid, 0, why};
  return impl_->on<std::size_t>(c, [&](const Records &table, PGconn *db, auto &out) {
    if (const auto why = ds::check_change(table.schema, change); !why.empty())
      throw BadQuery(why);
    Params params;
    const std::string where = where_clause(table.schema, f, params, table.dialect);
    run(db, "BEGIN");
    const std::string matching = "SELECT t.\"_id\" FROM " + table.own() + " t WHERE " + where +
                                 " ORDER BY t.\"_id\"";
    const Answer locked = run(db, matching + " FOR UPDATE", params);
    std::set<std::string> ids;
    for (int row = 0; row < PQntuples(locked.get()); ++row)
      ids.insert(PQgetvalue(locked.get(), row, 0));
    // Waiting for a lock does not reread child tables. Ask again, now that no
    // one else can change these records, so a condition on an array holds.
    const Answer still = run(db, matching, params);
    for (int row = 0; row < PQntuples(still.get()); ++row) {
      const std::string id = PQgetvalue(still.get(), row, 0);
      if (!ids.count(id))
        continue;
      table.change(db, id, change);
      ++out.value;
    }
    run(db, "COMMIT");
  });
}

ds::Result<std::size_t> SqlStore::remove(const ds::Collection &c, const ds::Filter &f) {
  if (matches_nothing_by_mistake(f))
    return {ds::Status::Invalid, 0, "a removal needs a filter"};
  return impl_->on<std::size_t>(c, [&](const Records &table, PGconn *db, auto &out) {
    Params params;
    const std::string where = where_clause(table.schema, f, params, table.dialect);
    out.value = affected(run(db, "DELETE FROM " + table.own() + " t WHERE " + where, params));
  });
}

ds::Result<bool> SqlStore::claim_once(const ds::Collection &c, const std::string &id,
                                      const std::string &field) {
  return impl_->on<bool>(c, [&](const Records &table, PGconn *db, auto &out) {
    const Location where = locate(table.schema, field);
    if (where.array || !where.field || where.field->type != ds::Type::Bool)
      throw BadQuery("'" + field + "' is not a bool");
    const std::string column = table.dialect.quote(where.column);
    // One statement: never read then write.
    out.value = affected(run(db, "UPDATE " + table.own() + " SET " + column +
                                     " = TRUE WHERE \"_id\" = " + table.dialect.placeholder(1) +
                                     " AND " + column + " IS NULL",
                             {id})) == 1;
  });
}

ds::Result<std::string> SqlStore::next_number(const std::string &prefix) {
  return impl_->on<std::string>({"xpmile", "counters"}, [&](const Records &table, PGconn *db,
                                                            auto &out) {
    // One counter for every prefix, as on MongoDB.
    const Answer row = run(db, table.dialect.next_counter(table.own()), {std::string("awbno")});
    char number[32];
    std::snprintf(number, sizeof number, "%09lld", std::stoll(PQgetvalue(row.get(), 0, 0)));
    out.value = prefix + number;
  });
}

namespace {

const ds::Collection kDocuments{"xpmile", "document"};

} // namespace

ds::Result<std::string> SqlStore::add_document(const std::string &company,
                                               const ds::Document &d) {
  ds::Document row, content;
  for (const auto &[name, value] : d) {
    // The names MongoDB refuses, so that both answer the same way.
    if (name.empty() || name[0] == '$' || name.find('.') != std::string::npos)
      return {ds::Status::Invalid, {}, "bad field name"};
    const bool column = (name == "userId" || name == "file" || name == "_id") &&
                        std::holds_alternative<std::string>(value);
    if (column)
      row.emplace(name, value);
    else if (name != "corporate" && name != "uploaded")
      content.emplace(name, value);
  }
  if (!company.empty())
    row.emplace("corporate", company);
  row.emplace("uploaded", true);
  if (!content.empty())
    row.emplace("content", ds::Value(std::move(content)));
  return insert_one(kDocuments, row);
}

ds::Result<std::vector<ds::Document>> SqlStore::find_documents(const std::string &,
                                                               const ds::Filter &f) {
  // The filter names the company.
  ds::Filter listed = f;
  listed.not_equal("uploaded", true);
  auto found = find_many(kDocuments, listed, {{}, {"_id", "uploaded"}});
  for (auto &d : found.value)
    if (const auto content = d.find("content"); content != d.end()) {
      const ds::Value rest = content->second;
      d.erase(content);
      if (const auto *members = std::get_if<ds::Document>(&rest))
        d.insert(members->begin(), members->end());
    }
  return found;
}

ds::Result<std::string> SqlStore::put_file(const std::string &name,
                                           const std::string &content_type,
                                           const std::vector<std::uint8_t> &data) {
  return impl_->call<std::string>([&](PGconn *db, auto &out) {
    const ISqlDialect &dialect = impl_->dialect;
    const std::string id = new_id();
    Params params{id, name, content_type};
    const std::string bytes =
        bind_value(ds::Value(ds::Bytes{data}), ds::Type::Bytes, false, params, dialect);
    run(db, "INSERT INTO \"xpmile\".\"files\" (\"_id\", \"name\", \"content_type\", \"data\", "
            "\"uploaded\") VALUES (" + dialect.placeholder(1) + ", " + dialect.placeholder(2) +
                ", " + dialect.placeholder(3) + ", " + bytes + ", now())",
        params);
    out.value = id;
  });
}

namespace {

/// The data of the newest file whose @p column is @p value.
void read_file(PGconn *db, const ISqlDialect &dialect, const char *column, const std::string &value,
               ds::Result<std::vector<std::uint8_t>> &out) {
  const Answer rows = run(db, std::string("SELECT \"data\" FROM \"xpmile\".\"files\" WHERE \"") +
                                  column + "\" = " + dialect.placeholder(1) +
                                  " ORDER BY \"uploaded\" DESC LIMIT 1",
                          {value});
  if (PQntuples(rows.get()) == 0)
    out.status = ds::Status::NotFound;
  else
    out.value = unhex(PQgetvalue(rows.get(), 0, 0));
}

} // namespace

ds::Result<std::vector<std::uint8_t>> SqlStore::get_file(const std::string &name) {
  return impl_->call<std::vector<std::uint8_t>>(
      [&](PGconn *db, auto &out) { read_file(db, impl_->dialect, "name", name, out); });
}

ds::Result<std::vector<std::uint8_t>> SqlStore::get_file_by_id(const std::string &id) {
  return impl_->call<std::vector<std::uint8_t>>(
      [&](PGconn *db, auto &out) { read_file(db, impl_->dialect, "_id", id, out); });
}

ds::Result<bool> SqlStore::remove_file(const std::string &id) {
  return impl_->call<bool>([&](PGconn *db, auto &out) {
    out.value = affected(run(db, "DELETE FROM \"xpmile\".\"files\" WHERE \"_id\" = " +
                                     impl_->dialect.placeholder(1),
                             {id})) > 0;
  });
}

} // namespace sqldb
