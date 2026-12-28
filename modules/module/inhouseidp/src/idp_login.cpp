#include "idp_login.hpp"

#include <iomanip>
#include <sstream>

#include "idp_cookie.hpp"
#include "idp_password.hpp"
#include "idp_session.hpp"
#include "json.hpp"
#include "datastore.hpp"
#include "sso_record.hpp"

namespace idp {

namespace {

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

std::string url_encode(const std::string &s) {
  std::ostringstream os;
  os << std::hex << std::uppercase;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~') {
      os << static_cast<char>(c);
    } else {
      os << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
    }
  }
  return os.str();
}

} // namespace

sso::SsoHttpResult login(
    const std::string &user,
    const std::string &password,
    const std::string &cookie_header,
    ds::IDataStore &db,
    IdpSessionManager &sessions,
    IPasswordVerifier &verifier,
    sso::IClock &clock) {

  if (user.empty() || password.empty()) {
    return error_response(400, "invalid_request",
                            "username and password are required");
  }

  // Resolve the pending-auth cookie.
  const std::string req_token =
      parse_cookie(cookie_header, kIdpPendingCookieName);
  if (req_token.empty()) {
    return error_response(400, "invalid_request",
                            "missing or expired pending-auth cookie");
  }

  // Look up the pending_auth doc.
  const auto pending_found = db.find_one(
      {"idp", "idp_pending_auth"}, ds::Filter{}.equals("_id", req_token));
  if (pending_found.status == ds::Status::NotFound) {
    return error_response(400, "invalid_request",
                            "pending-auth not found");
  }
  if (!pending_found.ok()) {
    return error_response(500, "server_error", "database unavailable");
  }
  const ds::Document &pending = pending_found.value;

  const std::int64_t now = clock.now_unix();
  if (sso::number(pending, "expiresAt") <= now) {
    return error_response(400, "invalid_request", "pending-auth expired");
  }

  // Look up the account in idp.account.
  const auto acct_found = db.find_one(
      {"idp", "account"}, ds::Filter{}.equals("accountCode", user),
      {{"passwordHash", "email", "name", "role"}, {}});

  // Same error response whether the account is missing or the password
  // is wrong — no account enumeration via /login. (The IdP /authorize
  // already exposes user_sub via the issued code, but only AFTER the
  // password check passes.)
  auto wrong_credentials = []() {
    return error_response(401, "invalid_credentials", "wrong credentials");
  };

  if (acct_found.status == ds::Status::NotFound) {
    return wrong_credentials();
  }
  if (!acct_found.ok()) {
    return error_response(500, "server_error", "database unavailable");
  }
  const ds::Document &acct = acct_found.value;

  if (!verifier.verify(password, sso::text(acct, "passwordHash"))) {
    return wrong_credentials();
  }

  // Mint the IdP session.
  NewIdpSessionParams params;
  params.accountCode = user;
  params.email       = sso::text(acct, "email");
  params.name        = sso::text(acct, "name");
  params.role        = sso::text(acct, "role");
  const std::string sid = sessions.create(params);
  if (sid.empty()) {
    return error_response(500, "server_error", "could not mint session");
  }

  // Build the resume URL — back to /authorize with the original
  // parameters reconstructed from the pending_auth doc.
  std::ostringstream loc;
  loc << "/api/v1/idp/authorize"
      << "?response_type=code"
      << "&client_id="     << url_encode(sso::text(pending, "client_id"))
      << "&redirect_uri="  << url_encode(sso::text(pending, "redirect_uri"))
      << "&scope="         << url_encode(sso::text(pending, "scope"))
      << "&state="         << url_encode(sso::text(pending, "state"))
      << "&nonce="         << url_encode(sso::text(pending, "nonce"))
      << "&code_challenge="<< url_encode(sso::text(pending, "code_challenge"))
      << "&code_challenge_method="
                           << url_encode(pending.count("code_challenge_method")
                                        ? sso::text(pending, "code_challenge_method")
                                        : std::string{"S256"});

  // Return 200 + JSON, not 302. The SPA (ui-idp, Phase F) drives
  // the post-login navigation itself: on this 200 it does
  // `window.location = body.redirect_to` so the browser walks
  // /authorize → RP redirect naturally; on a 4xx
  // (invalid_credentials etc) it surfaces error_description via
  // PubsubsvcService.emit_loginError instead of letting the browser
  // render the JSON body raw. Set-Cookie still rides on the 200 so
  // the next /authorize call carries the new session.
  //
  // Trade-off vs the original 302 contract documented in design §3:
  // the no-JS happy path is no longer functional (the browser just
  // sees a JSON page). Acceptable — the IdP portal assumes JS, the
  // 100-line SPA is the floor of what gets shipped.
  nlohmann::json ok_body = {
      {"ok",          true},
      {"redirect_to", loc.str()},
  };
  sso::SsoHttpResult r;
  r.status       = 200;
  r.content_type = "application/json";
  r.body         = ok_body.dump();
  r.set_cookie   = build_idp_session_cookie(sid);
  return r;
}

} // namespace idp
