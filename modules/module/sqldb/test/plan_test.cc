#include "ddl.hpp"

#include <gtest/gtest.h>

namespace {

using ds::Type;
using sqldb::ExistingTable;
using sqldb::Table;

const sqldb::PostgresDialect kDialect;

/// One table "xpmile.t" with "_id", "a" and an index on "a".
Table table() {
  Table t;
  t.ns = "xpmile";
  t.name = "t";
  t.columns = {{"_id", Type::String, true, {}}, {"a", Type::Int, false, {}}};
  t.primary_key = {"_id"};
  t.indexes = {{"t_a_idx", {"a"}, false, {}}};
  return t;
}

/// The database holding exactly table().
ExistingTable existing() {
  return {"xpmile", "t", {{"_id", "text C", true}, {"a", "int8", false}}, {{"t_a_idx", false}}};
}

sqldb::Plan plan(const Table &wanted, const std::vector<ExistingTable> &actual) {
  return sqldb::plan_changes({wanted}, actual, kDialect);
}

bool mentions(const std::vector<std::string> &lines, const std::string &part) {
  for (const auto &line : lines)
    if (line.find(part) != std::string::npos)
      return true;
  return false;
}

void expect_refused(const sqldb::Plan &p, const std::string &part) {
  EXPECT_TRUE(mentions(p.refused, part)) << part;
}

TEST(SqlPlan, EmptyDatabaseGetsEverything) {
  const auto p = plan(table(), {});
  ASSERT_EQ(p.statements.size(), 3u);
  EXPECT_EQ(p.statements[0], "CREATE SCHEMA IF NOT EXISTS \"xpmile\";\n");
  EXPECT_TRUE(mentions({p.statements[1]}, "CREATE TABLE \"xpmile\".\"t\""));
  EXPECT_TRUE(mentions({p.statements[2]}, "CREATE INDEX \"t_a_idx\""));
  EXPECT_TRUE(p.refused.empty());
}

TEST(SqlPlan, NothingToDoWhenTheyMatch) {
  const auto p = plan(table(), {existing()});
  EXPECT_TRUE(p.statements.empty());
  EXPECT_TRUE(p.refused.empty());
}

TEST(SqlPlan, NewOptionalColumnAndIndexesAreAdded) {
  auto wanted = table();
  wanted.columns.push_back({"b", Type::String, false, {}});
  wanted.indexes.push_back({"t_b_uidx", {"b"}, true, {}});
  const auto p = plan(wanted, {existing()});
  EXPECT_TRUE(p.refused.empty());
  ASSERT_EQ(p.statements.size(), 2u);
  EXPECT_EQ(p.statements[0], "ALTER TABLE \"xpmile\".\"t\" ADD COLUMN \"b\" text COLLATE \"C\";\n");
  EXPECT_TRUE(mentions({p.statements[1]}, "CREATE UNIQUE INDEX \"t_b_uidx\""));

  auto old = existing();
  old.indexes.clear();
  EXPECT_TRUE(mentions(plan(table(), {old}).statements, "t_a_idx"));
}

TEST(SqlPlan, RefusesNewRequiredColumn) {
  auto wanted = table();
  wanted.columns.push_back({"b", Type::Int, true, {}});
  const auto p = plan(wanted, {existing()});
  EXPECT_TRUE(p.statements.empty());
  expect_refused(p, "t.b is new and required");
}

TEST(SqlPlan, RefusesDropTypeChangeAndRequiredChange) {
  auto old = existing();
  old.columns.push_back({"gone", "int8", false});
  expect_refused(plan(table(), {old}), "t.gone is in no schema");

  old = existing();
  old.columns[1].type = "numeric";
  expect_refused(plan(table(), {old}), "t.a is numeric, not int8");

  auto wanted = table();
  wanted.columns[1].not_null = true;
  expect_refused(plan(wanted, {existing()}), "t.a became required");

  old = existing();
  old.columns[1].not_null = true;
  expect_refused(plan(table(), {old}), "t.a is no longer required");
}

TEST(SqlPlan, RefusesUniquenessOnExistingData) {
  auto wanted = table();
  wanted.indexes.push_back({"t_a_uidx", {"a"}, true, {}});
  const auto p = plan(wanted, {existing()});
  EXPECT_TRUE(p.statements.empty());
  // the SQL to run by hand is in the message
  expect_refused(p, "CREATE UNIQUE INDEX \"t_a_uidx\"");
}

TEST(SqlPlan, RefusesAUniqueRuleNoSchemaAsksFor) {
  auto old = existing();
  old.indexes.push_back({"by_hand", true});
  expect_refused(plan(table(), {old}), "by_hand");
}

TEST(SqlPlan, LeavesOtherIndexesAlone) {
  auto old = existing();
  old.indexes.push_back({"by_hand", false});
  EXPECT_TRUE(plan(table(), {old}).refused.empty());
}

TEST(SqlPlan, RefusesATableInNoSchema) {
  auto old = existing();
  old.name = "renamed_from";
  const auto p = plan(table(), {old});
  expect_refused(p, "renamed_from is in no schema");
}

} // namespace
