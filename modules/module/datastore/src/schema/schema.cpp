#include "schema.hpp"

#include <lua.hpp>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <set>
#include <stdexcept>

namespace ds {
namespace {

// A schema file needs a small fraction of each of these.
constexpr std::size_t kMemoryBytes  = 4 * 1024 * 1024;
constexpr int         kInstructions = 1000000;
constexpr int         kMaxDepth     = 32;
constexpr int         kMaxValues    = 10000;
constexpr std::size_t kMaxName      = 63; // PostgreSQL's identifier limit

struct Problem : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// ── running the file ────────────────────────────────────────────────────────

struct Memory {
  std::size_t used  = 0;
  std::size_t limit = kMemoryBytes;
};

void *limited_alloc(void *ud, void *ptr, std::size_t osize, std::size_t nsize) {
  auto &memory = *static_cast<Memory *>(ud);
  const std::size_t old = ptr ? osize : 0; // for a new block osize is a tag
  if (nsize == 0) {
    std::free(ptr);
    memory.used -= old;
    return nullptr;
  }
  if (nsize > old && memory.used - old + nsize > memory.limit)
    return nullptr;
  void *block = std::realloc(ptr, nsize);
  if (block)
    memory.used = memory.used - old + nsize;
  return block;
}

void too_long(lua_State *L, lua_Debug *) {
  luaL_error(L, "instruction limit exceeded");
}

/// The Lua value at the top of the stack as a neutral one.
Value convert(lua_State *L, int depth, int &values) {
  if (depth > kMaxDepth)
    throw Problem("tables are nested too deep");
  if (++values > kMaxValues)
    throw Problem("too many values");
  switch (lua_type(L, -1)) {
  case LUA_TBOOLEAN:
    return Value(static_cast<bool>(lua_toboolean(L, -1)));
  case LUA_TNUMBER:
    if (lua_isinteger(L, -1))
      return Value(static_cast<std::int64_t>(lua_tointeger(L, -1)));
    return Value(static_cast<double>(lua_tonumber(L, -1)));
  case LUA_TSTRING: {
    std::size_t length = 0;
    const char *text = lua_tolstring(L, -1, &length);
    return Value(std::string(text, length));
  }
  case LUA_TTABLE:
    break;
  default:
    throw Problem(std::string("a ") + luaL_typename(L, -1) + " is not allowed");
  }

  if (!lua_checkstack(L, 3))
    throw Problem("tables are nested too deep");
  Document                        named;
  std::map<lua_Integer, Value>    numbered;
  lua_pushnil(L);
  while (lua_next(L, -2) != 0) {
    Value value = convert(L, depth + 1, values);
    lua_pop(L, 1);
    // lua_tolstring would change a number key and break lua_next
    if (lua_type(L, -1) == LUA_TSTRING)
      named.emplace(lua_tostring(L, -1), std::move(value));
    else if (lua_isinteger(L, -1))
      numbered.emplace(lua_tointeger(L, -1), std::move(value));
    else
      throw Problem("a table key must be a name or a position");
  }
  if (numbered.empty())
    return Value(std::move(named));
  if (!named.empty() || numbered.begin()->first != 1 ||
      numbered.rbegin()->first != static_cast<lua_Integer>(numbered.size()))
    throw Problem("a table must be either a list or named entries");
  Array list;
  for (auto &entry : numbered)
    list.push_back(std::move(entry.second));
  return Value(std::move(list));
}

/// What the file returned.
Value evaluate(const std::string &source, const std::string &name) {
  Memory memory;
  std::unique_ptr<lua_State, void (*)(lua_State *)> state(
      lua_newstate(limited_alloc, &memory), lua_close);
  if (!state)
    throw Problem("cannot start Lua");
  lua_State *L = state.get();
  // No library is opened, so the file sees an empty environment. Text only:
  // Lua does not verify bytecode.
  lua_sethook(L, too_long, LUA_MASKCOUNT, kInstructions);
  if (luaL_loadbufferx(L, source.data(), source.size(), ("@" + name).c_str(), "t") != LUA_OK ||
      lua_pcall(L, 0, 1, 0) != LUA_OK) {
    const char *why = lua_tostring(L, -1);
    throw Problem(why ? why : "failed without a message");
  }
  memory.limit = static_cast<std::size_t>(-1); // reading the result must not fail
  int values = 0;
  return convert(L, 0, values);
}

// ── reading the result ──────────────────────────────────────────────────────

/// @p value as named entries. An empty list and an empty table look the same.
const Document &table(const Value &value, const std::string &what) {
  static const Document empty;
  if (const auto *named = std::get_if<Document>(&value))
    return *named;
  if (const auto *list = std::get_if<Array>(&value); list && list->empty())
    return empty;
  throw Problem(what + " must be a table of named entries");
}

const Array &list(const Value &value, const std::string &what) {
  static const Array empty;
  if (const auto *items = std::get_if<Array>(&value))
    return *items;
  if (const auto *named = std::get_if<Document>(&value); named && named->empty())
    return empty;
  throw Problem(what + " must be a list");
}

template <typename T>
const T &as(const Value &value, const std::string &what, const char *type) {
  if (const auto *typed = std::get_if<T>(&value))
    return *typed;
  throw Problem(what + " must be " + type);
}

const std::string &text(const Value &v, const std::string &what) {
  return as<std::string>(v, what, "a string");
}

const Value &required(const Document &d, const char *key, const std::string &what) {
  const auto found = d.find(key);
  if (found == d.end())
    throw Problem(what + " has no '" + key + "'");
  return found->second;
}

void only(const Document &d, const std::set<std::string> &keys, const std::string &what) {
  for (const auto &entry : d)
    if (!keys.count(entry.first))
      throw Problem(what + ": unknown entry '" + entry.first + "'");
}

/// ^[A-Za-z][A-Za-z0-9_]*$ without "__", or "_id".
void check_name(const std::string &name) {
  const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
  const bool shape = !name.empty() && letter(name[0]) &&
                     std::all_of(name.begin(), name.end(), [&](char c) {
                       return letter(c) || (c >= '0' && c <= '9') || c == '_';
                     }) &&
                     name.find("__") == std::string::npos;
  if (!shape && name != "_id")
    throw Problem("bad name '" + name + "'");
  if (name.size() > kMaxName)
    throw Problem("name longer than 63 bytes: " + name);
}

const std::set<std::string> kRoles{"Admin", "Employee", "Customer", "service"};

void check_role(const std::string &role) {
  // "system" is deliberately absent: a schema cannot grant it.
  if (!kRoles.count(role))
    throw Problem("unknown role '" + role + "'");
}

RoleAccess read_access(const Value &value, const std::string &what) {
  static const std::map<std::string, Access> levels{
      {"-", Access::None}, {"r", Access::Read}, {"w", Access::Write}, {"rw", Access::ReadWrite}};
  RoleAccess out;
  for (const auto &entry : table(value, what + " access")) {
    check_role(entry.first);
    const auto level = levels.find(text(entry.second, what + " access"));
    if (level == levels.end())
      throw Problem(what + ": access must be \"-\", \"r\", \"w\" or \"rw\"");
    out[entry.first] = level->second;
  }
  return out;
}

/// The field at a dotted path, going into objects and arrays.
const Field &field_at(const std::map<std::string, Field> &fields, const std::string &path) {
  const std::map<std::string, Field> *level = &fields;
  std::size_t start = 0;
  for (;;) {
    const std::size_t dot = path.find('.', start);
    const auto found = level->find(path.substr(start, dot - start));
    if (found == level->end())
      throw Problem("there is no field '" + path + "'");
    if (dot == std::string::npos)
      return found->second;
    level = &found->second.fields;
    start = dot + 1;
  }
}

std::vector<std::string> field_names(const Value &value,
                                     const std::map<std::string, Field> &fields,
                                     const std::string &what) {
  std::vector<std::string> out;
  for (const auto &item : list(value, what)) {
    out.push_back(text(item, what));
    field_at(fields, out.back());
  }
  if (out.empty())
    throw Problem(what + " names no field");
  return out;
}

Unique read_unique(const Value &value, const std::map<std::string, Field> &fields,
                   const std::string &what) {
  Unique out;
  for (const auto &combination : list(value, what + " unique"))
    out.push_back(field_names(combination, fields, what + " unique"));
  return out;
}

bool fits(Type type, const Value &value) {
  switch (type) {
  case Type::String:
  case Type::Decimal: return std::holds_alternative<std::string>(value);
  case Type::Int:
  case Type::Timestamp: return std::holds_alternative<std::int64_t>(value);
  case Type::Bool: return std::holds_alternative<bool>(value);
  default: return false;
  }
}

std::map<std::string, Field> read_fields(const Value &value, const std::string &column);

/// @param column the flattened column name so far, without the field's own
Field read_field(const std::string &name, const Value &value, const std::string &column) {
  static const std::map<std::string, Type> types{
      {"string", Type::String}, {"int", Type::Int},       {"decimal", Type::Decimal},
      {"bool", Type::Bool},     {"timestamp", Type::Timestamp}, {"bytes", Type::Bytes},
      {"json", Type::Json},     {"object", Type::Object}, {"array", Type::Array}};
  const std::string what = "field '" + name + "'";
  const Document &spec = table(value, what);
  only(spec, {"type", "required", "unique", "index", "default", "values", "case", "access",
              "set_by", "fields", "of", "table"}, what);

  Field field;
  const std::string &type = text(required(spec, "type", what), what + " type");
  const auto known = types.find(type);
  if (known == types.end())
    throw Problem(what + ": unknown type '" + type + "'");
  field.type = known->second;

  for (const auto &entry : spec) {
    const auto &key = entry.first;
    const auto &v   = entry.second;
    const std::string here = what + " " + key;
    if (key == "required") field.required = as<bool>(v, here, "true or false");
    else if (key == "index") field.index = as<bool>(v, here, "true or false");
    else if (key == "unique" && field.type != Type::Array)
      field.unique = as<bool>(v, here, "true or false");
    else if (key == "access") field.access = read_access(v, what);
    else if (key == "set_by") {
      if (text(v, here) != "server")
        throw Problem(here + " can only be \"server\"");
      field.set_by_server = true;
    } else if (key == "case") {
      if (field.type != Type::String || text(v, here) != "lower")
        throw Problem(what + ": case can only be \"lower\", on a string");
      field.lower_case = true;
    } else if (key == "default") {
      if (!fits(field.type, v))
        throw Problem(what + ": default is not of the field's type");
      field.default_value = v;
    } else if (key == "values") {
      for (const auto &allowed : list(v, here)) {
        if (!fits(field.type, allowed))
          throw Problem(what + ": values are not all of the field's type");
        field.values.push_back(allowed);
      }
    }
  }

  // An array holds either records ('fields') or plain values ('of').
  const bool members = spec.count("fields") != 0;
  const bool plain   = spec.count("of") != 0;
  if (field.type == Type::Array ? members == plain
                                : plain || members != (field.type == Type::Object))
    throw Problem(what + ": objects have 'fields', arrays 'fields' or 'of', others neither");
  if ((field.type == Type::Array) != (spec.count("table") != 0))
    throw Problem(what + ": arrays have a 'table', others do not");

  const std::string flat = column.empty() ? name : column + "__" + name;
  if (flat.size() > kMaxName)
    throw Problem("column name longer than 63 bytes: " + flat);
  if (field.type == Type::Array) {
    field.table = text(spec.at("table"), what + " table");
    check_name(field.table);
    if (plain) {
      const std::string &of = text(spec.at("of"), what + " of");
      const auto element = types.find(of);
      if (element == types.end() || element->second >= Type::Json)
        throw Problem(what + ": an array cannot be of '" + of + "'");
      field.of = element->second;
      if (spec.count("unique"))
        throw Problem(what + ": 'unique' needs 'fields'");
    } else {
      field.fields = read_fields(spec.at("fields"), ""); // a table of its own
      if (const auto unique = spec.find("unique"); unique != spec.end())
        field.unique_together = read_unique(unique->second, field.fields, what);
    }
  } else if (field.type == Type::Object) {
    field.fields = read_fields(spec.at("fields"), flat);
  }
  return field;
}

std::map<std::string, Field> read_fields(const Value &value, const std::string &column) {
  std::map<std::string, Field> out;
  for (const auto &entry : table(value, "fields")) {
    check_name(entry.first);
    out.emplace(entry.first, read_field(entry.first, entry.second, column));
  }
  return out;
}

Schema read_schema(const Value &value) {
  const Document &root = table(value, "the file must return a table; it");
  only(root, {"collection", "namespace", "version", "access", "operations", "owner", "unique",
              "unique_where", "once", "expiry", "fields"}, "schema");

  Schema schema;
  schema.collection = text(required(root, "collection", "schema"), "collection");
  check_name(schema.collection);
  schema.ns = text(required(root, "namespace", "schema"), "namespace");
  if (schema.ns != "xpmile" && schema.ns != "idp")
    throw Problem("namespace must be \"xpmile\" or \"idp\"");
  schema.version = as<std::int64_t>(required(root, "version", "schema"), "version", "a whole number");
  if (schema.version < 1)
    throw Problem("version starts at 1");
  schema.fields = read_fields(required(root, "fields", "schema"), "");

  if (const auto it = root.find("access"); it != root.end())
    schema.access = read_access(it->second, "schema");

  if (const auto it = root.find("owner"); it != root.end()) {
    const Document &owner = table(it->second, "owner");
    only(owner, {"field", "equals"}, "owner");
    Owner out{text(required(owner, "field", "owner"), "owner field"),
              text(required(owner, "equals", "owner"), "owner equals")};
    field_at(schema.fields, out.field);
    if (out.equals != "principal.account_code")
      throw Problem("owner can only equal \"principal.account_code\"");
    schema.owner = std::move(out);
  }

  if (const auto it = root.find("operations"); it != root.end()) {
    const Document &operations = table(it->second, "operations");
    only(operations, {"read", "insert", "update", "delete"}, "operations");
    for (const auto &operation : operations)
      for (const auto &entry : table(operation.second, operation.first)) {
        check_role(entry.first);
        const std::string &scope = text(entry.second, operation.first);
        if (scope != "any" && scope != "own")
          throw Problem(operation.first + ": \"" + scope + "\" is not \"any\" or \"own\"");
        if (scope == "own" && !schema.owner)
          throw Problem("\"own\" needs an 'owner'");
        schema.operations[operation.first][entry.first] =
            scope == "own" ? Scope::Own : Scope::Any;
      }
  }

  if (const auto it = root.find("unique"); it != root.end())
    schema.unique = read_unique(it->second, schema.fields, "schema");

  if (const auto it = root.find("unique_where"); it != root.end())
    for (const auto &item : list(it->second, "unique_where")) {
      const Document &spec = table(item, "unique_where");
      only(spec, {"fields", "where"}, "unique_where");
      UniqueWhere out;
      out.fields = field_names(required(spec, "fields", "unique_where"), schema.fields,
                               "unique_where");
      out.where  = table(required(spec, "where", "unique_where"), "unique_where where");
      for (const auto &condition : out.where)
        if (!fits(field_at(schema.fields, condition.first).type, condition.second))
          throw Problem("unique_where: wrong type for '" + condition.first + "'");
      schema.unique_where.push_back(std::move(out));
    }

  if (const auto it = root.find("once"); it != root.end()) {
    schema.once = text(it->second, "once");
    field_at(schema.fields, schema.once);
  }

  if (const auto it = root.find("expiry"); it != root.end()) {
    const Document &expiry = table(it->second, "expiry");
    only(expiry, {"field", "after"}, "expiry");
    Expiry out;
    out.field = text(required(expiry, "field", "expiry"), "expiry field");
    const Type type = field_at(schema.fields, out.field).type;
    if (type != Type::Int && type != Type::Timestamp)
      throw Problem("expiry needs an int or timestamp field");
    if (const auto after = expiry.find("after"); after != expiry.end())
      out.after = as<std::int64_t>(after->second, "expiry after", "a whole number");
    schema.expiry = std::move(out);
  }
  return schema;
}

} // namespace

Result<Schema> load_schema(const std::string &source, const std::string &name) {
  try {
    return {Status::Ok, read_schema(evaluate(source, name)), {}};
  } catch (const std::exception &e) {
    return {Status::Invalid, {}, name + ": " + e.what()};
  }
}

} // namespace ds
