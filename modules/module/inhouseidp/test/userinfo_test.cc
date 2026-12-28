// modules/module/inhouseidp/test/userinfo_test.cc

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "idp_userinfo.hpp"
#include "json.hpp"
#include "mongodbc.hpp"
#include "sso_session.hpp"

#include "../../datastore/test/memory_store.hpp"

#include "../../datastore/test/json_doc.hpp"

namespace {

class TestClock : public sso::IClock {
public:
  std::int64_t now = 1000;
  std::int64_t now_unix() const override { return now; }
};


} // namespace

TEST(IdpUserinfo, ValidBearer_Returns_Claims) {
  ds::test::MemoryStore db;
  TestClock clock; clock.now = 1000;
  nlohmann::json doc = {
      {"_id",       "AT1"},
      {"client_id", "xpmile-spa"},
      {"sub",       "alice"},
      {"email",     "a@x.com"},
      {"name",      "Alice"},
      {"role",      "Admin"},
      {"expiresAt", 10000},
  };
  db.at("idp.idp_access_tokens") = {ds::test::from_json(doc)};

  auto r = idp::userinfo("Bearer AT1", db, clock);
  ASSERT_EQ(r.status, 200);
  auto j = nlohmann::json::parse(r.body);
  EXPECT_EQ(j["sub"],   "alice");
  EXPECT_EQ(j["email"], "a@x.com");
  EXPECT_EQ(j["name"],  "Alice");
  EXPECT_EQ(j["role"],  "Admin");
}

TEST(IdpUserinfo, MissingAuthorizationHeader_Returns_401) {
  ds::test::MemoryStore db; TestClock clock;
  auto r = idp::userinfo("", db, clock);
  EXPECT_EQ(r.status, 401);
}

TEST(IdpUserinfo, MalformedAuthorizationHeader_Returns_401) {
  ds::test::MemoryStore db; TestClock clock;
  // Not "Bearer ..."
  auto r = idp::userinfo("Basic abc:def", db, clock);
  EXPECT_EQ(r.status, 401);
}

TEST(IdpUserinfo, UnknownAccessToken_Returns_401) {
  ds::test::MemoryStore db; TestClock clock;
  auto r = idp::userinfo("Bearer UNKNOWN", db, clock);
  EXPECT_EQ(r.status, 401);
}

TEST(IdpUserinfo, ExpiredAccessToken_Returns_401) {
  ds::test::MemoryStore db; TestClock clock; clock.now = 99999;
  nlohmann::json doc = {
      {"_id", "AT1"}, {"sub", "alice"}, {"expiresAt", 500},  // past
  };
  db.at("idp.idp_access_tokens") = {ds::test::from_json(doc)};
  auto r = idp::userinfo("Bearer AT1", db, clock);
  EXPECT_EQ(r.status, 401);
}

TEST(IdpUserinfo, BearerSchemeIsCaseInsensitive) {
  ds::test::MemoryStore db; TestClock clock;
  nlohmann::json doc = {{"_id","AT1"},{"sub","alice"},{"expiresAt",99999}};
  db.at("idp.idp_access_tokens") = {ds::test::from_json(doc)};
  EXPECT_EQ(idp::userinfo("bearer AT1", db, clock).status, 200);
  EXPECT_EQ(idp::userinfo("BEARER AT1", db, clock).status, 200);
}
