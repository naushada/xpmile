#include "sso_provisioning.hpp"

#include <cctype>

#include "datastore.hpp"
#include "sso_record.hpp"
#include "sso_util.hpp"

namespace sso {

namespace {

std::string to_lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

const ds::Collection kAccounts{"xpmile", "account"};

// Only what a login needs: never the password fields.
const ds::Fields kAccountFields{
    {"loginCredentials.accountCode", "personalInfo.role"}, {}};

ResolvedAccount matched(const ds::Document &acc) {
  ResolvedAccount out;
  out.ok           = true;
  out.account_code = text(acc, "loginCredentials.accountCode");
  out.role         = text(acc, "personalInfo.role");  // never overridden
  return out;
}

// An empty allow-list means the provider imposes no domain restriction.
bool domain_allowed(const std::string &email,
                    const std::vector<std::string> &domains) {
  if (domains.empty()) return true;
  const std::size_t at = email.rfind('@');
  if (at == std::string::npos) return false;
  const std::string dom = to_lower(email.substr(at + 1));
  for (const auto &d : domains)
    if (to_lower(d) == dom) return true;
  return false;
}

// Role for a JIT-created account: the provider default, unless groupRoleMap
// is enabled and one of the user's IdP groups maps to a role.
std::string jit_role(const ProviderConfig &p, const IdentityClaims &claims) {
  std::string role = p.default_role.empty() ? "Customer" : p.default_role;
  if (p.group_role_map_enabled) {
    for (const auto &g : claims.groups) {
      auto it = p.group_role_map.find(g);
      if (it != p.group_role_map.end()) {
        role = it->second;
        break;
      }
    }
  }
  return role;
}

ResolvedAccount jit_create(ds::IDataStore &db, const ProviderConfig &provider,
                           const IdentityClaims &claims) {
  const std::string code = "sso-" + random_token(12);
  const std::string role = jit_role(provider, claims);

  // No passwordHash — a JIT account is SSO-only until a password is set.
  const ds::Document acc{
      {"loginCredentials", ds::Document{{"accountCode", code}}},
      {"personalInfo", ds::Document{{"email", claims.email},
                                    {"name", claims.display_name},
                                    {"role", role}}},
      {"ssoIdentities",
       ds::Array{ds::Document{{"provider", provider.id},
                              {"subject", claims.subject}}}}};

  if (!db.insert_one(kAccounts, acc).ok()) {
    ResolvedAccount failed;
    failed.error = "account could not be created";
    return failed;
  }

  ResolvedAccount out;
  out.ok           = true;
  out.account_code = code;
  out.role         = role;
  return out;
}

} // namespace

ResolvedAccount resolve_account(ds::IDataStore &db,
                                const ProviderConfig &provider,
                                const IdentityClaims &claims) {
  ResolvedAccount out;

  // 1. Match by SSO subject — an account already linked to provider+subject.
  // A failed lookup stops here: carrying on could create a second account.
  {
    const auto found = db.find_one(
        kAccounts,
        ds::Filter{}.element("ssoIdentities",
                             ds::Filter{}
                                 .equals("provider", provider.id)
                                 .equals("subject", claims.subject)),
        kAccountFields);
    if (found.ok()) return matched(found.value);
    if (found.status != ds::Status::NotFound) {
      out.error = "account lookup failed";
      return out;
    }
  }

  // The email-match and JIT paths are gated by the provider's domain
  // allow-list — an email outside it is rejected outright.
  if (!domain_allowed(claims.email, provider.allowed_email_domains)) {
    out.error = "email domain not permitted for this provider";
    return out;
  }

  // 2. Match by verified email — only when the IdP asserts email_verified.
  if (claims.email_verified && !claims.email.empty()) {
    const auto found = db.find_one(
        kAccounts,
        ds::Filter{}.equals("personalInfo.email", to_lower(claims.email)),
        kAccountFields);
    if (found.ok()) {
      const ResolvedAccount acc = matched(found.value);
      // Link the SSO identity so a later login matches by subject.
      db.update(
          kAccounts,
          ds::Filter{}.equals("loginCredentials.accountCode", acc.account_code),
          ds::Change{}.append("ssoIdentities",
                              ds::Document{{"provider", provider.id},
                                           {"subject", claims.subject}}));
      return acc;
    }
    if (found.status != ds::Status::NotFound) {
      out.error = "account lookup failed";
      return out;
    }
  }

  // 3. Just-in-time create.
  return jit_create(db, provider, claims);
}

} // namespace sso
