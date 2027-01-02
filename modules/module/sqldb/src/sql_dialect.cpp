#include "sql_dialect.hpp"

namespace sqldb {
namespace {

std::string wrapped(const std::string &text, char mark) {
  std::string out(1, mark);
  for (const char c : text) {
    out += c;
    if (c == mark)
      out += c;
  }
  return out + mark;
}

} // namespace

std::string ISqlDialect::quote(const std::string &name) const { return wrapped(name, '"'); }

std::string ISqlDialect::literal(const ds::Value &value) const {
  if (const auto *text = std::get_if<std::string>(&value))
    return wrapped(*text, '\'');
  if (const auto *number = std::get_if<std::int64_t>(&value))
    return std::to_string(*number);
  if (const auto *flag = std::get_if<bool>(&value))
    return *flag ? "TRUE" : "FALSE";
  return {};
}

std::string PostgresDialect::column_type(ds::Type type) const {
  switch (type) {
  // MongoDB compares bytes, so text does too, whatever the locale.
  case ds::Type::String: return "text COLLATE \"C\"";
  case ds::Type::Int: return "bigint";
  case ds::Type::Decimal: return "numeric";
  case ds::Type::Bool: return "boolean";
  case ds::Type::Timestamp: return "timestamptz";
  case ds::Type::Bytes: return "bytea";
  case ds::Type::Json: return "jsonb";
  case ds::Type::Object:
  case ds::Type::Array: break;
  }
  return {};
}

std::string PostgresDialect::catalog_type(ds::Type type) const {
  switch (type) {
  case ds::Type::String: return "text C"; // the type and its collation
  case ds::Type::Int: return "int8";
  case ds::Type::Decimal: return "numeric";
  case ds::Type::Bool: return "bool";
  case ds::Type::Timestamp: return "timestamptz";
  case ds::Type::Bytes: return "bytea";
  case ds::Type::Json: return "jsonb";
  case ds::Type::Object:
  case ds::Type::Array: break;
  }
  return {};
}

} // namespace sqldb
