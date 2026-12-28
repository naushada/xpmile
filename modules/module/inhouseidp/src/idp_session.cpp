#include "idp_session.hpp"

#include "datastore.hpp"
#include "sso_util.hpp"  // sso::random_token

namespace idp {
namespace {

ds::Collection sessions() {
  return {IdpSessionManager::kDb, IdpSessionManager::kColl};
}

std::string text(const ds::Document &d, const char *key) {
  const auto it = d.find(key);
  if (it == d.end()) return {};
  const auto *s = std::get_if<std::string>(&it->second.v);
  return s ? *s : std::string{};
}

} // namespace

IdpSessionManager::IdpSessionManager(ds::IDataStore &db, sso::IClock &clock,
                                     long max_age)
    : m_db(db), m_clock(clock), m_max_age(max_age) {}

std::string IdpSessionManager::create(const NewIdpSessionParams &params) {
  const std::string sid = sso::random_token(32);
  if (sid.empty()) return {};

  const std::int64_t now = m_clock.now_unix();
  const ds::Document doc{
      {"_id",         sid},
      {"accountCode", params.accountCode},
      {"email",       params.email},
      {"name",        params.name},
      {"role",        params.role},
      {"createdAt",   now},
      {"lastSeenAt",  now},
      {"expiresAt",   now + m_max_age},
  };
  if (!m_db.insert_one(sessions(), doc).ok()) return {};
  return sid;
}

IdpAuthContext IdpSessionManager::lookup(const std::string &sid) {
  IdpAuthContext ctx;
  if (sid.empty()) return ctx;

  const auto found =
      m_db.find_one(sessions(), ds::Filter{}.equals("_id", sid));
  if (!found.ok()) return ctx;

  const auto it = found.value.find("expiresAt");
  const auto *expires_at = it == found.value.end()
                               ? nullptr
                               : std::get_if<std::int64_t>(&it->second.v);
  if (expires_at && *expires_at > 0 && m_clock.now_unix() >= *expires_at)
    return ctx;

  ctx.valid       = true;
  ctx.sid         = sid;
  ctx.accountCode = text(found.value, "accountCode");
  ctx.email = text(found.value, "email");
  ctx.name = text(found.value, "name");
  ctx.role = text(found.value, "role");
  return ctx;
}

void IdpSessionManager::revoke(const std::string &sid) {
  if (sid.empty()) return;
  m_db.remove(sessions(), ds::Filter{}.equals("_id", sid));
}

void IdpSessionManager::revoke_all_for_account(const std::string &accountCode) {
  if (accountCode.empty()) return;
  m_db.remove(sessions(), ds::Filter{}.equals("accountCode", accountCode));
}

} // namespace idp
