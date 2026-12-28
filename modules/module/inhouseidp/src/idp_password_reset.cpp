#include "idp_password_reset.hpp"

#include <cstdint>
#include <sstream>

#include "idp_email_sender.hpp"
#include "idp_password_hasher.hpp"
#include "idp_session.hpp"
#include "json.hpp"
#include "datastore.hpp"
#include "sso_record.hpp"
#include "sso_util.hpp"  // sso::random_token

namespace idp {

namespace {

inline constexpr const char *kResetTokenColl = "password_reset_tokens";
inline constexpr const char *kAccountColl    = "account";

sso::SsoHttpResult ok_empty() {
  sso::SsoHttpResult r;
  r.status       = 200;
  r.content_type = "application/json";
  r.body         = "{}";
  return r;
}

sso::SsoHttpResult error_response(int status, const std::string &error,
                                    const std::string &description = {}) {
  sso::SsoHttpResult r;
  r.status       = status;
  r.content_type = "application/json";
  nlohmann::json body = {{"error", error}};
  if (!description.empty()) body["error_description"] = description;
  r.body = body.dump();
  return r;
}

ds::Result<ds::Document> look_up_account(ds::IDataStore &db,
                                         const std::string &email,
                                         const std::string &account_code) {
  const ds::Collection accounts{"idp", kAccountColl};
  const ds::Fields fields{{"email", "accountCode"}, {}};
  // Email wins when both are present (matches what the design says).
  return db.find_one(accounts,
                     email.empty()
                         ? ds::Filter{}.equals("accountCode", account_code)
                         : ds::Filter{}.equals("email", email),
                     fields);
}

std::string build_reset_email_body(const std::string &portal_base,
                                     const std::string &token,
                                     long ttl_sec) {
  std::ostringstream os;
  os << "Hello,\n\n"
     << "We received a request to reset your xpmile password. To "
        "continue, open the link below:\n\n"
     << portal_base << "/password/reset?token=" << token << "\n\n"
     << "This link expires in " << (ttl_sec / 60) << " minutes. If you "
        "did not request this, you can safely ignore this email — your "
        "current password remains unchanged.\n\n"
     << "— xpmile";
  return os.str();
}

} // namespace

sso::SsoHttpResult reset_request(
    const std::string &email,
    const std::string &account_code,
    ds::IDataStore &db,
    IEmailSender &email_sender,
    sso::IClock &clock,
    const PasswordResetConfig &cfg) {

  if (email.empty() && account_code.empty()) {
    return error_response(400, "invalid_request",
                           "email or accountCode is required");
  }

  // Look up the account. We DO NOT report whether it exists or not —
  // both branches return the same 200 to defeat enumeration.
  const auto acct = look_up_account(db, email, account_code);
  if (!acct.ok()) {
    // Trouble looking up is reported the same way, for the same reason.
    return ok_empty();
  }

  const std::string account_email = sso::text(acct.value, "email");
  const std::string acct_code     = sso::text(acct.value, "accountCode");
  if (account_email.empty() || acct_code.empty()) {
    return ok_empty();
  }

  // Mint and persist the token.
  const std::int64_t now   = clock.now_unix();
  const std::string token  = sso::random_token(32);
  const ds::Document token_doc{
      {"_id",         token},
      {"accountCode", acct_code},
      {"email",       account_email},
      {"createdAt",   now},
      {"expiresAt",   now + cfg.token_ttl_sec},
  };
  if (!db.insert_one({"idp", kResetTokenColl}, token_doc).ok()) {
    return ok_empty();  // a link that cannot work is not sent
  }

  // Send the email. (We don't gate the 200 on accept — the email
  // pipeline may be async; gating would leak information about
  // delivery success.)
  email_sender.send(account_email,
                     "Reset your xpmile password",
                     build_reset_email_body(cfg.portal_base_url,
                                              token,
                                              cfg.token_ttl_sec));
  return ok_empty();
}

sso::SsoHttpResult reset_confirm(
    const std::string &token,
    const std::string &new_password,
    ds::IDataStore &db,
    IPasswordHasher &hasher,
    IdpSessionManager &sessions,
    sso::IClock &clock,
    const PasswordResetConfig &cfg) {

  if (token.empty()) {
    return error_response(400, "invalid_request", "missing token");
  }
  if (new_password.size() < cfg.min_password_length) {
    return error_response(400, "weak_password",
                           "password must be at least " +
                               std::to_string(cfg.min_password_length) +
                               " characters");
  }

  // Look up the reset token.
  const ds::Collection tokens{"idp", kResetTokenColl};
  const auto this_token = ds::Filter{}.equals("_id", token);
  const auto found = db.find_one(tokens, this_token);
  if (found.status == ds::Status::NotFound) {
    return error_response(400, "invalid_token", "unknown or used token");
  }
  if (!found.ok()) {
    return error_response(500, "server_error", "database unavailable");
  }
  const ds::Document &tok_doc = found.value;

  const std::int64_t now = clock.now_unix();
  if (sso::number(tok_doc, "expiresAt") <= now) {
    return error_response(400, "invalid_token", "token expired");
  }

  const std::string acct_code =
      sso::text(tok_doc, "accountCode");
  if (acct_code.empty()) {
    return error_response(400, "invalid_token", "token missing accountCode");
  }

  // Update the account's password hash.
  const std::string new_hash = hasher.hash(new_password);
  const auto updated = db.update(
      {"idp", kAccountColl}, ds::Filter{}.equals("accountCode", acct_code),
      ds::Change{}.set("passwordHash", new_hash).set("passwordUpdatedAt", now));
  if (!updated.ok()) {
    return error_response(500, "server_error", "database unavailable");
  }
  if (updated.value == 0) {
    return error_response(400, "invalid_token", "account no longer exists");
  }

  // Burn the token (one-time use). Best effort — even if delete returns
  // false (already gone) the update above is what protects.
  db.remove(tokens, this_token);

  // Revoke every live IdP session for the account so they must re-login
  // with the new password.
  sessions.revoke_all_for_account(acct_code);

  return ok_empty();
}

} // namespace idp
