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
  std::vector<Index>                    indexes; ///< unique rules are indexes too
};

/// Every table of every schema, each before the child tables of its arrays.
ds::Result<std::vector<Table>> tables_of(const ds::Schemas &schemas);

/// tables_of() and the table SqlStore keeps stored files in.
ds::Result<std::vector<Table>> store_tables(const ds::Schemas &schemas);

/// The SQL that creates @p tables in an empty database.
std::string create_sql(const std::vector<Table> &tables, const ISqlDialect &dialect);

/// A table as the database has it.
struct ExistingColumn {
  std::string name;
  std::string type; ///< as ISqlDialect::catalog_type names it
  bool        not_null = false;
};
struct ExistingIndex {
  std::string name;
  bool        unique = false;
};
struct ExistingTable {
  std::string                 ns;
  std::string                 name;
  std::vector<ExistingColumn> columns;
  std::vector<ExistingIndex>  indexes; ///< without the primary key's
};

struct Plan {
  std::vector<std::string> statements; ///< safe to run, in order
  std::vector<std::string> refused;    ///< to be done by hand first
};

/// What makes a database holding @p actual hold @p wanted. New tables, new
/// optional columns and new indexes are made; everything else is refused.
Plan plan_changes(const std::vector<Table> &wanted, const std::vector<ExistingTable> &actual,
                  const ISqlDialect &dialect);

} // namespace sqldb

#endif // SQLDB_DDL_HPP
