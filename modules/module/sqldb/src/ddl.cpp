#include "ddl.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <set>
#include <stdexcept>

namespace sqldb {
namespace {

constexpr std::size_t kMaxName = 63; // PostgreSQL's identifier limit

struct Problem : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using Fields = std::map<std::string, ds::Field>;

/// "a.b" is the column "a__b".
std::string column_of(const std::string &path) {
  std::string out;
  for (const char c : path)
    out += c == '.' ? std::string("__") : std::string(1, c);
  return out;
}

/// An index name within the limit; a long one keeps a hash of all of it.
std::string index_name(const std::string &table, const std::vector<std::string> &columns,
                       const char *suffix) {
  std::string name = table;
  for (const auto &column : columns)
    name += "_" + column;
  name += suffix;
  if (name.size() <= kMaxName)
    return name;
  std::uint32_t hash = 2166136261u; // FNV-1a: the same on every build
  for (const unsigned char c : name)
    hash = (hash ^ c) * 16777619u;
  char tail[10];
  std::snprintf(tail, sizeof tail, "_%08x", static_cast<unsigned>(hash));
  return name.substr(0, kMaxName - 9) + tail;
}

bool has_column(const Table &table, const std::string &name) {
  for (const auto &column : table.columns)
    if (column.name == name)
      return true;
  return false;
}

std::vector<std::string> columns_of(const Table &table, const std::vector<std::string> &paths) {
  std::vector<std::string> out;
  for (const auto &path : paths) {
    out.push_back(column_of(path));
    if (!has_column(table, out.back()))
      throw Problem(table.name + ": '" + path + "' is not a column, so it cannot be unique");
  }
  return out;
}

void add_unique(Table &table, const std::vector<std::string> &columns) {
  table.indexes.push_back({index_name(table.name, columns, "_uidx"), columns, true, {}});
}

/// Adds the columns of @p fields to @p table; their arrays go to @p children.
void add_fields(const Fields &fields, const std::string &prefix, Table &table,
                std::vector<Table> &children) {
  for (const auto &[name, field] : fields) {
    const std::string column = prefix + name;
    if (field.type == ds::Type::Object) {
      add_fields(field.fields, column + "__", table, children);
      continue;
    }
    if (field.type != ds::Type::Array) {
      if (has_column(table, column))
        throw Problem(table.name + ": the name '" + column + "' is taken");
      table.columns.push_back({column, field.type, field.required, field.default_value});
      if (field.unique)
        table.indexes.push_back({index_name(table.name, {column}, "_uidx"), {column}, true, {}});
      else if (field.index)
        table.indexes.push_back({index_name(table.name, {column}, "_idx"), {column}, false, {}});
      continue;
    }
    if (!table.parent.empty())
      throw Problem(table.name + ": an array inside an array is not supported");

    Table child;
    child.ns          = table.ns;
    child.name        = field.table;
    child.parent      = table.name;
    child.columns     = {{"parent_id", ds::Type::String, true, {}},
                         {"position", ds::Type::Int, true, {}}};
    child.primary_key = {"parent_id", "position"};
    if (field.of)
      child.columns.push_back({"value", *field.of, true, {}});
    std::vector<Table> none;
    add_fields(field.fields, "", child, none);
    for (const auto &combination : field.unique_together)
      add_unique(child, columns_of(child, combination));
    children.push_back(std::move(child));
  }
}

void add_schema(const ds::Schema &schema, std::vector<Table> &tables) {
  Table table;
  table.ns          = schema.ns;
  table.name        = schema.collection;
  table.columns     = {{"_id", ds::Type::String, true, {}}};
  table.primary_key = {"_id"};

  Fields fields = schema.fields;
  if (const auto id = fields.find("_id"); id != fields.end()) {
    if (id->second.type != ds::Type::String)
      throw Problem(table.name + ": _id must be a string");
    fields.erase(id);
  }
  std::vector<Table> children;
  add_fields(fields, "", table, children);

  for (const auto &combination : schema.unique)
    add_unique(table, columns_of(table, combination));
  for (const auto &rule : schema.unique_where) {
    const auto columns = columns_of(table, rule.fields);
    ds::Document where;
    for (const auto &[path, value] : rule.where) {
      columns_of(table, {path});
      where.emplace(column_of(path), value);
    }
    table.indexes.push_back({index_name(table.name, columns, "_wuidx"), columns, true, where});
  }

  tables.push_back(std::move(table));
  for (auto &child : children)
    tables.push_back(std::move(child));
}

std::string listed(const std::vector<std::string> &names, const ISqlDialect &dialect) {
  std::string out;
  for (const auto &name : names)
    out += (out.empty() ? "" : ", ") + dialect.quote(name);
  return "(" + out + ")";
}

std::string qualified(const std::string &ns, const std::string &name, const ISqlDialect &dialect) {
  return dialect.quote(ns) + "." + dialect.quote(name);
}

std::string definition(const Column &column, const ISqlDialect &dialect) {
  std::string out = dialect.quote(column.name) + " " + dialect.column_type(column.type);
  if (column.default_value)
    out += " DEFAULT " + dialect.literal(*column.default_value);
  if (column.not_null)
    out += " NOT NULL";
  return out;
}

std::string create_schema(const std::string &ns, const ISqlDialect &dialect) {
  return "CREATE SCHEMA IF NOT EXISTS " + dialect.quote(ns) + ";\n";
}

std::string create_table(const Table &table, const ISqlDialect &dialect) {
  std::vector<std::string> lines;
  for (const auto &column : table.columns)
    lines.push_back(definition(column, dialect));
  lines.push_back("PRIMARY KEY " + listed(table.primary_key, dialect));
  if (!table.parent.empty())
    lines.push_back("FOREIGN KEY " + listed({"parent_id"}, dialect) + " REFERENCES " +
                    qualified(table.ns, table.parent, dialect) + " " + listed({"_id"}, dialect) +
                    " ON DELETE CASCADE");

  std::string out = "CREATE TABLE " + qualified(table.ns, table.name, dialect) + " (\n";
  for (std::size_t i = 0; i < lines.size(); ++i)
    out += "  " + lines[i] + (i + 1 < lines.size() ? ",\n" : "\n");
  return out + ");\n";
}

std::string create_index(const Table &table, const Index &index, const ISqlDialect &dialect) {
  std::string out = std::string("CREATE ") + (index.unique ? "UNIQUE " : "") + "INDEX " +
                    dialect.quote(index.name) + " ON " + qualified(table.ns, table.name, dialect) +
                    " " + listed(index.columns, dialect);
  std::string where;
  for (const auto &[column, value] : index.where)
    where += (where.empty() ? " WHERE " : " AND ") + dialect.quote(column) + " = " +
             dialect.literal(value);
  return out + where + ";\n";
}

template <typename T>
const T *find_named(const std::vector<T> &items, const std::string &name) {
  for (const auto &item : items)
    if (item.name == name)
      return &item;
  return nullptr;
}

/// Adds to @p plan what the existing table @p old needs to become @p table.
void change_table(const Table &table, const ExistingTable &old, const ISqlDialect &dialect,
                  Plan &plan) {
  const std::string here  = table.ns + "." + table.name;
  const std::string alter = "ALTER TABLE " + qualified(table.ns, table.name, dialect) + " ";
  std::set<std::string> added;

  for (const auto &column : table.columns) {
    const std::string what = here + "." + column.name;
    const auto *had = find_named(old.columns, column.name);
    const std::string add = alter + "ADD COLUMN " + definition(column, dialect) + ";\n";
    if (!had) {
      if (column.not_null)
        plan.refused.push_back(what + " is new and required: " + add);
      else {
        plan.statements.push_back(add);
        added.insert(column.name);
      }
      continue;
    }
    const std::string type = dialect.catalog_type(column.type);
    if (had->type != type)
      plan.refused.push_back(what + " is " + had->type + ", not " + type + "\n");
    if (column.not_null != had->not_null)
      plan.refused.push_back(what + (column.not_null ? " became required: " : " is no longer required: ") +
                             alter + "ALTER COLUMN " + dialect.quote(column.name) +
                             (column.not_null ? " SET" : " DROP") + " NOT NULL;\n");
  }
  for (const auto &had : old.columns)
    if (!find_named(table.columns, had.name))
      plan.refused.push_back(here + "." + had.name + " is in no schema (dropped or renamed)\n");

  for (const auto &index : table.indexes) {
    if (find_named(old.indexes, index.name))
      continue;
    // Uniqueness over columns that already hold data may not be true of it.
    const bool all_new = std::all_of(index.columns.begin(), index.columns.end(),
                                     [&](const auto &c) { return added.count(c) != 0; });
    if (index.unique && !all_new)
      plan.refused.push_back(here + " got a unique rule: " + create_index(table, index, dialect));
    else
      plan.statements.push_back(create_index(table, index, dialect));
  }
  for (const auto &had : old.indexes)
    if (had.unique && !find_named(table.indexes, had.name))
      plan.refused.push_back(here + " has a unique rule no schema asks for: " + had.name + "\n");
}

} // namespace

Plan plan_changes(const std::vector<Table> &wanted, const std::vector<ExistingTable> &actual,
                  const ISqlDialect &dialect) {
  Plan plan;
  std::set<std::string> namespaces;
  for (const auto &old : actual)
    namespaces.insert(old.ns);
  for (const auto &table : wanted)
    if (namespaces.insert(table.ns).second)
      plan.statements.push_back(create_schema(table.ns, dialect));

  std::set<std::string> known;
  for (const auto &table : wanted) {
    known.insert(table.ns + "." + table.name);
    const ExistingTable *old = nullptr;
    for (const auto &candidate : actual)
      if (candidate.ns == table.ns && candidate.name == table.name)
        old = &candidate;
    if (old) {
      change_table(table, *old, dialect, plan);
      continue;
    }
    plan.statements.push_back(create_table(table, dialect));
    for (const auto &index : table.indexes)
      plan.statements.push_back(create_index(table, index, dialect));
  }
  for (const auto &old : actual)
    if (!known.count(old.ns + "." + old.name))
      plan.refused.push_back(old.ns + "." + old.name + " is in no schema (dropped or renamed)\n");
  return plan;
}

ds::Result<std::vector<Table>> tables_of(const ds::Schemas &schemas) {
  try {
    std::vector<Table> tables;
    for (const auto &entry : schemas)
      add_schema(entry.second, tables);

    // Tables and indexes share one set of names in each namespace.
    std::set<std::string> taken;
    const auto claim = [&taken](const std::string &ns, const std::string &name) {
      if (!taken.insert(ns + "." + name).second)
        throw Problem("two tables or indexes are called " + ns + "." + name);
    };
    for (const auto &table : tables) {
      claim(table.ns, table.name);
      for (const auto &index : table.indexes)
        claim(table.ns, index.name);
    }
    return {ds::Status::Ok, std::move(tables), {}};
  } catch (const Problem &e) {
    return {ds::Status::Invalid, {}, e.what()};
  }
}

ds::Result<std::vector<Table>> store_tables(const ds::Schemas &schemas) {
  auto out = tables_of(schemas);
  if (!out.ok())
    return out;
  for (const auto &table : out.value)
    if (table.ns == "xpmile" && table.name == "files")
      return {ds::Status::Invalid, {}, "the table name xpmile.files is taken by stored files"};
  Table files;
  files.ns          = "xpmile";
  files.name        = "files";
  files.columns     = {{"_id", ds::Type::String, true, {}},
                       {"name", ds::Type::String, true, {}},
                       {"content_type", ds::Type::String, false, {}},
                       {"data", ds::Type::Bytes, true, {}},
                       {"uploaded", ds::Type::Timestamp, true, {}}};
  files.primary_key = {"_id"};
  files.indexes     = {{"files_name_idx", {"name"}, false, {}}};
  out.value.push_back(std::move(files));
  return out;
}

std::string create_sql(const std::vector<Table> &tables, const ISqlDialect &dialect) {
  std::set<std::string> namespaces;
  for (const auto &table : tables)
    namespaces.insert(table.ns);

  std::string out;
  for (const auto &ns : namespaces)
    out += create_schema(ns, dialect);
  for (const auto &table : tables) {
    out += "\n" + create_table(table, dialect);
    for (const auto &index : table.indexes)
      out += create_index(table, index, dialect);
  }
  return out;
}

} // namespace sqldb
