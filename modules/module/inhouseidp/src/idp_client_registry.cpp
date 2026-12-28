#include "idp_client_registry.hpp"

#include "json.hpp"
#include "datastore.hpp"
#include "sso_record.hpp"

namespace idp {

namespace {

std::vector<std::string> string_list(const ds::Document &d, const char *key) {
  std::vector<std::string> out;
  const auto it = d.find(key);
  if (it == d.end()) return out;
  if (const auto *items = std::get_if<ds::Array>(&it->second.v))
    for (const auto &item : *items)
      if (const auto *s = std::get_if<std::string>(&item.v)) out.push_back(*s);
  return out;
}

} // namespace

std::int32_t IdpClientRegistry::reload(ds::IDataStore &db) {
  const auto rows = db.find_many({"idp", kColl}, ds::Filter::all());
  if (!rows.ok()) return -1;

  m_clients.clear();
  for (const auto &row : rows.value) {
    IdpClient c;
    // Allow either {"_id":"..."} (Mongo doc id) or {"clientId":"..."}.
    c.clientId = sso::text(row, "_id");
    if (c.clientId.empty()) c.clientId = sso::text(row, "clientId");
    c.clientName             = sso::text(row, "clientName");
    c.clientSecretHash       = sso::text(row, "clientSecretHash");
    c.redirectUris           = string_list(row, "redirectUris");
    c.postLogoutRedirectUris = string_list(row, "postLogoutRedirectUris");
    c.scopes                 = string_list(row, "scopes");
    c.grantTypes             = string_list(row, "grantTypes");
    if (!c.clientId.empty()) m_clients.push_back(std::move(c));
  }
  return static_cast<std::int32_t>(m_clients.size());
}

const IdpClient *IdpClientRegistry::find(const std::string &client_id) const {
  for (const auto &c : m_clients) {
    if (c.clientId == client_id) return &c;
  }
  return nullptr;
}

bool IdpClientRegistry::validate_redirect_uri(
    const std::string &client_id, const std::string &redirect_uri) const {
  const IdpClient *c = find(client_id);
  if (!c || redirect_uri.empty()) return false;
  for (const auto &registered : c->redirectUris) {
    if (registered == redirect_uri) return true;  // exact byte match
  }
  return false;
}

bool IdpClientRegistry::validate_post_logout_redirect_uri(
    const std::string &client_id, const std::string &uri) const {
  const IdpClient *c = find(client_id);
  if (!c || uri.empty()) return false;
  for (const auto &registered : c->postLogoutRedirectUris) {
    if (registered == uri) return true;
  }
  return false;
}

} // namespace idp
