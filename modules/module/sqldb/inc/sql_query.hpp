#ifndef SQLDB_SQL_QUERY_HPP
#define SQLDB_SQL_QUERY_HPP

/**
 * @file sql_query.hpp
 * @brief Turns the neutral filters and values into SQL with bound parameters
 *        (docs/design/sqldb/sqldb-design.md, section 7). Needs no database.
 *        Identifiers come from the schema only, never from a caller.
 */

#include "sql_dialect.hpp"

#include <stdexcept>

namespace sqldb {

/// A request that the schema cannot express. The message holds no values.
struct BadQuery : std::runtime_error {
  using std::runtime_error::runtime_error;
};

/// A statement's bound parameters; an empty one is NULL.
using Params = std::vector<std::optional<std::string>>;

/// Where a dotted field path lives.
struct Location {
  const ds::Field *field = nullptr;  ///< null for "_id"
  const ds::Field *array = nullptr;  ///< the array the path goes into, if any
  std::string      column;           ///< in the table or, with array, the child table
  bool             whole_array = false; ///< the path names the array itself
};

Location locate(const ds::Schema &schema, const std::string &path);

/// Adds @p value to @p params as a @p type and returns the SQL that stands for it.
std::string bind_value(const ds::Value &value, ds::Type type, bool lower_case, Params &params,
                 const ISqlDialect &dialect);

/// The condition, for the table aliased "t"; "TRUE" when there is none.
std::string where_clause(const ds::Schema &schema, const ds::Filter &filter, Params &params,
                         const ISqlDialect &dialect);

} // namespace sqldb

#endif // SQLDB_SQL_QUERY_HPP
