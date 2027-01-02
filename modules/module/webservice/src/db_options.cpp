#include "db_options.hpp"

namespace {

DbOptions fail(const std::string &why) {
  DbOptions o;
  o.error = why;
  return o;
}

} // namespace

namespace {

/// --db-backend sql, which so far only prepares the database.
DbOptions resolve_sql(const DbOptionsInput &in) {
  if (!in.uri.empty())
    return fail("--mongo-db-uri cannot be given with --db-backend sql");
  if (in.remote_db || in.location == "remote")
    return fail("--sql-plan and --sql-apply run where the database is, not remotely");
  if (in.sql_plan && in.sql_apply)
    return fail("give --sql-plan or --sql-apply, not both");
  if (!in.sql_plan && !in.sql_apply)
    return fail("the server cannot run on SQL yet; only --sql-plan and --sql-apply");
  if (in.sql_uri.rfind("postgresql://", 0) != 0 && in.sql_uri.rfind("postgres://", 0) != 0)
    return fail("--sql-uri is required and must start with postgresql://");
  return {};
}

} // namespace

DbOptions resolve_db_options(const DbOptionsInput &in) {
  if (!in.backend.empty() && in.backend != "mongo" && in.backend != "sql")
    return fail("--db-backend must be mongo or sql");
  if (in.backend == "sql")
    return resolve_sql(in);
  if (!in.sql_uri.empty() || in.sql_plan || in.sql_apply)
    return fail("--sql-uri, --sql-plan and --sql-apply need --db-backend sql");

  if (!in.location.empty() && in.location != "local" && in.location != "remote")
    return fail("--db-location must be local or remote");
  if (in.location == "local" && in.remote_db)
    return fail("--remote-db contradicts --db-location local");

  DbOptions o;
  o.remote = in.remote_db || in.location == "remote";

  if (!o.remote) {
    if (!in.agent_port.empty() || !in.tls_cert.empty() ||
        !in.tls_key.empty() || !in.tls_ca.empty())
      return fail("--agent-port and --tls-* need --db-location remote");
    // The URI holds a password, so the message does not repeat it.
    if (!in.uri.empty() && in.uri.rfind("mongodb://", 0) != 0 &&
        in.uri.rfind("mongodb+srv://", 0) != 0)
      return fail("--mongo-db-uri must start with mongodb:// or mongodb+srv://");
    return o;
  }

  if (in.tls_cert.empty() || in.tls_key.empty() || in.tls_ca.empty())
    return fail("--db-location remote needs --tls-cert, --tls-key and --tls-ca");
  return o;
}
