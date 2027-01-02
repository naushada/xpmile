// Needs a throwaway PostgreSQL in XPMILE_TEST_SQL_URI: its idp and xpmile
// schemas are dropped.
#include "postgres.hpp"
#include "schema_dir.hpp"

#include <gtest/gtest.h>
#include <libpq-fe.h>

#include <cstdlib>

namespace {

class SqlApply : public ::testing::Test {
protected:
  void SetUp() override {
    const char *env = std::getenv("XPMILE_TEST_SQL_URI");
    if (!env)
      GTEST_SKIP() << "XPMILE_TEST_SQL_URI is not set";
    uri = env;
    run("DROP SCHEMA IF EXISTS idp CASCADE; DROP SCHEMA IF EXISTS xpmile CASCADE");
    const auto schemas = ds::load_schema_dir(XPMILE_SCHEMA_DIR);
    ASSERT_TRUE(schemas.ok()) << schemas.error;
    const auto built = sqldb::tables_of(schemas.value);
    ASSERT_TRUE(built.ok()) << built.error;
    tables = built.value;
  }

  void run(const std::string &sql) {
    PGconn *db = PQconnectdb(uri.c_str());
    PGresult *result = PQexec(db, sql.c_str());
    EXPECT_EQ(PQresultStatus(result), PGRES_COMMAND_OK) << PQerrorMessage(db);
    PQclear(result);
    PQfinish(db);
  }

  sqldb::Plan planned() {
    const auto r = sqldb::plan_database(uri, tables, dialect);
    EXPECT_TRUE(r.ok()) << r.error;
    return r.value;
  }

  sqldb::Plan applied() {
    const auto r = sqldb::apply_database(uri, tables, dialect);
    EXPECT_TRUE(r.ok()) << r.error;
    return r.value;
  }

  sqldb::Table &named(const std::string &name) {
    for (auto &table : tables)
      if (table.ns == "xpmile" && table.name == name)
        return table;
    throw std::runtime_error("no table " + name);
  }

  sqldb::PostgresDialect    dialect;
  std::string               uri;
  std::vector<sqldb::Table> tables;
};

TEST_F(SqlApply, PlanChangesNothing) {
  const auto first = planned();
  EXPECT_FALSE(first.statements.empty());
  EXPECT_EQ(planned().statements, first.statements);
}

TEST_F(SqlApply, AppliedSchemasMatchTheDatabase) {
  EXPECT_TRUE(applied().refused.empty());
  const auto again = planned();
  EXPECT_TRUE(again.statements.empty());
  EXPECT_TRUE(again.refused.empty());
}

TEST_F(SqlApply, AddsAColumn) {
  applied();
  named("shipping").columns.push_back({"extra", ds::Type::Timestamp, false, {}});
  EXPECT_EQ(applied().statements.size(), 1u);
  EXPECT_TRUE(planned().statements.empty());
}

TEST_F(SqlApply, ARefusedChangeStopsAllOfThemUntilMadeByHand) {
  applied();
  auto &shipping = named("shipping");
  shipping.columns.push_back({"extra", ds::Type::Int, false, {}});
  shipping.columns.push_back({"must", ds::Type::Int, true, {}});
  EXPECT_FALSE(applied().refused.empty());
  EXPECT_EQ(planned().statements.size(), 1u); // "extra" was not added either

  run("ALTER TABLE xpmile.shipping ADD COLUMN must bigint NOT NULL");
  EXPECT_TRUE(planned().refused.empty());
}

TEST_F(SqlApply, AFailingStatementLeavesNothingBehind) {
  const auto before = planned().statements;
  tables.back().indexes.push_back({"broken_idx", {"no_such_column"}, false, {}});
  const auto r = sqldb::apply_database(uri, tables, dialect);
  EXPECT_FALSE(r.ok());
  tables.back().indexes.pop_back();
  EXPECT_EQ(planned().statements, before);
}

TEST(SqlConnect, ABadAddressDoesNotEchoThePassword) {
  const auto r = sqldb::plan_database("postgresql://u:s3cret@[bad", {}, sqldb::PostgresDialect{});
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(std::string::npos, r.error.find("s3cret"));
}

} // namespace
