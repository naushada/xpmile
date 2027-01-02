#include "ddl.hpp"
#include "schema_dir.hpp"

#include <gtest/gtest.h>


namespace {

using ds::load_schema;
using ds::Schemas;

/// The schema of collection "t" with these fields and other entries.
Schemas one(const std::string &fields, const std::string &extra = "") {
  const auto loaded = load_schema("return { collection = 't', namespace = 'xpmile', version = 1, " +
                                      extra + " fields = { " + fields + " } }",
                                  "t.lua");
  EXPECT_TRUE(loaded.ok()) << loaded.error;
  return {{"xpmile.t", loaded.value}};
}

std::string sql(const Schemas &schemas) {
  const auto tables = sqldb::tables_of(schemas);
  EXPECT_TRUE(tables.ok()) << tables.error;
  return sqldb::create_sql(tables.value, sqldb::PostgresDialect{});
}

bool has(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

Schemas shipped() {
  const auto loaded = ds::load_schema_dir(XPMILE_SCHEMA_DIR);
  EXPECT_TRUE(loaded.ok()) << loaded.error;
  return loaded.value;
}

TEST(SqlDdl, TableWithEveryPlainType) {
  EXPECT_EQ(sql(one("a = { type = 'string' }, b = { type = 'int' }, c = { type = 'decimal' },"
                    "d = { type = 'bool' }, e = { type = 'timestamp' }, f = { type = 'bytes' },"
                    "g = { type = 'json' }")),
            "CREATE SCHEMA IF NOT EXISTS \"xpmile\";\n"
            "\n"
            "CREATE TABLE \"xpmile\".\"t\" (\n"
            "  \"_id\" text COLLATE \"C\" NOT NULL,\n"
            "  \"a\" text COLLATE \"C\",\n"
            "  \"b\" bigint,\n"
            "  \"c\" numeric,\n"
            "  \"d\" boolean,\n"
            "  \"e\" timestamptz,\n"
            "  \"f\" bytea,\n"
            "  \"g\" jsonb,\n"
            "  PRIMARY KEY (\"_id\")\n"
            ");\n");
}

TEST(SqlDdl, ObjectsBecomePrefixedColumns) {
  const auto out = sql(one("a = { type = 'object', fields = {"
                           "  b = { type = 'object', fields = { c = { type = 'int' } } } } }"));
  EXPECT_TRUE(has(out, "\"a__b__c\" bigint")) << out;
}

TEST(SqlDdl, RequiredDefaultAndUnique) {
  const auto out = sql(one("a = { type = 'object', fields = {"
                           "  code = { type = 'string', required = true, unique = true } } },"
                           "n = { type = 'int', default = 7 },"
                           "s = { type = 'string', default = \"it's\" }"));
  EXPECT_TRUE(has(out, "\"a__code\" text COLLATE \"C\" NOT NULL")) << out;
  EXPECT_TRUE(has(out, "\"n\" bigint DEFAULT 7")) << out;
  EXPECT_TRUE(has(out, "DEFAULT 'it''s'")) << out;
  EXPECT_TRUE(has(out, "CREATE UNIQUE INDEX \"t_a__code_uidx\"")) << out;
}

TEST(SqlDdl, IndexAndCombinedUnique) {
  const auto out = sql(one("a = { type = 'string', index = true },"
                           "b = { type = 'object', fields = { c = { type = 'string' } } }",
                           "unique = { { 'a', 'b.c' } },"));
  EXPECT_TRUE(has(out, "CREATE UNIQUE INDEX \"t_a_b__c_uidx\" ON \"xpmile\".\"t\" (\"a\", \"b__c\")")) << out;
  EXPECT_TRUE(has(out, "CREATE INDEX \"t_a_idx\" ON \"xpmile\".\"t\" (\"a\");\n")) << out;
}

TEST(SqlDdl, UniqueAmongMatchingRecords) {
  const auto out = sql(one("on_ = { type = 'bool' }",
                           "unique_where = { { fields = { 'on_' }, where = { on_ = true } } },"));
  EXPECT_TRUE(has(out, "CREATE UNIQUE INDEX \"t_on__wuidx\" ON \"xpmile\".\"t\" (\"on_\")"
                       " WHERE \"on_\" = TRUE;\n"))
      << out;
}

TEST(SqlDdl, ArraysBecomeChildTables) {
  const auto out = sql(one(
      "a = { type = 'object', fields = { list = { type = 'array', table = 't_item',"
      "  unique = { { 'k', 'v' } }, fields = {"
      "  k = { type = 'string', required = true }, v = { type = 'int', index = true } } } } },"
      "tags = { type = 'array', of = 'string', table = 't_tag' }"));
  EXPECT_TRUE(has(out, "CREATE TABLE \"xpmile\".\"t_item\" (\n"
                       "  \"parent_id\" text COLLATE \"C\" NOT NULL,\n"
                       "  \"position\" bigint NOT NULL,\n"
                       "  \"k\" text COLLATE \"C\" NOT NULL,\n"
                       "  \"v\" bigint,\n"
                       "  PRIMARY KEY (\"parent_id\", \"position\"),\n"
                       "  FOREIGN KEY (\"parent_id\") REFERENCES \"xpmile\".\"t\" (\"_id\")"
                       " ON DELETE CASCADE\n"
                       ");\n"))
      << out;
  EXPECT_TRUE(has(out, "\"value\" text COLLATE \"C\" NOT NULL")) << out;
  EXPECT_TRUE(has(out, "CREATE INDEX \"t_item_v_idx\"")) << out;
  EXPECT_LT(out.find("TABLE \"xpmile\".\"t\" ("), out.find("TABLE \"xpmile\".\"t_item\""));
}

TEST(SqlDdl, LongIndexNamesFitAndStayDistinct) {
  const std::string stem(60, 'x');
  const auto tables = sqldb::tables_of(one(stem + "a = { type = 'int', index = true }," + stem +
                                           "b = { type = 'int', index = true }"));
  ASSERT_TRUE(tables.ok()) << tables.error;
  const auto &indexes = tables.value.at(0).indexes;
  ASSERT_EQ(indexes.size(), 2u);
  EXPECT_LE(indexes[0].name.size(), 63u);
  EXPECT_NE(indexes[0].name, indexes[1].name);
}

TEST(SqlDdl, RefusesWhatItCannotExpress) {
  const auto refused = [](const Schemas &schemas) {
    const auto tables = sqldb::tables_of(schemas);
    EXPECT_EQ(tables.status, ds::Status::Invalid);
    return tables.error;
  };
  EXPECT_TRUE(has(refused(one("l = { type = 'array', table = 'c', fields = {"
                              " position = { type = 'int' } } }")),
                  "position"));
  EXPECT_TRUE(has(refused(one("l = { type = 'array', table = 't', of = 'int' }")), "two tables"));
  EXPECT_TRUE(has(refused(one("l = { type = 'array', table = 'c', fields = {"
                              " m = { type = 'array', table = 'd', of = 'int' } } }")),
                  "inside an array"));
  EXPECT_TRUE(has(refused(one("o = { type = 'object', fields = { a = { type = 'int' } } }",
                              "unique = { { 'o' } },")),
                  "not a column"));
  EXPECT_TRUE(has(refused(one("_id = { type = 'int' }")), "_id"));
}

TEST(SqlDdl, ShippedSchemasGiveTheSameSqlEveryTime) {
  const auto out = sql(shipped());
  EXPECT_EQ(out, sql(shipped()));
  EXPECT_TRUE(has(out, "CREATE TABLE \"xpmile\".\"shipping_activity\""));
  EXPECT_TRUE(has(out, "CREATE TABLE \"idp\".\"sessions\""));
  EXPECT_TRUE(has(out, "CREATE TABLE \"xpmile\".\"sessions\""));
}

} // namespace
