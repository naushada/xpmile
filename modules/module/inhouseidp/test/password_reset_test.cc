// modules/module/inhouseidp/test/password_reset_test.cc
//
// Tests for the password-reset endpoints (Phase G). The two endpoints
// share a setup: an in-memory store holds the records, plus mock
// IPasswordHasher and IEmailSender.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "idp_email_sender.hpp"
#include "idp_password_hasher.hpp"
#include "idp_password_reset.hpp"
#include "idp_session.hpp"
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

class MockEmailSender : public idp::IEmailSender {
public:
  struct Sent { std::string to, subject, body; };
  std::vector<Sent> sent;
  bool next_result = true;
  bool send(const std::string &to, const std::string &subject,
             const std::string &body) override {
    sent.push_back({to, subject, body});
    return next_result;
  }
};

class MockHasher : public idp::IPasswordHasher {
public:
  std::string last_password;
  std::string hash(const std::string &password) override {
    last_password = password;
    return "hash:" + password;
  }
};


idp::PasswordResetConfig test_cfg() {
  idp::PasswordResetConfig cfg;
  cfg.portal_base_url      = "https://idp.example";
  cfg.from_address         = "no-reply@xpmile.app";
  cfg.token_ttl_sec        = 3600;
  cfg.min_password_length  = 8;
  return cfg;
}

void seed_account(ds::test::MemoryStore &db, const std::string &code = "alice",
                   const std::string &email = "alice@x.com") {
  nlohmann::json acct = {
      {"accountCode", code},
      {"email",       email},
      {"name",        "Alice"},
  };
  db.at("idp.account") = {ds::test::from_json(acct)};
}

void seed_reset_token(ds::test::MemoryStore &db, const std::string &token,
                        const std::string &acct_code,
                        std::int64_t expires_at) {
  nlohmann::json doc = {
      {"_id",         token},
      {"accountCode", acct_code},
      {"email",       "alice@x.com"},
      {"createdAt",   500},
      {"expiresAt",   expires_at},
  };
  db.at("idp.password_reset_tokens") = {ds::test::from_json(doc)};
}

} // namespace

// ── reset_request ────────────────────────────────────────────────────────────

TEST(PasswordResetRequest, ValidEmail_PersistsToken_AndSendsEmail) {
  ds::test::MemoryStore db;
  MockEmailSender email;
  TestClock clock; clock.now = 1000;
  seed_account(db);

  auto r = idp::reset_request("alice@x.com", "", db, email, clock, test_cfg());

  EXPECT_EQ(r.status, 200);

  // Token was persisted to the right collection in the right db.
  ASSERT_EQ(db.at("idp.password_reset_tokens").size(), 1u);
  auto tok_doc = ds::test::to_json(db.at("idp.password_reset_tokens")[0]);
  EXPECT_EQ(tok_doc["accountCode"], "alice");
  EXPECT_EQ(tok_doc["email"],       "alice@x.com");
  EXPECT_EQ(tok_doc["expiresAt"].get<std::int64_t>(), 1000 + 3600);

  // Email was sent — to the account's address, containing the
  // token in a reset URL under portal_base_url.
  ASSERT_EQ(email.sent.size(), 1u);
  EXPECT_EQ(email.sent[0].to, "alice@x.com");
  EXPECT_NE(email.sent[0].body.find("https://idp.example/password/reset?token="),
            std::string::npos);
  EXPECT_NE(email.sent[0].body.find(tok_doc["_id"].get<std::string>()),
            std::string::npos);
}

TEST(PasswordResetRequest, UnknownEmail_Returns_200_NoTokenNoEmail) {
  // Enumeration defence: the response shape must NOT differ between
  // "real" and "unknown" addresses.
  ds::test::MemoryStore db;
  MockEmailSender email;
  TestClock clock;
  // No seed → get_document returns empty.

  auto r = idp::reset_request("ghost@x.com", "", db, email, clock, test_cfg());

  EXPECT_EQ(r.status, 200);
  EXPECT_TRUE(db.at("idp.password_reset_tokens").empty()) << "no token should be persisted";
  EXPECT_TRUE(email.sent.empty())  << "no email should be sent";
}

TEST(PasswordResetRequest, AccountCodeLookup_AlsoWorks) {
  ds::test::MemoryStore db;
  MockEmailSender email;
  TestClock clock;
  seed_account(db);
  auto r = idp::reset_request("", "alice", db, email, clock, test_cfg());
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(db.at("idp.password_reset_tokens").size(), 1u);
  EXPECT_EQ(email.sent.size(), 1u);
}

TEST(PasswordResetRequest, MissingBothFields_Returns_400) {
  ds::test::MemoryStore db;
  MockEmailSender email;
  TestClock clock;
  auto r = idp::reset_request("", "", db, email, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
}

// ── reset_confirm ────────────────────────────────────────────────────────────

TEST(PasswordResetConfirm, ValidToken_UpdatesPassword_DeletesToken) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock; clock.now = 1000;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);

  seed_account(db);
  seed_reset_token(db, "RT1", "alice", /*expires_at=*/99999);

  auto r = idp::reset_confirm("RT1", "newpassword123",
                                db, hasher, sm, clock, test_cfg());

  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(hasher.last_password, "newpassword123");

  // The account update happened.
  const auto account = ds::test::to_json(db.at("idp.account")[0]);
  EXPECT_EQ(account["passwordHash"], "hash:newpassword123");

  // The token was burned.
  EXPECT_TRUE(db.at("idp.password_reset_tokens").empty());
}

TEST(PasswordResetConfirm, UnknownToken_Returns_400) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  // No seed → token lookup returns empty.
  auto r = idp::reset_confirm("UNKNOWN", "newpassword123",
                                db, hasher, sm, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
  EXPECT_EQ(db.updates, 0);
}

TEST(PasswordResetConfirm, ExpiredToken_Returns_400) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock; clock.now = 99999;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  seed_reset_token(db, "RT1", "alice", /*expires_at=*/500);
  auto r = idp::reset_confirm("RT1", "newpassword123",
                                db, hasher, sm, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
  EXPECT_NE(r.body.find("expired"), std::string::npos);
}

TEST(PasswordResetConfirm, MissingToken_Returns_400) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  auto r = idp::reset_confirm("", "newpassword123",
                                db, hasher, sm, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
}

TEST(PasswordResetConfirm, PasswordTooShort_Returns_400) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  seed_reset_token(db, "RT1", "alice", /*expires_at=*/99999);
  auto r = idp::reset_confirm("RT1", "short",
                                db, hasher, sm, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
  EXPECT_NE(r.body.find("weak_password"), std::string::npos);
  // Hasher must NOT have been called.
  EXPECT_TRUE(hasher.last_password.empty());
  // No DB writes.
  EXPECT_EQ(db.updates, 0);
}

TEST(PasswordResetConfirm, AccountGone_BetweenTokenAndUpdate_Returns_400) {
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  seed_reset_token(db, "RT1", "alice", /*expires_at=*/99999);
  // no account record: the update finds nothing
  auto r = idp::reset_confirm("RT1", "newpassword123",
                                db, hasher, sm, clock, test_cfg());
  EXPECT_EQ(r.status, 400);
  // Token should NOT have been deleted on a failed update.
  EXPECT_EQ(db.at("idp.password_reset_tokens").size(), 1u);
}

TEST(PasswordResetConfirm, SuccessfulReset_RevokesAllSessions) {
  // Verify that reset_confirm triggers session revocation by checking
  // for the underlying delete on `sessions` with an accountCode filter.
  // Only alice's sessions may go.
  ds::test::MemoryStore db;
  MockHasher hasher;
  TestClock clock;
  ds::test::MemoryStore store;
  idp::IdpSessionManager sm(store, clock);
  seed_account(db);
  seed_reset_token(db, "RT1", "alice", /*expires_at=*/99999);

  store.at("idp.sessions") = {{{"_id", "S1"}, {"accountCode", "alice"}},
                              {{"_id", "S2"}, {"accountCode", "bob"}}};

  auto r = idp::reset_confirm("RT1", "newpassword123",
                                db, hasher, sm, clock, test_cfg());
  ASSERT_EQ(r.status, 200);

  ASSERT_EQ(store.at("idp.sessions").size(), 1u);
  EXPECT_EQ(std::get<std::string>(store.at("idp.sessions")[0].at("_id").v), "S2");
}
