#include "validating_store.hpp"

#include <algorithm>

namespace ds {
namespace {

using Fields_ = std::map<std::string, Field>;

/// A field's name for a message. A caller chose it, so it is cut short and
/// kept on one line.
std::string quoted(const std::string &name) {
  std::string safe = name.substr(0, 64);
  std::replace_if(safe.begin(), safe.end(),
                  [](unsigned char c) { return c < 0x20 || c == 0x7f; }, '?');
  return "'" + safe + "'";
}

std::string joined(const std::string &path, const std::string &name) {
  return path.empty() ? name : path + "." + name;
}

const char *type_name(Type type) {
  switch (type) {
  case Type::String: return "string";
  case Type::Int: return "int";
  case Type::Decimal: return "decimal";
  case Type::Bool: return "bool";
  case Type::Timestamp: return "timestamp";
  case Type::Bytes: return "bytes";
  case Type::Json: return "json";
  case Type::Object: return "object";
  case Type::Array: return "array";
  }
  return "?";
}

bool has_type(Type type, const Value &v) {
  switch (type) {
  case Type::String: return std::holds_alternative<std::string>(v);
  case Type::Int: return std::holds_alternative<std::int64_t>(v);
  case Type::Decimal: return std::holds_alternative<Decimal>(v);
  case Type::Bool: return std::holds_alternative<bool>(v);
  case Type::Timestamp: return std::holds_alternative<Timestamp>(v);
  case Type::Bytes: return std::holds_alternative<Bytes>(v);
  case Type::Json: return true;
  case Type::Object: return std::holds_alternative<Document>(v);
  case Type::Array: return std::holds_alternative<Array>(v);
  }
  return false;
}

std::string wrong_type(const std::string &path, Type type) {
  return quoted(path) + " must be " + type_name(type);
}

std::string check_record(const Fields_ &fields, const Document &record,
                         const std::string &path);

/// The name of a required field that an absent @p field leaves out.
std::string first_required(const Field &field, const std::string &path) {
  if (field.required)
    return path;
  if (field.type == Type::Object)
    for (const auto &member : field.fields)
      if (auto found = first_required(member.second, joined(path, member.first)); !found.empty())
        return found;
  return {};
}

/// One element of an array.
std::string check_element(const Field &array, const Value &element, const std::string &path) {
  if (array.of)
    return has_type(*array.of, element) ? std::string{} : wrong_type(path, *array.of);
  const auto *record = std::get_if<Document>(&element);
  return record ? check_record(array.fields, *record, path) : wrong_type(path, Type::Object);
}

std::string check_value(const Field &field, const Value &v, const std::string &path) {
  if (std::holds_alternative<std::nullptr_t>(v))
    return field.required ? quoted(path) + " is required" : std::string{};
  if (!has_type(field.type, v))
    return wrong_type(path, field.type);
  if (!field.values.empty() &&
      std::find(field.values.begin(), field.values.end(), v) == field.values.end())
    return quoted(path) + " is not an allowed value";
  if (field.type == Type::Object)
    return check_record(field.fields, std::get<Document>(v), path);
  if (field.type == Type::Array)
    for (const auto &element : std::get<Array>(v))
      if (auto why = check_element(field, element, path); !why.empty())
        return why;
  return {};
}

/// Every member known and fitting, and nothing required left out.
std::string check_record(const Fields_ &fields, const Document &record,
                         const std::string &path) {
  for (const auto &entry : record) {
    const std::string here = joined(path, entry.first);
    // Every record has an _id, declared or not.
    if (path.empty() && entry.first == "_id") {
      if (!std::holds_alternative<std::string>(entry.second))
        return wrong_type(here, Type::String);
      continue;
    }
    const auto field = fields.find(entry.first);
    if (field == fields.end())
      return "unknown field " + quoted(here);
    if (auto why = check_value(field->second, entry.second, here); !why.empty())
      return why;
  }
  for (const auto &field : fields)
    if (!record.count(field.first))
      if (auto missing = first_required(field.second, joined(path, field.first)); !missing.empty())
        return quoted(missing) + " is required";
  return {};
}

/// The field a dotted path names, through objects only.
const Field *field_at(const Fields_ &fields, const std::string &path, bool &inside_json) {
  const Fields_ *level = &fields;
  std::size_t start = 0;
  for (;;) {
    const std::size_t dot = path.find('.', start);
    const auto found = level->find(path.substr(start, dot - start));
    if (found == level->end())
      return nullptr;
    if (dot == std::string::npos)
      return &found->second;
    if (found->second.type == Type::Json) {
      inside_json = true; // anything goes
      return &found->second;
    }
    if (found->second.type != Type::Object)
      return nullptr;
    level = &found->second.fields;
    start = dot + 1;
  }
}

} // namespace

std::string check_insert(const Schema &schema, const Document &record) {
  return check_record(schema.fields, record, "");
}

std::string check_change(const Schema &schema, const Change &change) {
  for (const auto &step : change.steps()) {
    if (step.field == "_id")
      return "'_id' cannot be changed";
    bool inside_json = false;
    const Field *field = field_at(schema.fields, step.field, inside_json);
    if (!field)
      return "unknown field " + quoted(step.field);
    if (inside_json)
      continue;
    std::string why;
    switch (step.op) {
    case Change::Op::Set:
      why = check_value(*field, step.value, step.field);
      break;
    case Change::Op::Increment:
      if (field->type != Type::Int)
        why = quoted(step.field) + " is not an int";
      break;
    case Change::Op::Append:
      why = field->type == Type::Array ? check_element(*field, step.value, step.field)
                                       : quoted(step.field) + " is not an array";
      break;
    }
    if (!why.empty())
      return why;
  }
  return {};
}

const Schema *ValidatingStore::schema_for(const Collection &c) const {
  const auto found = schemas_.find(c.ns + "." + c.name);
  return found == schemas_.end() ? nullptr : &found->second;
}

bool ValidatingStore::refuses(const Collection &c, const std::string &why) const {
  if (why.empty())
    return false;
  if (report_)
    report_(c.ns + "." + c.name + ": " + why);
  return mode_ == Mode::Enforce;
}

Result<std::string> ValidatingStore::insert_one(const Collection &c, const Document &d) {
  if (const Schema *schema = schema_for(c)) {
    const std::string why = check_insert(*schema, d);
    if (refuses(c, why))
      return {Status::Invalid, {}, why};
  }
  return inner_.insert_one(c, d);
}

Result<std::size_t> ValidatingStore::insert_many(const Collection &c,
                                                 const std::vector<Document> &d) {
  const Schema *schema = schema_for(c);
  if (!schema)
    return inner_.insert_many(c, d);
  // As for any failing record: the others are still inserted.
  std::vector<Document> accepted;
  for (const auto &record : d)
    if (!refuses(c, check_insert(*schema, record)))
      accepted.push_back(record);
  if (accepted.empty() && !d.empty())
    return {Status::Ok, 0, {}};
  return inner_.insert_many(c, accepted);
}

Result<std::size_t> ValidatingStore::update(const Collection &c, const Filter &f,
                                            const Change &change) {
  if (const Schema *schema = schema_for(c)) {
    const std::string why = check_change(*schema, change);
    if (refuses(c, why))
      return {Status::Invalid, 0, why};
  }
  return inner_.update(c, f, change);
}

} // namespace ds
