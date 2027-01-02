#ifndef SQLDB_SQL_DIALECT_HPP
#define SQLDB_SQL_DIALECT_HPP

/**
 * @file sql_dialect.hpp
 * @brief Everything that standard SQL cannot express the same way everywhere
 *        (docs/design/sqldb/sqldb-design.md, section 3).
 */

#include "schema.hpp"

namespace sqldb {

class ISqlDialect {
public:
  virtual ~ISqlDialect() = default;

  /// The column type for a plain field type; empty for Object and Array.
  virtual std::string column_type(ds::Type type) const = 0;

  /// The same type as the database's catalog names it.
  virtual std::string catalog_type(ds::Type type) const = 0;

  /// A name from a schema, quoted.
  virtual std::string quote(const std::string &name) const;
  /// A string, integer or bool as it is written in SQL; empty for anything else.
  virtual std::string literal(const ds::Value &value) const;
};

class PostgresDialect : public ISqlDialect {
public:
  std::string column_type(ds::Type type) const override;
  std::string catalog_type(ds::Type type) const override;
};

} // namespace sqldb

#endif // SQLDB_SQL_DIALECT_HPP
