#ifndef SQLDB_PREPARE_HPP
#define SQLDB_PREPARE_HPP

#include "schema.hpp"
#include "validating_store.hpp" // ds::Schemas

#include <string>

namespace sqldb {

/// What --sql-plan and --sql-apply do: print the SQL and perhaps run it.
/// Returns the program's exit code.
int plan_command(const std::string &uri, const ds::Schemas &schemas, bool apply);

/// Why a server or agent may not start on this database; empty when it may.
std::string start_problem(const std::string &uri, const ds::Schemas &schemas);

} // namespace sqldb

#endif // SQLDB_PREPARE_HPP
