#ifndef DB_OPTIONS_HPP
#define DB_OPTIONS_HPP

#include <string>

/**
 * @file db_options.hpp
 * @brief Where the database is, and whether the startup options agree with it
 *        (docs/design/sqldb/sqldb-design.md, section 1.2).
 */

/// The database-related command line options, as given. Empty means not given.
struct DbOptionsInput {
  std::string location;       ///< --db-location: "local" or "remote"
  bool        remote_db = false; ///< --remote-db, short for --db-location remote
  std::string uri;            ///< --mongo-db-uri
  std::string agent_port;     ///< --agent-port
  std::string tls_cert;       ///< --tls-cert
  std::string tls_key;        ///< --tls-key
  std::string tls_ca;         ///< --tls-ca
  std::string backend;        ///< --db-backend: "mongo" (default) or "sql"
  std::string sql_uri;        ///< --sql-uri
  bool        sql_plan = false;  ///< --sql-plan
  bool        sql_apply = false; ///< --sql-apply
};

struct DbOptions {
  bool        remote = false; ///< reach the database through wsdbagent
  std::string error;          ///< why the server must not start; empty if it may
};

DbOptions resolve_db_options(const DbOptionsInput &in);

#endif // DB_OPTIONS_HPP
