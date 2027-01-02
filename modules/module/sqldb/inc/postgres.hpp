#ifndef SQLDB_POSTGRES_HPP
#define SQLDB_POSTGRES_HPP

/**
 * @file postgres.hpp
 * @brief --sql-plan and --sql-apply: compares the schemas' tables with what a
 *        PostgreSQL database holds (docs/design/sqldb/sqldb-design.md,
 *        section 6). Errors never repeat the address, which holds a password.
 */

#include "ddl.hpp"

namespace sqldb {

/// What apply_database() would do. Changes nothing.
ds::Result<Plan> plan_database(const std::string &uri, const std::vector<Table> &tables,
                               const ISqlDialect &dialect);

/// Makes the changes in one transaction; none at all if any is refused.
ds::Result<Plan> apply_database(const std::string &uri, const std::vector<Table> &tables,
                                const ISqlDialect &dialect);

} // namespace sqldb

#endif // SQLDB_POSTGRES_HPP
