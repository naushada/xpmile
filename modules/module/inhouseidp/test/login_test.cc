// modules/module/inhouseidp/test/login_test.cc
//
// Tests for the /login endpoint logic (Phase D part 2).

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "idp_cookie.hpp"
#include "idp_login.hpp"
#include "idp_password.hpp"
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

class MockPasswordVerifier : public idp::IPasswordVerifier {
public:
  bool next_result = true;
  std::string last_password;
  std::string last_hash;
  bool verify(const std::string &password, const std::string &hash) override {
    last_password = password;
    last_hash     = hash;
    return next_result;
  }
};


void seed_valid_pending(ds::test::MemoryStore &db, std::int64_t now = 1000) {
  nlohmann::json pending = {
      {"_id",                    "RT1"},
      {"client_id",              "xpmile-spa"},
      {"redirect_uri",           "https://marvel.app/cb"},
      {"scope",                  "openid email"},
      {"state",                  "RP-STATE"},
      {"nonce",                  "RP-NONCE"},
      {"code_challenge",         "PKCE-1"},
      {"code_challenge_method",  "S256"},
      {"expiresAt",              now + 600},
  };
  db.at("idp.idp_pending_auth") = {ds::test::from_json(pending)};
}

void seed_valid_account(ds::test::MemoryStore &db) {
  nlohmann::json acct = {
      {"accountCode",  "alice"},
      {"passwordHash", "$HASH$"},
      {"email",        "alice@x.com"},
      {"name",         "Alice"},
      {"role",         "Customer"},
  };
  db.at("idp.account") = {ds::test::from_json(acct)};
}

} // namespace

TEST(IdpLogin, ValidCredentials_CreatesSession_Returns200_WithRedirectTo) {
  // Success now returns 200 + JSON body {"ok":true,"redirect_to":"..."}
  // instead of 302 — the SPA (ui-idp Phase F) navigates itself. The
  // Set-Cookie still rides on the 200 so the next /authorize call
  // carries the new session.
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  clock.now = 1000;
  seed_valid_pending(db);
  seed_valid_account(db);

  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto r = idp::login("alice", "pw",
                       "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);

  EXPECT_EQ(r.status,       200);
  EXPECT_EQ(r.content_type, "application/json");

  auto body = nlohmann::json::parse(r.body);
  EXPECT_TRUE(body.value("ok", false));
  const std::string redirect_to = body.value("redirect_to", std::string{});
  EXPECT_TRUE(redirect_to.rfind("/api/v1/idp/authorize?", 0) == 0)
      << "actual: " << redirect_to;
  // Original params propagated through the JSON body:
  EXPECT_NE(redirect_to.find("client_id=xpmile-spa"),           std::string::npos);
  EXPECT_NE(redirect_to.find("redirect_uri="),                  std::string::npos);
  EXPECT_NE(redirect_to.find("state=RP-STATE"),                 std::string::npos);
  EXPECT_NE(redirect_to.find("code_challenge_method=S256"),     std::string::npos);
  // Session cookie was set:
  EXPECT_NE(r.set_cookie.find("xpmile_idp_session="),           std::string::npos);

  // Session was persisted.
  EXPECT_EQ(db.inserts, 0);
  ASSERT_EQ(store.at("idp.sessions").size(), 1u);
  const ds::Document &s = store.at("idp.sessions")[0];
  EXPECT_EQ(std::get<std::string>(s.at("accountCode").v), "alice");
  EXPECT_EQ(std::get<std::string>(s.at("email").v), "alice@x.com");
  EXPECT_EQ(std::get<std::string>(s.at("role").v), "Customer");

  // verifier was called with the right inputs.
  EXPECT_EQ(verifier.last_password, "pw");
  EXPECT_EQ(verifier.last_hash,     "$HASH$");
}

TEST(IdpLogin, EmptyCredentials_Returns_400) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  auto r = idp::login("", "", "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpLogin, MissingPendingAuthCookie_Returns_400) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  auto r = idp::login("alice", "pw", /*cookie_header=*/"",
                       db, sm, verifier, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpLogin, UnknownPendingAuth_Returns_400) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  // No seed → get_document returns empty.
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  auto r = idp::login("alice", "pw", "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpLogin, ExpiredPendingAuth_Returns_400) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  clock.now = 99999;
  seed_valid_pending(db, /*now=*/1000);  // expiresAt = 1600 — long past
  seed_valid_account(db);

  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto r = idp::login("alice", "pw", "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);
  EXPECT_EQ(r.status, 400);
}

TEST(IdpLogin, WrongPassword_Returns_401_NoSessionCreated) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  verifier.next_result = false;  // hash mismatch
  TestClock clock;
  seed_valid_pending(db);
  seed_valid_account(db);

  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto r = idp::login("alice", "wrong",
                       "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);
  EXPECT_EQ(r.status, 401);
  EXPECT_NE(r.body.find("invalid_credentials"), std::string::npos);
  EXPECT_TRUE(store.at("idp.sessions").empty()) << "no session should have been created";
}

TEST(IdpLogin, UnknownAccount_Returns_401_SameAs_WrongPassword) {
  ds::test::MemoryStore db;
  MockPasswordVerifier verifier;
  TestClock clock;
  seed_valid_pending(db);
  // No account seeded → get_document("account",...) returns empty.

  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto r = idp::login("nonexistent", "pw",
                       "xpmile_idp_pending=RT1",
                       db, sm, verifier, clock);

  EXPECT_EQ(r.status, 401);
  // Same body shape as wrong-password — no enumeration leak.
  EXPECT_NE(r.body.find("invalid_credentials"), std::string::npos);
}
