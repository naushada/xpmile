#ifndef SQLDB_DDL_HPP
#define SQLDB_DDL_HPP

/**
 * @file ddl.hpp
 * @brief The SQL tables of the Lua schemas, and the SQL that creates them
 *        (docs/design/sqldb/sqldb-design.md, section 6). The same schemas
 *        always give the same text.
 */

#include "sql_dialect.hpp"
#include "validating_store.hpp"

namespace sqldb {

struct Column {
  std::string              name;
  ds::Type                 type = ds::Type::String;
  bool                     not_null = false;
  std::optional<ds::Value> default_value;
};

struct Index {
  std::string              name;
  std::vector<std::string> columns;
  bool                     unique = false;
  ds::Document             where; ///< only records with these values
};

struct Table {
  std::string                           ns;
  std::string                           name;
  std::vector<Column>                   columns;
  std::vector<std::string>              primary_key;
  std::string                           parent; ///< table whose array this is
  std::vector<std::vector<std::string>> unique;
  std::vector<Index>                    indexes;
};

/// Every table of every schema, each before the child tables of its arrays.
ds::Result<std::vector<Table>> tables_of(const ds::Schemas &schemas);

/// The SQL that creates @p tables in an empty database.
std::string create_sql(const std::vector<Table> &tables, const ISqlDialect &dialect);

} // namespace sqldb

#endif // SQLDB_DDL_HPP
