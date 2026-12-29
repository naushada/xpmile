#ifndef DATASTORE_SCHEMA_HPP
#define DATASTORE_SCHEMA_HPP

/**
 * @file schema.hpp
 * @brief Lua schema files: one collection each, used by both backends
 *        (docs/design/sqldb/sqldb-design.md, sections 4 and 5).
 */

#include "datastore.hpp"

#include <optional>

namespace ds {

enum class Access { None, Read, Write, ReadWrite };
/// What each named role may do; a role not named inherits from above.
using RoleAccess = std::map<std::string, Access>;

enum class Type { String, Int, Decimal, Bool, Timestamp, Bytes, Json, Object, Array };

/// Field combinations that must be unique.
using Unique = std::vector<std::vector<std::string>>;

struct Field {
  Type type = Type::String;
  bool required      = false;
  bool unique        = false;
  bool index         = false;
  bool set_by_server = false;
  bool lower_case    = false;
  std::optional<Value> default_value;
  Array                values;  ///< the allowed values; empty means any
  RoleAccess           access;
  std::string          table;   ///< child table of an array
  std::optional<Type>  of;      ///< element type of an array of plain values
  Unique               unique_together; ///< on the members of an array
  std::map<std::string, Field> fields;  ///< members of an object or array
};

/// Which records are a caller's own.
struct Owner {
  std::string field;
  std::string equals; ///< e.g. "principal.account_code"
};

/// Unique only among records whose fields have these values.
struct UniqueWhere {
  std::vector<std::string> fields;
  Document                 where;
};

struct Expiry {
  std::string  field;
  std::int64_t after = 0;
};

enum class Scope { Any, Own };

struct Schema {
  std::string  ns;
  std::string  collection;
  std::int64_t version = 0;
  RoleAccess   access;
  /// operation ("read", ...) -> role -> scope; a role not listed may not.
  std::map<std::string, std::map<std::string, Scope>> operations;
  std::optional<Owner>     owner;
  Unique                   unique;
  std::vector<UniqueWhere> unique_where;
  std::string              once; ///< the field claim_once sets
  std::optional<Expiry>    expiry;
  std::map<std::string, Field> fields;
};

/**
 * Runs one schema file in an empty environment, with a memory and an
 * instruction limit. Invalid, with the reason, for anything not understood:
 * there is no partial schema.
 *
 * @param name used in error messages
 */
Result<Schema> load_schema(const std::string &source, const std::string &name);

} // namespace ds

#endif // DATASTORE_SCHEMA_HPP
