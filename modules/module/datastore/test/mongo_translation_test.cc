// Neutral filters and changes must become exactly the MongoDB of spec 7.1/7.3.
#include "mongo_store.hpp"

#include <bsoncxx/json.hpp>
#include <gtest/gtest.h>

#include "json.hpp"

namespace {

using nlohmann::json;
using ds::Change;
using ds::Filter;

json filter_of(const Filter &f) {
  const auto doc = ds::mongo_filter(f);
  return doc ? json::parse(bsoncxx::to_json(doc->view(),
                             bsoncxx::ExtendedJsonMode::k_relaxed))
             : json("invalid");
}
json update_of(const Change &c) {
  const auto doc = ds::mongo_update(c);
  return doc ? json::parse(bsoncxx::to_json(doc->view(),
                             bsoncxx::ExtendedJsonMode::k_relaxed))
             : json("invalid");
}
json J(const char *text) { return json::parse(text); }

TEST(MongoFilter, Empty) { EXPECT_EQ(J("{}"), filter_of(Filter{})); }

TEST(MongoFilter, EveryCondition) {
  const auto f = Filter{}
                     .equals("a", "x")
                     .one_of("b", {1, 2})
                     .at_least("c", 3)
                     .at_most("c", 9)
                     .not_equal("d.e", "y")
                     .absent("g");
  EXPECT_EQ(J(R"({"$and":[{"a":{"$eq":"x"}},{"b":{"$in":[1,2]}},
      {"c":{"$gte":3}},{"c":{"$lte":9}},{"d.e":{"$ne":"y"}},
      {"g":{"$exists":false}}]})"), filter_of(f));
}

TEST(MongoFilter, OneElementMatchingAll) {
  const auto f = Filter{}.element(
      "ids", Filter{}.equals("provider", "p").equals("subject", "s"));
  EXPECT_EQ(J(R"({"$and":[{"ids":{"$elemMatch":{"$and":[
      {"provider":{"$eq":"p"}},{"subject":{"$eq":"s"}}]}}}]})"), filter_of(f));
}

// A value that looks like an operator is compared, never executed.
TEST(MongoFilter, ValuesAreNeverOperators) {
  const auto f = Filter{}.equals("password", ds::Document{{"$ne", ""}});
  EXPECT_EQ(J(R"({"$and":[{"password":{"$eq":{"$ne":""}}}]})"), filter_of(f));
}

TEST(MongoFilter, BadFieldNamesAreInvalid) {
  for (const char *name : {"", "$where", "a.$b", "a..b", ".a", "a."}) {
    EXPECT_FALSE(ds::mongo_filter(Filter{}.equals(name, 1))) << name;
  }
}

// Records written before this layer have ObjectId ids.
TEST(MongoFilter, HexIdMatchesTextOrObjectId) {
  const char *hex = "0123456789abcdef01234567";
  EXPECT_EQ(J(R"({"$and":[{"_id":{"$in":["0123456789abcdef01234567",
      {"$oid":"0123456789abcdef01234567"}]}}]})"),
            filter_of(Filter{}.equals("_id", hex)));
  EXPECT_EQ(J(R"({"$and":[{"_id":{"$eq":"abc"}}]})"),
            filter_of(Filter{}.equals("_id", "abc")));
}

TEST(MongoUpdate, EveryStep) {
  const auto c = Change{}
                     .set("a.b", "x")
                     .set("c", 1)
                     .increment("n", -2)
                     .append("log", ds::Document{{"e", "v"}});
  EXPECT_EQ(J(R"({"$set":{"a.b":"x","c":1},"$inc":{"n":-2},
      "$push":{"log":{"e":"v"}}})"), update_of(c));
}

TEST(MongoUpdate, EmptyRepeatedOrBadFieldsAreInvalid) {
  EXPECT_FALSE(ds::mongo_update(Change{}));
  EXPECT_FALSE(ds::mongo_update(Change{}.set("a", 1).increment("a", 1)));
  EXPECT_FALSE(ds::mongo_update(Change{}.set("a", 1).set("a.b", 1)));
  EXPECT_FALSE(ds::mongo_update(Change{}.set("$rename", 1)));
  EXPECT_FALSE(ds::mongo_update(Change{}.set("_id", "x")));
}

// std::variant alone gets each of these wrong on g++ 9.
TEST(Value, TextAndIntegersKeepTheirType) {
  char buffer[] = "text";
  char *writable = buffer;
  for (const ds::Value &v : {ds::Value("text"), ds::Value(buffer),
                             ds::Value(writable), ds::Value(std::string("text"))})
    EXPECT_TRUE(std::holds_alternative<std::string>(v));
  EXPECT_TRUE(std::holds_alternative<std::int64_t>(ds::Value(5)));
  EXPECT_TRUE(std::holds_alternative<bool>(ds::Value(true)));
  EXPECT_TRUE(std::holds_alternative<std::nullptr_t>(ds::Value()));
  EXPECT_TRUE(std::holds_alternative<std::nullptr_t>(ds::Value(nullptr)));
}

} // namespace
