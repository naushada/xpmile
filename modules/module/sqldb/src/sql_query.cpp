#include "sql_query.hpp"

#include "json.hpp"

#include <cctype>
#include <cstdio>

namespace sqldb {
namespace {

using Fields = std::map<std::string, ds::Field>;

nlohmann::json to_json(const ds::Value &value) {
  if (std::holds_alternative<std::nullptr_t>(value))
    return nullptr;
  if (const auto *b = std::get_if<bool>(&value))
    return *b;
  if (const auto *i = std::get_if<std::int64_t>(&value))
    return *i;
  if (const auto *d = std::get_if<double>(&value))
    return *d;
  if (const auto *s = std::get_if<std::string>(&value))
    return *s;
  if (const auto *a = std::get_if<ds::Array>(&value)) {
    auto out = nlohmann::json::array();
    for (const auto &item : *a)
      out.push_back(to_json(item));
    return out;
  }
  if (const auto *doc = std::get_if<ds::Document>(&value)) {
    auto out = nlohmann::json::object();
    for (const auto &[key, item] : *doc)
      out[key] = to_json(item);
    return out;
  }
  throw BadQuery("a json field cannot hold a timestamp, decimal or bytes");
}

std::string hex(const std::vector<std::uint8_t> &data) {
  static const char digits[] = "0123456789abcdef";
  std::string out = "\\x";
  for (const auto byte : data) {
    out += digits[byte >> 4];
    out += digits[byte & 15];
  }
  return out;
}

const char *kAlias = "t";
const char *kChild = "a";

/// One comparison on a column. @p negated turns "equals" into "has no such".
std::string compare(const std::string &column, ds::Filter::Op op, const ds::Array &values,
                    ds::Type type, bool lower_case, Params &params, const ISqlDialect &dialect) {
  using Op = ds::Filter::Op;
  const auto bound = [&](const ds::Value &v) {
    return bind_value(v, type, lower_case, params, dialect);
  };
  const auto is_null = [](const ds::Value &v) { return std::holds_alternative<std::nullptr_t>(v); };
  switch (op) {
  case Op::Equals:
    return is_null(values.at(0)) ? column + " IS NULL" : column + " = " + bound(values.at(0));
  case Op::OneOf: {
    std::string list;
    for (const auto &v : values)
      list += (list.empty() ? "" : ", ") + bound(v);
    return list.empty() ? "FALSE" : column + " IN (" + list + ")";
  }
  case Op::AtLeast:
    return column + " >= " + bound(values.at(0));
  case Op::AtMost:
    return column + " <= " + bound(values.at(0));
  case Op::NotEqual: // a missing value is not equal, as in MongoDB
    return column + " IS DISTINCT FROM " + bound(values.at(0));
  case Op::Absent:
    return column + " IS NULL";
  case Op::Element:
    break;
  }
  throw BadQuery("an element condition needs an array of records");
}

/// The columns and arrays under an object, for "is absent".
void leaves(const Fields &fields, const std::string &prefix, std::vector<std::string> &columns,
            std::vector<const ds::Field *> &arrays) {
  for (const auto &[name, field] : fields) {
    if (field.type == ds::Type::Object)
      leaves(field.fields, prefix + name + "__", columns, arrays);
    else if (field.type == ds::Type::Array)
      arrays.push_back(&field);
    else
      columns.push_back(prefix + name);
  }
}

class Builder {
public:
  Builder(const ds::Schema &schema, Params &params, const ISqlDialect &dialect)
      : schema_(schema), params_(params), dialect_(dialect) {}

  std::string condition(const ds::Filter::Condition &c) {
    using Op = ds::Filter::Op;
    const Location at = locate(schema_, c.field);

    if (at.array) {
      if (c.op == Op::Element) {
        if (!at.whole_array || at.array->of || c.element.empty())
          throw BadQuery("'" + c.field + "' cannot take an element condition");
        std::string all;
        for (const auto &each : c.element)
          all += " AND " + in_element(*at.array, each);
        return exists(*at.array, all);
      }
      if (at.whole_array && !at.array->of) {
        if (c.op != Op::Absent)
          throw BadQuery("'" + c.field + "' is an array of records");
        return "NOT " + exists(*at.array, "");
      }
      const std::string column = child(at.column);
      const ds::Type    type   = at.whole_array ? *at.array->of : type_of(at);
      const bool        lower  = at.field && at.field->lower_case;
      // "not equal" and "absent" are about all elements, the others about any.
      if (c.op == Op::NotEqual)
        return "NOT " + exists(*at.array, " AND " + compare(column, Op::Equals, c.values, type,
                                                            lower, params_, dialect_));
      if (c.op == Op::Absent)
        return "NOT " + exists(*at.array, " AND " + column + " IS NOT NULL");
      return exists(*at.array,
                    " AND " + compare(column, c.op, c.values, type, lower, params_, dialect_));
    }

    if (at.field && at.field->type == ds::Type::Object) {
      if (c.op != Op::Absent)
        throw BadQuery("'" + c.field + "' is an object");
      std::vector<std::string>       columns;
      std::vector<const ds::Field *> arrays;
      leaves(at.field->fields, at.column + "__", columns, arrays);
      std::string out = "TRUE";
      for (const auto &column : columns)
        out += " AND " + root(column) + " IS NULL";
      for (const auto *array : arrays)
        out += " AND NOT " + exists(*array, "");
      return "(" + out + ")";
    }
    return compare(root(at.column), c.op, c.values, type_of(at),
                   at.field && at.field->lower_case, params_, dialect_);
  }

private:
  static ds::Type type_of(const Location &at) {
    return at.field ? at.field->type : ds::Type::String; // "_id"
  }
  std::string root(const std::string &column) const {
    return std::string(kAlias) + "." + dialect_.quote(column);
  }
  std::string child(const std::string &column) const {
    return std::string(kChild) + "." + dialect_.quote(column);
  }

  /// A row of @p array belonging to this record that also satisfies @p rest.
  std::string exists(const ds::Field &array, const std::string &rest) const {
    return "EXISTS (SELECT 1 FROM " + dialect_.quote(schema_.ns) + "." +
           dialect_.quote(array.table) + " " + kChild + " WHERE " + child("parent_id") + " = " +
           root("_id") + rest + ")";
  }

  /// One of the conditions that a single element must satisfy.
  std::string in_element(const ds::Field &array, const ds::Filter::Condition &c) {
    ds::Schema element;
    element.fields = array.fields;
    const Location at = locate(element, c.field);
    if (at.array || (at.field && at.field->type == ds::Type::Object))
      throw BadQuery("'" + c.field + "' cannot be compared inside an element");
    return compare(child(at.column), c.op, c.values, type_of(at),
                   at.field && at.field->lower_case, params_, dialect_);
  }

  const ds::Schema  &schema_;
  Params            &params_;
  const ISqlDialect &dialect_;
};

} // namespace

Location locate(const ds::Schema &schema, const std::string &path) {
  Location out;
  if (path == "_id") {
    out.column = "_id";
    return out;
  }
  const Fields *level = &schema.fields;
  std::size_t   start = 0;
  std::string   prefix;
  for (;;) {
    const std::size_t dot  = path.find('.', start);
    const std::string name = path.substr(start, dot - start);
    const auto found       = level->find(name);
    if (found == level->end())
      throw BadQuery("there is no field '" + path.substr(0, 64) + "'");
    const ds::Field &field = found->second;
    const bool last        = dot == std::string::npos;

    if (field.type == ds::Type::Array) {
      if (out.array)
        throw BadQuery("'" + path + "' goes into two arrays");
      out.array = &field;
      if (last) {
        out.whole_array = true;
        out.column      = "value";
        return out;
      }
      if (field.of)
        throw BadQuery("'" + path + "' goes into an array of plain values");
      level = &field.fields;
      prefix.clear(); // the child table's columns start afresh
    } else if (last) {
      out.field  = &field;
      out.column = prefix + name;
      return out;
    } else if (field.type == ds::Type::Object) {
      level = &field.fields;
      prefix += name + "__";
    } else {
      throw BadQuery("'" + path + "' goes into a field that has no members");
    }
    start = dot + 1;
  }
}

std::string bind_value(const ds::Value &value, ds::Type type, bool lower_case, Params &params,
                 const ISqlDialect &dialect) {
  std::optional<std::string> text;
  if (!std::holds_alternative<std::nullptr_t>(value)) {
    switch (type) {
    case ds::Type::String:
      if (const auto *s = std::get_if<std::string>(&value)) {
        text = *s;
        if (lower_case)
          for (auto &c : *text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (text->find('\0') != std::string::npos)
          throw BadQuery("text cannot hold a zero byte");
      }
      break;
    case ds::Type::Int:
      if (const auto *i = std::get_if<std::int64_t>(&value))
        text = std::to_string(*i);
      break;
    case ds::Type::Decimal:
      if (const auto *d = std::get_if<ds::Decimal>(&value))
        text = d->text;
      break;
    case ds::Type::Bool:
      if (const auto *b = std::get_if<bool>(&value))
        text = *b ? "true" : "false";
      break;
    case ds::Type::Timestamp:
      if (const auto *t = std::get_if<ds::Timestamp>(&value))
        text = std::to_string(t->ms);
      break;
    case ds::Type::Bytes:
      if (const auto *y = std::get_if<ds::Bytes>(&value))
        text = hex(y->data);
      break;
    case ds::Type::Json:
      text = to_json(value).dump();
      break;
    case ds::Type::Object:
    case ds::Type::Array:
      break;
    }
    if (!text)
      throw BadQuery("a value is not of its field's type");
  }
  params.push_back(std::move(text));
  const std::string placeholder = dialect.placeholder(params.size());
  return type == ds::Type::Timestamp ? dialect.timestamp_from_ms(placeholder) : placeholder;
}

std::string where_clause(const ds::Schema &schema, const ds::Filter &filter, Params &params,
                         const ISqlDialect &dialect) {
  Builder     builder(schema, params, dialect);
  std::string out;
  for (const auto &condition : filter.conditions())
    out += (out.empty() ? "" : " AND ") + builder.condition(condition);
  return out.empty() ? "TRUE" : out;
}

} // namespace sqldb
