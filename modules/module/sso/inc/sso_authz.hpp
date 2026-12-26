#ifndef SSO_AUTHZ_HPP
#define SSO_AUTHZ_HPP

#include <string>

/**
 * @file sso_authz.hpp
 * @brief Endpoint auth-enforcement predicate (Phase F.2,
 *        docs/design/sso/sso-design.md §14 Q1).
 *
 * process_request enforces this on every request except CORS preflights.
 * Browsers authenticate with the session cookie; callers that cannot hold a
 * session (on-prem Vaadin console, scripts) send the X-Api-Key header.
 */
namespace sso {

/**
 * @brief Does reaching this request URI require a valid session?
 *
 * Exempt: non-`/api/v1/` routes (static assets), the password-login endpoint,
 * the SSO flow — `/api/v1/sso/` paths run before a session exists, since a
 * session is their output — and `/api/v1/idp/`, whose handlers do their own
 * OIDC authentication. Every other `/api/v1/` route is protected.
 */
bool sso_requires_session(const std::string &uri);

/**
 * @brief The auth-enforcement decision.
 * @return true to allow the request; false means a protected endpoint was
 *         reached without a valid session and must be rejected with 401.
 */
bool sso_authorize(const std::string &uri, bool has_valid_session);

/**
 * @brief Does @p presented match the configured service key?
 *
 * False when either is empty, so an unset key admits nobody.
 */
bool sso_api_key_ok(const std::string &presented, const std::string &expected);

/**
 * @brief Is the decoded request path free of `..` segments?
 *
 * The static-file routes append the path to a directory, so `..` would read
 * any file the process can.
 */
bool sso_path_is_safe(const std::string &uri);

} // namespace sso

#endif // SSO_AUTHZ_HPP
