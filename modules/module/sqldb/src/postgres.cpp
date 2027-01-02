#include "postgres.hpp"

#include <libpq-fe.h>

#include <map>
#include <memory>
#include <set>
#include <stdexcept>

namespace sqldb {
namespace {

struct Failure : std::runtime_error {
  ds::Status status;
  Failure(ds::Status s, const std::string &why) : std::runtime_error(why), status(s) {}
};

using Connection = std::unique_ptr<PGconn, void (*)(PGconn *)>;
using Answer     = std::unique_ptr<PGresult, void (*)(PGresult *)>;

Connection connect(const std::string &uri) {
  // libpq repeats an address it cannot read in its message, password and all.
  char *why = nullptr;
  PQconninfoOption *options = PQconninfoParse(uri.c_str(), &why);
  PQfreemem(why);
  if (!options)
    throw Failure(ds::Status::Invalid, "the database address is not valid");
  PQconninfoFree(options);

  Connection db(PQconnectdb(uri.c_str()), PQfinish);
  if (PQstatus(db.get()) != CONNECTION_OK)
    throw Failure(ds::Status::Unavailable,
                  std::string("cannot connect: ") + PQerrorMessage(db.get()));
  return db;
}

Answer checked(const Connection &db, PGresult *raw) {
  Answer answer(raw, PQclear);
  const ExecStatusType status = PQresultStatus(answer.get());
  if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK)
    throw Failure(ds::Status::Invalid, PQerrorMessage(db.get()));
  return answer;
}

Answer run(const Connection &db, const std::string &sql) {
  return checked(db, PQexec(db.get(), sql.c_str()));
}

Answer run(const Connection &db, const char *sql, const std::string &value) {
  const char *values[] = {value.c_str()};
  return checked(db, PQexecParams(db.get(), sql, 1, nullptr, values, nullptr, nullptr, 0));
}

/// The tables in the namespaces of @p wanted.
std::vector<ExistingTable> read_existing(const Connection &db, const std::vector<Table> &wanted) {
  std::set<std::string> names;
  for (const auto &table : wanted)
    names.insert(table.ns);
  std::string namespaces; // an array literal; a namespace is a plain name
  for (const auto &ns : names)
    namespaces += (namespaces.empty() ? "{" : ",") + ns;
  namespaces += namespaces.empty() ? "{}" : "}";

  std::map<std::pair<std::string, std::string>, ExistingTable> tables;
  const Answer columns = run(db,
      "SELECT n.nspname, c.relname, a.attname, t.typname, o.collname, a.attnotnull"
      "  FROM pg_catalog.pg_class c"
      "  JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace"
      "  LEFT JOIN pg_catalog.pg_attribute a"
      "    ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped"
      "  LEFT JOIN pg_catalog.pg_type t ON t.oid = a.atttypid"
      "  LEFT JOIN pg_catalog.pg_collation o ON o.oid = a.attcollation"
      " WHERE c.relkind IN ('r', 'p') AND n.nspname = ANY($1::text[])"
      " ORDER BY n.nspname, c.relname, a.attnum",
      namespaces);
  for (int row = 0; row < PQntuples(columns.get()); ++row) {
    const auto at = [&](int field) { return std::string(PQgetvalue(columns.get(), row, field)); };
    ExistingTable &table = tables[{at(0), at(1)}];
    table.ns   = at(0);
    table.name = at(1);
    if (at(2).empty())
      continue; // a table without columns
    std::string type = at(3);
    if (type == "text")
      type += " " + at(4);
    table.columns.push_back({at(2), type, at(5) == "t"});
  }

  const Answer indexes = run(db,
      "SELECT n.nspname, t.relname, i.relname, x.indisunique"
      "  FROM pg_catalog.pg_index x"
      "  JOIN pg_catalog.pg_class i ON i.oid = x.indexrelid"
      "  JOIN pg_catalog.pg_class t ON t.oid = x.indrelid"
      "  JOIN pg_catalog.pg_namespace n ON n.oid = t.relnamespace"
      " WHERE NOT x.indisprimary AND n.nspname = ANY($1::text[])"
      " ORDER BY n.nspname, t.relname, i.relname",
      namespaces);
  for (int row = 0; row < PQntuples(indexes.get()); ++row) {
    const auto at = [&](int field) { return std::string(PQgetvalue(indexes.get(), row, field)); };
    const auto table = tables.find({at(0), at(1)});
    if (table != tables.end())
      table->second.indexes.push_back({at(2), at(3) == "t"});
  }

  std::vector<ExistingTable> out;
  for (auto &entry : tables)
    out.push_back(std::move(entry.second));
  return out;
}

/// An unfinished transaction is rolled back when the connection closes.
ds::Result<Plan> compare(const std::string &uri, const std::vector<Table> &tables,
                         const ISqlDialect &dialect, bool apply) {
  try {
    const Connection db = connect(uri);
    run(db, apply ? "BEGIN" : "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
    if (apply) // two applies at once would both plan from the same state
      run(db, "SELECT pg_catalog.pg_advisory_xact_lock(pg_catalog.hashtext('xpmile.schema'))");
    Plan plan = plan_changes(tables, read_existing(db, tables), dialect);
    if (apply && plan.refused.empty()) {
      for (const auto &statement : plan.statements)
        run(db, statement);
      run(db, "COMMIT");
    }
    return {ds::Status::Ok, std::move(plan), {}};
  } catch (const Failure &e) {
    return {e.status, {}, e.what()};
  }
}

} // namespace

ds::Result<Plan> plan_database(const std::string &uri, const std::vector<Table> &tables,
                               const ISqlDialect &dialect) {
  return compare(uri, tables, dialect, false);
}

ds::Result<Plan> apply_database(const std::string &uri, const std::vector<Table> &tables,
                                const ISqlDialect &dialect) {
  return compare(uri, tables, dialect, true);
}

} // namespace sqldb
