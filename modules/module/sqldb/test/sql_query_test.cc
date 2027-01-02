#include "sql_query.hpp"

#include <gtest/gtest.h>

namespace {

using ds::Filter;

const sqldb::PostgresDialect kDialect;

ds::Schema schema() {
  const auto loaded = ds::load_schema(
      "return { collection = 's', namespace = 'xpmile', version = 1, fields = {"
      "  shipment = { type = 'object', fields = {"
      "    awbno = { type = 'string' },"
      "    activity = { type = 'array', table = 's_activity', fields = {"
      "      event = { type = 'string' }, by = { type = 'string' } } } } },"
      "  mail = { type = 'string', case = 'lower' },"
      "  n = { type = 'int' }, at = { type = 'timestamp' },"
      "  tags = { type = 'array', of = 'string', table = 's_tag' } } }",
      "s.lua");
  EXPECT_TRUE(loaded.ok()) << loaded.error;
  return loaded.value;
}

std::pair<std::string, sqldb::Params> where(const Filter &f) {
  sqldb::Params params;
  const auto    text = sqldb::where_clause(schema(), f, params, kDialect);
  return {text, params};
}

const std::string kActivity =
    "EXISTS (SELECT 1 FROM \"xpmile\".\"s_activity\" a WHERE a.\"parent_id\" = t.\"_id\"";

TEST(SqlQuery, ColumnsAndParameters) {
  const auto [text, params] =
      where(Filter{}.equals("shipment.awbno", "x' OR 1=1 --").one_of("n", {1, 2}));
  EXPECT_EQ(text, "t.\"shipment__awbno\" = $1 AND t.\"n\" IN ($2, $3)");
  ASSERT_EQ(params.size(), 3u);
  EXPECT_EQ(*params[0], "x' OR 1=1 --"); // a value is never part of the text
}

TEST(SqlQuery, RangesNotEqualAbsentAndNothing) {
  EXPECT_EQ(where(Filter{}.at_least("n", 1).at_most("n", 2)).first,
            "t.\"n\" >= $1 AND t.\"n\" <= $2");
  EXPECT_EQ(where(Filter{}.not_equal("n", 1)).first, "t.\"n\" IS DISTINCT FROM $1");
  EXPECT_EQ(where(Filter{}.absent("n")).first, "t.\"n\" IS NULL");
  EXPECT_EQ(where(Filter{}.one_of("n", {})).first, "FALSE");
  EXPECT_EQ(where(Filter::all()).first, "TRUE");
}

TEST(SqlQuery, InsideArrays) {
  EXPECT_EQ(where(Filter{}.equals("shipment.activity.event", "e")).first,
            kActivity + " AND a.\"event\" = $1)");
  EXPECT_EQ(where(Filter{}.not_equal("shipment.activity.event", "e")).first,
            "NOT " + kActivity + " AND a.\"event\" = $1)");
  EXPECT_EQ(where(Filter{}.element("shipment.activity",
                                   Filter{}.equals("event", "e").equals("by", "me")))
                .first,
            kActivity + " AND a.\"event\" = $1 AND a.\"by\" = $2)");
  EXPECT_NE(where(Filter{}.equals("tags", "x")).first.find("a.\"value\" = $1"), std::string::npos);
}

TEST(SqlQuery, LowerCaseFieldsAndTimestamps) {
  EXPECT_EQ(*where(Filter{}.equals("mail", "A@X.Test")).second[0], "a@x.test");
  const auto [text, params] = where(Filter{}.equals("at", ds::Timestamp{1500}));
  EXPECT_NE(text.find("$1::bigint * interval '1 millisecond'"), std::string::npos) << text;
  EXPECT_EQ(*params[0], "1500");
}

TEST(SqlQuery, RefusesUnknownFieldsAndWrongTypes) {
  for (const auto &bad : {Filter{}.equals("nope", 1), Filter{}.equals("n", "1"),
                          Filter{}.equals("shipment", 1), Filter{}.equals("n.x", 1),
                          Filter{}.equals("shipment.activity", 1),
                          Filter{}.element("tags", Filter{}.equals("x", 1))})
    EXPECT_THROW(where(bad), sqldb::BadQuery);
}

} // namespace
