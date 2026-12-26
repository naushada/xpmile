#include "sso_authz.hpp"

#include <openssl/crypto.h>

namespace sso {

bool sso_requires_session(const std::string &uri) {
  if (uri.rfind("/api/v1/", 0) != 0) return false;      // not an API route
  if (uri == "/api/v1/account/login") return false;     // login itself
  if (uri.rfind("/api/v1/sso/", 0) == 0) return false;  // the SSO flow
  if (uri.rfind("/api/v1/idp/", 0) == 0) return false;  // own OIDC auth
  return true;
}

bool sso_authorize(const std::string &uri, bool has_valid_session) {
  return !sso_requires_session(uri) || has_valid_session;
}

bool sso_api_key_ok(const std::string &presented, const std::string &expected) {
  if (expected.empty() || presented.size() != expected.size()) return false;
  return CRYPTO_memcmp(presented.data(), expected.data(), expected.size()) == 0;
}

bool sso_path_is_safe(const std::string &uri) {
  std::size_t start = 0;
  while (start <= uri.size()) {
    std::size_t end = uri.find('/', start);
    if (end == std::string::npos) end = uri.size();
    if (uri.compare(start, end - start, "..") == 0) return false;
    start = end + 1;
  }
  return true;
}

} // namespace sso
