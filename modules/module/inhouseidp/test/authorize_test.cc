// modules/module/inhouseidp/test/authorize_test.cc
//
// Tests for the /authorize endpoint logic (Phase D part 2).

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "idp_authorize.hpp"
#include "idp_client_registry.hpp"
#include "idp_cookie.hpp"
#include "idp_session.hpp"
#include "json.hpp"
#include "mongodbc.hpp"
#include "sso_session.hpp"  // sso::IClock

#include "../../datastore/test/memory_store.hpp"

#include "../../datastore/test/json_doc.hpp"

namespace {

class TestClock : public sso::IClock {
public:
  std::int64_t now = 1000;
  std::int64_t now_unix() const override { return now; }
};


idp::IdpClientRegistry registry_with_xpmile_spa(ds::test::MemoryStore &db) {
  nlohmann::json arr = nlohmann::json::array();
  arr.push_back({
      {"_id",                    "xpmile-spa"},
      {"clientName",             "xpmile SPA"},
      {"redirectUris",           {"https://marvel.app/cb"}},
      {"postLogoutRedirectUris", {"https://marvel.app/login"}},
      {"scopes",                 {"openid", "email", "profile"}},
      {"grantTypes",             {"authorization_code"}},
  });
  db.at("idp.idp_clients") = ds::test::rows(arr);
  idp::IdpClientRegistry reg;
  reg.reload(db);
  return reg;
}

std::map<std::string, std::string> valid_query() {
  return {
      {"response_type",         "code"},
      {"client_id",             "xpmile-spa"},
      {"redirect_uri",          "https://marvel.app/cb"},
      {"scope",                 "openid email profile"},
      {"state",                 "RP-STATE-1"},
      {"nonce",                 "RP-NONCE-1"},
      {"code_challenge",        "PKCE-CHALLENGE-1"},
      {"code_challenge_method", "S256"},
  };
}

} // namespace

// ── parameter validation ─────────────────────────────────────────────────────

TEST(IdpAuthorize, RejectsMissingClientId) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  auto q = valid_query();
  q.erase("client_id");
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpAuthorize, RejectsUnknownClientId) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["client_id"] = "unknown";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
  EXPECT_NE(r.body.find("invalid_client"), std::string::npos);
}

TEST(IdpAuthorize, RejectsUnregisteredRedirectUri) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["redirect_uri"] = "https://evil.com/cb";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpAuthorize, RejectsResponseTypeOtherThanCode) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["response_type"] = "token";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
  EXPECT_NE(r.body.find("unsupported_response_type"), std::string::npos);
}

TEST(IdpAuthorize, RejectsMissingPKCEChallenge) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["code_challenge"] = "";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpAuthorize, RejectsCodeChallengeMethodOtherThanS256) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["code_challenge_method"] = "plain";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpAuthorize, RejectsMissingOpenidScope) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q["scope"] = "email profile";
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
  EXPECT_NE(r.body.find("invalid_scope"), std::string::npos);
}

TEST(IdpAuthorize, RequiresState_CsrfDefense) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto q = valid_query();
  q.erase("state");
  auto r = idp::authorize(q, "", db, reg, sm, clock);
  EXPECT_EQ(r.status, 400);
}

// ── no session → redirect to /login + persist pending_auth ──────────────────

TEST(IdpAuthorize, NoSession_PersistsPendingAuth_AndRedirectsToLogin) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  clock.now = 1000;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  auto r = idp::authorize(valid_query(), /*cookie_header=*/"", db, reg, sm, clock);

  EXPECT_EQ(r.status, 302);
  EXPECT_EQ(r.location, "/idp/login");
  EXPECT_NE(r.set_cookie.find("xpmile_idp_pending="), std::string::npos);

  // Verify the pending_auth doc was persisted.
  ASSERT_EQ(db.at("idp.idp_pending_auth").size(), 1u);
  auto doc = ds::test::to_json(db.at("idp.idp_pending_auth")[0]);
  EXPECT_EQ(doc["client_id"],    "xpmile-spa");
  EXPECT_EQ(doc["redirect_uri"], "https://marvel.app/cb");
  EXPECT_EQ(doc["state"],        "RP-STATE-1");
  EXPECT_EQ(doc["nonce"],        "RP-NONCE-1");
  EXPECT_EQ(doc["expiresAt"].get<std::int64_t>(), 1000 + 600);
}

// ── valid session → mint code + redirect to RP ──────────────────────────────

TEST(IdpAuthorize, ValidSession_MintsCode_AndRedirectsToRp) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  clock.now = 1000;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  // Seed a valid session for "SID1".
  store.at("idp.sessions") = {{
      {"_id",         "SID1"},
      {"accountCode", "alice"},
      {"email",       "alice@x.com"},
      {"name",        "Alice"},
      {"role",        "Customer"},
      {"expiresAt",   std::int64_t{99999}}}};

  auto r = idp::authorize(valid_query(),
                            "xpmile_idp_session=SID1",
                            db, reg, sm, clock);

  EXPECT_EQ(r.status, 302);
  // Location should start with the registered redirect_uri and contain
  // code= and state=.
  EXPECT_TRUE(r.location.rfind("https://marvel.app/cb?", 0) == 0)
      << "actual: " << r.location;
  EXPECT_NE(r.location.find("code=") , std::string::npos);
  EXPECT_NE(r.location.find("&state=RP-STATE-1"), std::string::npos);

  // Verify the code doc was persisted.
  ASSERT_EQ(db.at("idp.idp_codes").size(), 1u);
  auto doc = ds::test::to_json(db.at("idp.idp_codes")[0]);
  EXPECT_EQ(doc["client_id"],            "xpmile-spa");
  EXPECT_EQ(doc["user_sub"],             "alice");
  EXPECT_EQ(doc["user_email"],           "alice@x.com");
  EXPECT_EQ(doc["redirect_uri"],         "https://marvel.app/cb");
  EXPECT_EQ(doc["nonce"],                "RP-NONCE-1");
  EXPECT_EQ(doc["code_challenge"],       "PKCE-CHALLENGE-1");
  EXPECT_EQ(doc["code_challenge_method"], "S256");
  EXPECT_EQ(doc["expiresAt"].get<std::int64_t>(), 1000 + 30);
}

TEST(IdpAuthorize, ExpiredSession_TreatedAsNoSession) {
  ds::test::MemoryStore db;
  auto reg = registry_with_xpmile_spa(db);
  TestClock clock;
  clock.now = 1000000;  // very far in the future
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  store.at("idp.sessions") = {{
      {"_id", "SID1"}, {"accountCode", "alice"}, {"expiresAt", std::int64_t{500}}}};

  auto r = idp::authorize(valid_query(),
                            "xpmile_idp_session=SID1",
                            db, reg, sm, clock);

  // Expired → falls through to the "no session" path.
  EXPECT_EQ(r.status, 302);
  EXPECT_EQ(r.location, "/idp/login");
  EXPECT_EQ(db.at("idp.idp_pending_auth").size(), 1u);
}
