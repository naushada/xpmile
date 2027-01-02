#include "webservice.hpp"

#include <set>
#include "emailservice.hpp"
#include "http_parser.hpp"
#include "idp_authorize.hpp"
#include "sso_authz.hpp"
#include "idp_discovery.hpp"
#include "idp_end_session.hpp"
#include "idp_jwks.hpp"
#include "idp_login.hpp"
#include "idp_password_reset.hpp"
#include "idp_pbkdf2_credentials.hpp"
#include "idp_session.hpp"
#include "idp_smtp_sender.hpp"
#include "idp_token.hpp"
#include "idp_userinfo.hpp"
#include "wsdb_jwt_signer.hpp"
#include "json.hpp"
#include "mongo_store.hpp"
#include "ws_store.hpp"
#include "saml_provider.hpp"
#include "sso_cookie.hpp"
#include "sso_endpoints.hpp"
#include "wsframe.hpp"
#include <algorithm>
#include <bsoncxx/json.hpp>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

using json = nlohmann::json;

namespace {

/// The status or request line without a query string, which can hold a
/// password or a reset token. Nothing else of a message is logged.
std::string first_line(const std::string &message) {
  std::string line = message.substr(0, message.find_first_of("\r\n"));
  const std::size_t query = line.find('?');
  if (query != std::string::npos)
    line.erase(query);
  return line;
}

struct WorkCtx {
  ACE_HANDLE handle;
  IMongodbClient *db;
  std::string request;
};

// CORS headers for an allowed origin. An empty origin yields no headers — a
// request without a usable Origin needs none (only browsers send Origin).
// A specific origin (never "*") is required so credentialed requests work.
std::string cors_headers(const std::string &cors_origin) {
  if (cors_origin.empty()) return {};
  return "Access-Control-Allow-Origin: " + cors_origin +
         "\r\n"
         "Access-Control-Allow-Credentials: true\r\n";
}

std::string http_build_created(const std::string &corsOrigin) {
  std::string hdr = "HTTP/1.1 201 Created\r\n"
                    "Connection: keep-alive\r\n"
                    "Keep-Alive: timeout=5, max=100\r\n";
  hdr += cors_headers(corsOrigin);
  hdr += "Content-Length: 0\r\n"
         "\r\n";
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l response length:%zu status:%s\n"),
             hdr.length(), first_line(hdr).c_str()));
  return hdr;
}

std::string http_build_ok(std::string body, const std::string &contentType,
                          const std::string &cacheControl,
                          const std::string &corsOrigin) {
  std::string hdr = "HTTP/1.1 200 OK\r\n"
                    "Connection: keep-alive\r\n"
                    "Keep-Alive: timeout=5, max=100\r\n";
  hdr += cors_headers(corsOrigin);
  if (!body.empty()) {
    hdr += "Content-Length: " + std::to_string(body.length()) + "\r\n";
    hdr += "Content-Type: " + contentType + "\r\n";
  } else {
    hdr += "Content-Length: 0\r\n";
  }
  if (!cacheControl.empty()) {
    hdr += "Cache-Control: " + cacheControl + "\r\n";
  }
  hdr += "\r\n";
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l response length:%zu status:%s\n"),
             hdr.length() + body.length(), first_line(hdr).c_str()));
  return body.empty() ? hdr : hdr + std::move(body);
}

std::string http_build_error(std::string body, const std::string &status,
                             const std::string &corsOrigin) {
  std::string hdr = "HTTP/1.1 " + status +
                    " \r\n"
                    "Connection: keep-alive\r\n"
                    "Keep-Alive: timeout=5, max=100\r\n";
  hdr += cors_headers(corsOrigin);
  if (!body.empty()) {
    hdr += "Content-Length: " + std::to_string(body.length()) + "\r\n";
    hdr += "Content-Type: application/json\r\n";
    hdr += "\r\n";
    hdr += std::move(body);
  } else {
    hdr += "Content-Length: 0\r\n";
    hdr += "\r\n";
  }
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l response length:%zu status:%s\n"),
             hdr.length(), first_line(hdr).c_str()));
  return hdr;
}

// Replace string values at sensitive keys with "***" so debug logs of the
// request body don't leak plaintext credentials. Walks the JSON tree once;
// returns the original body if it's not parseable JSON (so non-JSON inputs
// still log as-is rather than disappearing).
std::string redact_for_log(const std::string &content) {
  static const std::vector<std::string> kSecretKeys = {
      "password", "accountPassword", "newPassword", "currentPassword",
      "passwordHash"};

  json body;
  try {
    body = json::parse(content);
  } catch (...) {
    return content;
  }

  std::function<void(json &)> walk = [&](json &node) {
    if (node.is_object()) {
      for (auto it = node.begin(); it != node.end(); ++it) {
        const bool secret = std::find(kSecretKeys.begin(), kSecretKeys.end(),
                                       it.key()) != kSecretKeys.end();
        if (secret && it.value().is_string())
          it.value() = "***";
        else
          walk(it.value());
      }
    } else if (node.is_array()) {
      for (auto &elem : node) walk(elem);
    }
  };
  walk(body);
  return body.dump();
}

std::int32_t http_send(ACE_HANDLE handle, const std::string &rsp) {
  if (rsp.empty())
    return 0;

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l response length:%zu\n"),
             rsp.length()));

  const std::int32_t total = static_cast<std::int32_t>(rsp.length());
  std::int32_t offset = 0;
  while (offset < total) {
    std::int32_t sent = ::send(handle, rsp.c_str() + offset, total - offset, 0);
    if (sent < 0) {
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l send failed errno:%d\n"),
                 errno));
      return -1;
    }
    offset += sent;
  }
  return 0;
}

} // namespace

/*

/  \    /  \___________   |  | __ ___________
\   \/\/   /  _ \_  __ \  |  |/ // __ \_  __ \
 \        (  <_> )  | \/  |    <\  ___/|  | \/
  \__/\  / \____/|__|     |__|_ \\___  >__|
       \/                      \/    \/

*/
/**
 * @brief This member function processes the DELETE for a given uri.
 *
 * @param in http request with MIME header
 * @param dbInst instance of mongodb driver
 * @return std::string
 */
bool MicroService::is_admin() const {
  return m_serviceCaller ||
         (m_authContext.valid && m_authContext.role == "Admin");
}

bool MicroService::is_staff() const {
  return is_admin() ||
         (m_authContext.valid && m_authContext.role == "Employee");
}

std::string MicroService::build_forbidden() {
  return build_responseERROR(
      "{\"status\":\"failure\",\"cause\":\"Not allowed\",\"error\":403}",
      "403 Forbidden");
}

namespace {

const ds::Collection kAccounts{"xpmile", "account"};

/// A request body as a record; empty when it is not a JSON object. Extended
/// JSON such as {"$date": ...} keeps its type.
std::optional<ds::Document> document_from_json(const std::string &text) {
  // bsoncxx would turn an array into an object with keys "0", "1", ...
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos || text[first] != '{')
    return std::nullopt;
  try {
    const auto bson = bsoncxx::from_json(text);
    const auto view = bson.view();
    return ds::mongo_decode({view.data(), view.data() + view.length()});
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

const ds::Collection kInventory{"xpmile", "inventory"};

const ds::Collection kShipments{"xpmile", "shipping"};

/// "a,b,c" as {"a", "b", "c"}.
ds::Array csv_values(const std::string &csv) {
  ds::Array out;
  std::size_t start = 0, end;
  while ((end = csv.find(',', start)) != std::string::npos) {
    out.emplace_back(csv.substr(start, end - start));
    start = end + 1;
  }
  out.emplace_back(csv.substr(start));
  return out;
}

/// Whether a caller-supplied name can be used as a collection.
bool usable_collection_name(const std::string &name) {
  return !name.empty() && name.find('$') == std::string::npos &&
         name.find('\0') == std::string::npos;
}

// Where a shipment names its account and the sender's own reference.
constexpr const char *kAccountNo = "shipment.senderInformation.accountNo";
constexpr const char *kSenderRefNo = "shipment.senderInformation.referenceNo";

/// A shipment's fields are text. Spreadsheet uploads send numbers in some of
/// them, so those become text before they are stored. @p value is a shipment,
/// part of one, or an update to one.
void numbers_to_text(json &value) {
  if (value.is_number()) {
    value = value.dump();
  } else if (value.is_structured()) {
    for (auto &member : value)
      numbers_to_text(member);
  }
}

/// @p record is a whole record: only what is under "shipment" is converted.
void shipment_text(json &record) {
  if (!record.is_object())
    return;
  for (auto &[key, value] : record.items())
    if (key == "shipment" || key.rfind("shipment.", 0) == 0)
      numbers_to_text(value);
}

ds::Filter account_filter(const std::string &code) {
  return ds::Filter{}.equals("loginCredentials.accountCode", code);
}

} // namespace

std::string MicroService::handle_DELETE(std::string &in,
                                        IMongodbClient &dbInst) {
  Http http(in);

  /* Action based on uri in get request */
  std::string uri(http.uri());
  std::string document("");

  if (!uri.compare("/api/v1/shipment/awblist")) {
    /** Delete Shipment. The values are compared as values: a filter built by
     * joining strings could be broken into one that matches everything. */
    const std::string awbNo = http.get_element("awbList");
    const std::string startDate = http.get_element("startDate");
    const std::string endDate = http.get_element("endDate");
    ds::Filter filter;
    if (awbNo.length()) {
      filter.one_of("shipmentNo", csv_values(awbNo));
    } else if (startDate.length() && endDate.length()) {
      filter.at_least("createdOn", startDate).at_most("createdOn", endDate);
    } else {
      std::string err("400 Bad Request");
      std::string err_message("{\"status\" : \"faiure\", \"cause\" : \"Invalid "
                              "AWB Bill No.\", \"error\" : 400}");
      return (build_responseERROR(err_message, err));
    }

    ds::IDataStore *store = data_store();
    if (!store)
      return database_error();
    const auto removed = store->remove(kShipments, filter);
    if (removed.status == ds::Status::Unavailable)
      return database_error();
    if (removed.ok())
      return build_responseOK("{\"status\": \"success\"}");
  } else if (!uri.compare("/api/v1/account/account")) {
    // Account deletion. Used by the on-prem Vaadin admin tool's "Delete"
    // action. Requires an accountCode query param so we never accidentally
    // wipe the whole collection if the caller's filter is empty.
    if (!is_admin())
      return build_forbidden();
    const std::string accCode = http.get_element("accountCode");
    if (accCode.empty()) {
      std::string err_msg = "{\"status\":\"failure\","
                            "\"cause\":\"Missing accountCode\","
                            "\"error\":400}";
      return build_responseERROR(err_msg, "400 Bad Request");
    }

    ds::IDataStore *store = data_store();
    if (!store)
      return database_error();
    const auto removed = store->remove(kAccounts, account_filter(accCode));
    if (removed.status == ds::Status::Unavailable)
      return database_error();

    if (removed.ok()) {
      return build_responseOK("{\"status\":\"success\"}");
    }
    std::string err_msg = "{\"status\":\"failure\","
                          "\"cause\":\"Account not found or delete failed\","
                          "\"error\":404}";
    return build_responseERROR(err_msg, "404 Not Found");
  }

  std::string err("400 Bad Request");
  std::string err_message("{\"status\" : \"faiure\", \"cause\" : \"Invalid AWB "
                          "Bill No.\", \"error\" : 400}");
  return (build_responseERROR(err_message, err));
}

std::string MicroService::database_error() {
  json err = {{"status", "failure"}, {"cause", "Database Error"}, {"error", 500}};
  return build_responseERROR(err.dump(), "500 Internal Server Error");
}

std::string MicroService::awb_prefix(const std::string &accountCode) {
  ds::IDataStore *store = data_store();
  if (store && !accountCode.empty()) {
    const auto account = store->find_one(kAccounts, account_filter(accountCode),
                                         {{"awbPrefix"}, {}});
    if (account.ok()) {
      const auto it = account.value.find("awbPrefix");
      if (it != account.value.end())
        if (const auto *p = std::get_if<std::string>(&it->second); p && !p->empty())
          return *p;
    }
  }
  return "AWB";
}

std::int32_t MicroService::process_request(ACE_HANDLE handle, std::string &req,
                                           IMongodbClient &dbInst) {
  Http http(req);
  m_requestOrigin = http.get_element("origin");

  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l METHOD:%s URI:%s\n"),
             http.method().c_str(), http.uri().c_str()));

  // In remote-DB mode, fail every /api/v1/* request fast with 503 when
  // the wsdbagent is disconnected. Without this, downstream handlers
  // call dbInst.get_document(...) which returns empty (wsdbproxy has
  // no agent to forward to), and the handlers map empty → 4xx
  // "Invalid Credentials" / "Account Not Found" — making the on-prem
  // UI's StatusService (which counts JSON 4xx as agentOk=true) show a
  // false-green AGENT/DB badge. Only gates /api/v1/* so static asset
  // routes (/webui/...) keep working when the agent is offline.
  //
  // Guard via the m_parent pointer directly because parent() (= *m_parent)
  // crashes when MicroService is constructed by the default ctor used in
  // unit tests.
  if (http.uri().rfind("/api/v1/", 0) == 0 && m_parent != nullptr &&
      m_parent->wsDbServer() != nullptr &&
      !m_parent->wsDbServer()->is_connected()) {
    std::string err = "{\"status\":\"failure\","
                      "\"cause\":\"wsdbagent not connected\","
                      "\"error\":503}";
    return http_send(handle, build_responseERROR(err, "503 Service Unavailable"));
  }

  // Session middleware — runs only after the 503 fast-path above, since the
  // session lookup needs the DB. m_parent is null in unit tests.
  if (m_parent != nullptr) {
    m_authContext = resolve_session(http.get_element("cookie"),
                                    m_parent->sessionManager());
  }

  // Refuse `..` before any route sees the path: the static-file branches
  // would follow it out of the web root.
  if (!sso::sso_path_is_safe(http.uri())) {
    return http_send(handle, build_responseERROR(
        "{\"status\":\"failure\",\"cause\":\"Invalid path\",\"error\":400}",
        "400 Bad Request"));
  }

  // Login enforcement. OPTIONS is exempt because preflights carry no cookie.
  const char *api_key = std::getenv("XPMILE_API_KEY");
  m_serviceCaller = sso::sso_api_key_ok(http.get_element("x-api-key"),
                                        api_key ? api_key : "");
  if (http.method() != "OPTIONS") {
    const bool authenticated = m_authContext.valid || m_serviceCaller;
    if (!sso::sso_authorize(http.uri(), authenticated)) {
      return http_send(handle, build_responseERROR(
          "{\"status\":\"failure\",\"cause\":\"Login required\",\"error\":401}",
          "401 Unauthorized"));
    }
  }

  std::string rsp;
  if (http.method() == "OPTIONS")
    rsp = handle_OPTIONS(req);
  else if (http.method() == "GET")
    rsp = handle_GET(req, dbInst);
  else if (http.method() == "POST")
    rsp = handle_POST(req, dbInst);
  else if (http.method() == "PUT")
    rsp = handle_PUT(req, dbInst);
  else if (http.method() == "DELETE")
    rsp = handle_DELETE(req, dbInst);
  else {
    ACE_DEBUG(
        (LM_DEBUG,
         ACE_TEXT("%D [Worker:%t] %M %N:%l unsupported METHOD:%s URI:%s\n"),
         http.method().c_str(), http.uri().c_str()));
    return 0;
  }

  return http_send(handle, rsp);
}

std::string MicroService::get_contentType(std::string ext) {
  std::string cntType("");
  /* get the extension now for content-type */
  if (!ext.compare("woff")) {
    cntType = "font/woff";
  } else if (!ext.compare("woff2")) {
    cntType = "font/woff2";
  } else if (!ext.compare("ttf")) {
    cntType = "font/ttf";
  } else if (!ext.compare("otf")) {
    cntType = "font/otf";
  } else if (!ext.compare("css")) {
    cntType = "text/css";
  } else if (!ext.compare("js")) {
    cntType = "text/javascript";
  } else if (!ext.compare("eot")) {
    cntType = "application/vnd.ms-fontobject";
  } else if (!ext.compare("html")) {
    cntType = "text/html";
  } else if (!ext.compare("svg")) {
    cntType = "image/svg+xml";
  } else if (!ext.compare("gif")) {
    cntType = "image/gif";
  } else if (!ext.compare("png")) {
    cntType = "image/png";
  } else if (!ext.compare("ico")) {
    cntType = "image/vnd.microsoft.icon";
  } else if (!ext.compare("jpg")) {
    cntType = "image/jpeg";
  } else if (!ext.compare("json")) {
    cntType = "application/json";
  } else {
    cntType = "text/html";
  }
  return (cntType);
}

std::string MicroService::get_cache_control(std::string fileName,
                                             std::string ext) {
  // index.html must never be cached — it's the Angular shell
  if (fileName.find("index.html") != std::string::npos) {
    return "no-cache";
  }

  // Angular content-hashed bundles: 1 year immutable
  if (!ext.compare("js") || !ext.compare("css")) {
    return "public, max-age=31536000, immutable";
  }

  // Fonts and images: 1 week
  if (!ext.compare("woff") || !ext.compare("woff2") ||
      !ext.compare("ttf") || !ext.compare("otf") ||
      !ext.compare("eot") || !ext.compare("svg") ||
      !ext.compare("png") || !ext.compare("jpg") ||
      !ext.compare("gif") || !ext.compare("ico")) {
    return "public, max-age=604800";
  }

  // Other static content: 1 day
  return "public, max-age=86400";
}

/**
 * @brief This member function is used to create document in a collection for a
 * given uri.
 *
 * @param in
 * @param dbInst
 * @return std::string
 */
std::string MicroService::handle_POST(std::string &in, IMongodbClient &dbInst) {
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());

  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l METHOD:%s URI:%s\n"),
             http.method().c_str(), http.uri().c_str()));

  if (!uri.compare(0, 12, "/api/v1/sso/")) {
    return (handle_sso(in, dbInst));

  } else if (!uri.compare(0, 12, "/api/v1/idp/")) {
    return (handle_idp(in, dbInst));

  } else if (!uri.compare(0, 16, "/api/v1/shipment")) {
    return data_store() ? handle_shipment_POST(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 14, "/api/v1/config")) {
    return (handle_config_POST(in, dbInst));

  } else if (!uri.compare(0, 15, "/api/v1/account")) {
    return data_store() ? handle_account_POST(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 17, "/api/v1/inventory")) {
    return data_store() ? handle_inventory_POST(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 16, "/api/v1/document")) {
    return data_store() ? handle_document_POST(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 13, "/api/v1/email")) {
    return (handle_email_POST(in, dbInst));

  } else {
    return (build_responseOK(std::string()));
  }
}

std::string MicroService::handle_config_POST(std::string &in,
                                             IMongodbClient &dbInst) {
  ACE_UNUSED_ARG(dbInst);
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());

  if (!uri.compare("/api/v1/config/db")) {
    std::string content = http.body();

    if (content.length()) {
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l http body length %d \n"),
                 content.length()));
      std::string ip_address;
      if (auto v = MongodbClient::from_json(content, "ip_address");
          auto *p = std::get_if<std::string>(&v))
        ip_address = *p;
      std::string port;
      if (auto v = MongodbClient::from_json(content, "port");
          auto *p = std::get_if<std::string>(&v))
        port = *p;
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l dbconfig ip:%s port:%u\n"),
                 ip_address.c_str(), std::stoul(port)));
      /* Apply this config if changed */
    }
  }

  return (std::string());
}

std::string MicroService::handle_shipment_POST(std::string &in,
                                               ds::IDataStore &store) {
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Request uri:%s\n"),
             http.uri().c_str()));

  if (!uri.compare("/api/v1/shipment/shipping")) {
    std::string content = http.body();
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [Worker:%t] %M %N:%l http request body length:%d\n"),
               content.length()));

    if (content.length()) {
      std::string awbno;
      try {
        auto doc = json::parse(content);
        shipment_text(doc);
        content = doc.dump();
        if (doc.contains("shipment")) {
          auto &shipment = doc["shipment"];
          if (shipment.value("isAutoGenerate", false)) {
            std::string prefix = "AWB";
            try {
              if (shipment.contains("senderInformation")) {
                auto accNo = shipment["senderInformation"].value("accountNo", std::string{});
                prefix = awb_prefix(accNo);
              }
            } catch (...) {}
            const auto number = store.next_number(prefix);
            if (!number.ok())
              return database_error();
            awbno = number.value;
            shipment["awbno"] = awbno;
            content = doc.dump();
          } else if (shipment.contains("awbno")) {
            awbno = shipment["awbno"].get<std::string>();
          }
        }
      } catch (...) {
      }

      const auto record = document_from_json(content);
      if (!record) {
        json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
        return build_responseERROR(err.dump(), "400 Bad Request");
      }
      const auto created = store.insert_one(kShipments, *record);
      if (created.ok()) {
        json rsp_json = {{"oid", created.value}, {"awbno", awbno}};
        return (build_responseOK(rsp_json.dump()));
      }
      if (created.status == ds::Status::Unavailable)
        return database_error();
      json err = {{"status", "failure"},
                  {"cause", "Shipment Creation Failed"},
                  {"error", 400}};
      return build_responseERROR(err.dump(), "400 Bad Request");
    }

  } else if (!uri.compare("/api/v1/shipment/bulk/shipping")) {
    std::string content = http.body();

    if (content.length()) {
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l http body length:%d \n"),
                 content.length()));

      // Generate AWBs for entries with isAutoGenerate, then collect all AWB
      // numbers so they can be returned to the caller.
      auto awb_numbers = json::array();
      try {
        auto body = json::parse(content);
        for (auto &item : body)
          shipment_text(item);
        content = body.dump();
        bool modified = false;
        for (auto &[key, doc] : body.items()) {
          if (!doc.contains("shipment")) continue;
          auto &shipment = doc["shipment"];
          std::string awbno;
          if (shipment.value("isAutoGenerate", false)) {
            std::string prefix = "AWB";
            try {
              if (shipment.contains("senderInformation")) {
                auto accNo = shipment["senderInformation"].value("accountNo", std::string{});
                prefix = awb_prefix(accNo);
              }
            } catch (...) {}
            const auto number = store.next_number(prefix);
            if (!number.ok())
              return database_error();
            awbno = number.value;
            shipment["awbno"] = awbno;
            modified = true;
          } else if (shipment.contains("awbno")) {
            awbno = shipment["awbno"].get<std::string>();
          }
          awb_numbers.push_back(awbno);
        }
        if (modified) content = body.dump();
      } catch (...) {
      }

      std::vector<ds::Document> records;
      const json list = json::parse(content, nullptr, false);
      if (list.is_array()) {
        for (const auto &element : list) {
          if (!element.is_object())
            continue;
          const auto record = document_from_json(element.dump());
          if (!record) {
            records.clear();
            break;
          }
          records.push_back(*record);
        }
      }
      std::size_t cnt = 0;
      if (!records.empty()) {
        const auto inserted = store.insert_many(kShipments, records);
        if (inserted.status == ds::Status::Unavailable)
          return database_error();
        if (inserted.ok())
          cnt = inserted.value;
      }

      if (cnt) {
        json rec = {{"createdShipments", cnt}, {"awbNumbers", awb_numbers}};
        return (build_responseOK(rec.dump()));
      } else {
        json err_message = {{"status", "failure"},
                            {"cause", "Bulk Shipment Creation Failed"},
                            {"error", 400}};
        return (build_responseERROR(err_message.dump(), "400 Bad Request"));
      }
    }

  } else if (!uri.compare("/api/v1/shipment/thirdparty/ajoul")) {
    // std::string
    // req("{\"Shipment\":{\"reference\":\"AB100\",\"pickup_date\":null,\"pickup_time\":null,\"product_type\":\"104\",\"product_price\":null,\"destination\":\"RUH\",\"origin\":\"RUH\",\"parcel_quantity\":\"2\",\"parcel_weight\":\"4\",\"payment_mode\":\"COD\",\"service_id\":\"2\",\"description\":\"Testing
    // Create Shipment From
    // API\",\"sku\":\"423423\",\"customer_lng\":null,\"customer_lat\":null,\"sender\":{\"name\":\"Alaa\",\"address\":\"Al
    // Haram street,
    // Giza\",\"zip_code\":null,\"phone\":\"01063396459\",\"email\":\"admin@quadratechsoft.com\"},\"receiver\":{\"name\":\"Alaa\",\"address\":\"AL
    // Malki,
    // Damascuss\",\"zip_code\":\"1234\",\"phone\":\"0941951819\",\"phone2\":\"09419518549\",\"email\":\"info@quadratechsoft.com\"}},\"TrackingNumber\":\"AR222188000614391\",\"printLable\":\"https:\/\/ajoul.com\/printlabelone\/AR222188000614391\"}");
    // std::string awbNo = dbInst.get_value(req, "TrackingNumber");
    // ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [worker:%t] %M %N:%l TrackingNumber %s
    // \n"), awbNo.c_str()));
    std::stringstream header("");
    // header = "Connection: close\r\n"
    //          "Cache-Control: no-cache\r\n";
    //  "Content-Type: multipart/form-data;
    //  boundary=----WebKitFormBoundary7MA4YWxkTrZu0gW\r\n";

    std::stringstream apiAuthorizeAjoul("");

    apiAuthorizeAjoul
        << "------WebKitFormBoundary7MA4YWxkTrZu0gW\r\n"
        << "Content-Disposition: form-data; name=\"client_secret\"\r\n\r\n"
        << "uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o\r\n"
        << "------WebKitFormBoundary7MA4YWxkTrZu0gW\r\n"
        << "Content-Disposition: form-data; name=\"client_id\"\r\n\r\n"
        << "34\r\n"
        << "------WebKitFormBoundary7MA4YWxkTrZu0gW\r\n"
        << "Content-Disposition: form-data; name=\"username\"\r\n\r\n"
        << "AKjHYuCAco\r\n"
        << "------WebKitFormBoundary7MA4YWxkTrZu0gW\r\n"
        << "Content-Disposition: form-data; name=\"password\"\r\n\r\n"
        << "uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o\r\n"
        << "------WebKitFormBoundary7MA4YWxkTrZu0gW--\r\n";
    /*
    apiAuthorizeAjoul <<
    "client_secret=uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o"
                      <<
    "&client_id=34&username=AKjHYuCAco&password=uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o\r\n";*/

    header << "Host: www.ajoul.com\r\n"
           << "Accept: application/json\r\n"
           << "User-Agent: Balaagh/1.0\r\n"
           << "Connection: keep-alive\r\n"
           << "Cache-Control: no-cache\r\n"
           << "Content-Type: application/x-www-form-urlencoded\r\n"
           << "Content-Type: multipart/form-data; "
              "boundary=----WebKitFormBoundary7MA4YWxkTrZu0gW\r\n"
           //<<  "Content-Length: " << apiAuthorizeAjoul.str().length()
           << "Content-Length: 0" << "\r\n";
    //<<  "Content-Type: multipart/form-data;
    // boundary=----WebKitFormBoundary7MA4YWxkTrZu0gW\r\n";

    // header << "\r\n";

    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [Worker:%t] %M %N:%l the header is\n%s\n"),
               header.str().c_str()));

    std::string apiURLAjoul = "https://ajoul.com/remote/api/v1/authorize";
    ACE_SSL_SOCK_Connector client;
    ACE_SSL_SOCK_Stream conn;
    ACE_INET_Addr connectAddr("ajoul.com:443");
    ACE_Time_Value to(2, 0);

    if (client.connect(conn, connectAddr, &to) < 0) {

      ACE_ERROR(
          (LM_ERROR,
           ACE_TEXT(
               "%D [Worker:%t] %M %N:%l connect to ajoul:443 is failed\n")));
      std::string err("400 Bad Request");
      std::string err_message(
          "{\"status\" : \"faiure\", \"cause\" : \"https://ajoul.com is not "
          "rechable\", \"errorCode\" : 400}");
      return (build_responseERROR(err_message, err));

    } else {

      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l Connect to "
                          "https://ajoul.com (%u) - %s is success\n"),
                 connectAddr.get_ip_address(), connectAddr.get_host_addr()));

      std::stringstream postReq("");
      postReq
          << "POST "
             "/remote/api/v1/"
             "authorize?client_secret=uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o&"
             "client_id=34&username=AKjHYuCAco&password="
             "uCo9GJv4BATqU0C8491tTBooqY4CMttyg8kQyu1o HTTP/1.1\r\n"
          << header.str() << "\r\n";
      //<< apiAuthorizeAjoul.str();

      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l the request is\n%s\n"),
                 postReq.str().c_str()));

      if (conn.send_n(postReq.str().c_str(), postReq.str().length()) < 0) {

        ACE_ERROR((
            LM_ERROR,
            ACE_TEXT("%D [Worker:%t] %M %N:%l send to ajoul:443 is failed\n")));
        std::string err("400 Bad Request");
        std::string err_message(
            "{\"status\" : \"faiure\", \"cause\" : \"https://ajoul.com is not "
            "responding\", \"errorCode\" : 400}");
        return (build_responseERROR(err_message, err));

      } else {

        ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [worker:%t] %M %N:%l Sent to "
                                      "https://ajoul.com is success\n")));

        std::array<std::uint8_t, 3048> authRsp;
        authRsp.fill(0);
        ssize_t len = conn.recv((void *)authRsp.data(), 3048, 0);

        if (len < 0) {
          ACE_ERROR(
              (LM_ERROR,
               ACE_TEXT(
                   "%D [Worker:%t] %M %N:%l recv from ajoul:443 is failed\n")));
          std::string err("400 Bad Request");
          std::string err_message(
              "{\"status\" : \"faiure\", \"cause\" : \"https://ajoul.com is "
              "not responding to Authorize req\", \"errorCode\" : 400}");
          return (build_responseERROR(err_message, err));

        } else {
          std::string rsp((char *)authRsp.data(), len);
          ACE_DEBUG((LM_DEBUG,
                     ACE_TEXT("%D [Worker:%t] %M %N:%l reply of %zu bytes\n"),
                     rsp.size()));
          Http http(rsp);
          std::string access_token =
              MongodbClient::get_access_token_for_ajoul(http.body());

          /* Now building request for creating shipment */
          std::stringstream shipmentCreate("");
          std::stringstream hdr("");

          shipmentCreate
              << "{" << "\"receiver\":{" << "\"name\":\"Alaa\","
              << "\"country_code\": \"SA\"," << "\"city_code\": \"RUH\","
              << "\"address\": \"AL Malki, Damascuss\","
              << "\"zip_code\": \"1234\"," << "\"phone\": \"0941951819\","
              << "\"phone2\": \"09419518549\","
              << "\"email\": \"info@quadratechsoft.com\"" << "},"
              << "\"sender\": {" << "\"name\": \"Alaa\","
              << "\"country_code\": \"SA\"," << "\"city_code\": \"RUH\","
              << "\"address\": \"Al Haram street, Giza\","
              << "\"phone\": \"01063396459\","
              << "\"email\": \"admin@quadratechsoft.com\"" << "},"
              << "\"reference\": \"AB100\"," << "\"pick_date\": \"2018-08-06\","
              << "\"pickup_time\": \"12:49\"," << "\"product_type\": \"104\","
              << "\"payment_mode\": \"COD\"," << "\"parcel_quantity\": \"2\","
              << "\"parcel_weight\": \"4\"," << "\"service_id\": \"2\","
              << "\"description\": \"Testing Create Shipment From API\","
              << "\"sku\": \"423423\"," << "\"weight_total\": \"20\","
              << "\"total_cod_amount\": 50.9" << "}";
          hdr << "Host: www.ajoul.com\r\n"
              << "Accept: application/json\r\n"
              << "User-Agent: Balaagh/1.0\r\n"
              << "Connection: keep-alive\r\n"
              << "Cache-Control: no-cache\r\n"
              << "Content-Type: application/json\r\n"
              << "Authorization: Bearer " << access_token << "\r\n"
              << "Content-Length: " << shipmentCreate.str().length()
              << "\r\n\r\n"
              << shipmentCreate.str();
          postReq.str("");
          postReq << "POST /remote/api/v1/shipment/create HTTP/1.1\r\n"
                  << hdr.str();
          if (conn.send_n(postReq.str().c_str(), postReq.str().length()) < 0) {

            ACE_ERROR(
                (LM_ERROR,
                 ACE_TEXT(
                     "%D [Worker:%t] %M %N:%l send to ajoul:443 is failed\n")));
            std::string err("400 Bad Request");
            std::string err_message(
                "{\"status\" : \"faiure\", \"cause\" : \"https://ajoul.com is "
                "not responding\", \"errorCode\" : 400}");
            return (build_responseERROR(err_message, err));

          } else {
            ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Sent to "
                                          "https://ajoul.com is success\n")));

            std::array<std::uint8_t, 3048> authRsp;
            authRsp.fill(0);
            ssize_t len = conn.recv((void *)authRsp.data(), 3048, 0);
            std::string rsp((char *)authRsp.data(), len);
            ACE_DEBUG((LM_DEBUG,
                     ACE_TEXT("%D [Worker:%t] %M %N:%l reply of %zu bytes\n"),
                     rsp.size()));
            Http http(rsp);
            std::string ref("");
            std::string awbNo =
                MongodbClient::get_tracking_no_for_ajoul(http.body(), ref);
            ACE_DEBUG((LM_DEBUG,
                       ACE_TEXT("%D [Worker:%t] %M %N:%l The Tracking Number "
                                "is - %s refNumber %s\n"),
                       awbNo.c_str(), ref.c_str()));
          }
          return (build_responseOK(http.body()));
        }
      }
    }
  }
  return (std::string());
}

std::string MicroService::handle_account_POST(std::string &in,
                                              ds::IDataStore &store) {
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Request uri:%s\n"),
             http.uri().c_str()));

  if (!uri.compare("/api/v1/account/login")) {
    return (handle_account_login_POST(in, store));

  } else if (!uri.compare("/api/v1/account/account")) {
    if (!is_admin())
      return build_forbidden();
    std::string content = http.body();
    // Body carries the new account's plaintext accountPassword — redact
    // before logging so credentials don't end up in dyno log streams.
    const std::string log_body = redact_for_log(content);
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [Worker:%t] %M %N:%l http request body length:%d "
                        "\n Request http_body:%s\n"),
               content.length(), log_body.c_str()));

    if (content.length()) {
        // Hash plain-text password if present before storing
        try {
          auto body = json::parse(content);
          if (body.contains("loginCredentials") && body["loginCredentials"].is_object()) {
            auto &lc = body["loginCredentials"];
            if (lc.contains("accountPassword") && lc["accountPassword"].is_string()) {
              std::string plain = lc["accountPassword"].get<std::string>();
              lc["passwordHash"] = MongodbClient::hash_password(plain);
              lc.erase("accountPassword");
              content = body.dump();
            }
          }
        } catch (...) {
          // If JSON parsing fails, store the raw body unchanged
        }

      const auto account = document_from_json(content);
      if (!account) {
        json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
        return build_responseERROR(err.dump(), "400 Bad Request");
      }
      const auto created = store.insert_one(kAccounts, *account);
      if (created.ok())
        return build_responseOK("{\"oid\" : \"" + created.value + "\"}");
      if (created.status == ds::Status::Unavailable)
        return database_error();
      json err = {{"status", "failure"},
                  {"cause", "Account Creation Failed"},
                  {"error", 400}};
      return build_responseERROR(err.dump(), "400 Bad Request");
    }
  }
  return (std::string());
}

std::string MicroService::handle_account_login_POST(std::string &in,
                                                     ds::IDataStore &store) {
  Http http(in);
  std::string content = http.body();

  if (content.empty()) {
    json err = {{"status", "failure"}, {"cause", "Missing credentials"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }

  std::string userId, password;
  try {
    auto body = json::parse(content);
    if (body.contains("userId") && body["userId"].is_string())
      userId = body["userId"].get<std::string>();
    if (body.contains("password") && body["password"].is_string())
      password = body["password"].get<std::string>();
  } catch (...) {
    json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }

  if (userId.empty() || password.empty()) {
    json err = {{"status", "failure"}, {"cause", "Missing userId or password"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }

  const auto found =
      store.find_one(kAccounts, account_filter(userId), {{}, {"_id"}});
  if (!found.ok() && found.status != ds::Status::NotFound)
    return database_error();
  const std::string record =
      found.ok() ? ds::mongo_json(found.value) : std::string();

  if (record.empty()) {
    json err = {{"status", "failure"}, {"cause", "Invalid Credentials"}, {"error", 401}};
    return build_responseERROR(err.dump(), "401 Unauthorized");
  }

  bool authenticated = false;
  bool unreadable = false;
  try {
    auto account = json::parse(record);
    auto &lc = account["loginCredentials"];
    if (lc.is_object() && lc.contains("passwordHash") &&
        lc["passwordHash"].is_string()) {
      // Pre-migration path: xpmile.account still carries the hash
      // nested under loginCredentials.passwordHash.
      authenticated = MongodbClient::verify_password(
          password, lc["passwordHash"].get<std::string>());
    } else {
      // Post-migration fallback (Phase K): the migration script
      // unsets loginCredentials.passwordHash from xpmile.account
      // and copies the hash to idp.account (top-level). Read it
      // back via the dbproto cross-DB get_document overload — one
      // wsdbagent round trip with req.db="idp", lands in
      // idp.account on the on-prem side.
      const auto moved = store.find_one(
          {"idp", "account"}, ds::Filter{}.equals("accountCode", userId),
          {{"passwordHash"}, {}});
      unreadable = !moved.ok() && moved.status != ds::Status::NotFound;
      if (moved.ok()) {
        const auto it = moved.value.find("passwordHash");
        if (it != moved.value.end())
          if (const auto *hash = std::get_if<std::string>(&it->second))
            authenticated = MongodbClient::verify_password(password, *hash);
      }
    }
  } catch (...) {}

  if (unreadable)
    return database_error();

  if (!authenticated) {
    json err = {{"status", "failure"}, {"cause", "Invalid Credentials"}, {"error", 401}};
    return build_responseERROR(err.dump(), "401 Unauthorized");
  }

  // Strip sensitive fields, mint a server-side session, set the cookie.
  try {
    auto account = json::parse(record);

    std::string role;
    if (account.contains("personalInfo") &&
        account["personalInfo"].is_object() &&
        account["personalInfo"].contains("role") &&
        account["personalInfo"]["role"].is_string()) {
      role = account["personalInfo"]["role"].get<std::string>();
    }

    if (account.contains("loginCredentials") && account["loginCredentials"].is_object()) {
      account["loginCredentials"].erase("passwordHash");
      account["loginCredentials"].erase("accountPassword");
    }

    // A local SessionManager is fine here: create_session only writes the
    // session document — it touches no shared cache state.
    sso::SystemClock clock;
    sso::SessionManager sm(store, clock);
    sso::NewSessionParams params;
    params.account_code = userId;
    params.role         = role;
    params.auth_method  = sso::AuthMethod::Password;
    const std::string sid = sm.create_session(params);
    if (sid.empty())
      throw std::runtime_error("session not stored");

    return attach_set_cookie(build_responseOK(account.dump()),
                             sso::build_session_cookie(sid));
  } catch (...) {
    json err = {{"status", "failure"}, {"cause", "Internal error"}, {"error", 500}};
    return build_responseERROR(err.dump(), "500 Internal Server Error");
  }
}

std::string MicroService::handle_inventory_POST(std::string &in,
                                                ds::IDataStore &store) {
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Request uri:%s\n"),
             http.uri().c_str()));

  if (!uri.compare("/api/v1/inventory")) {
    /* Creating sku for inventory */
    std::string content = http.body();

    if (content.length()) {
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l http body length:%d \n"),
                 content.length()));
      const auto item = document_from_json(content);
      if (!item) {
        json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
        return build_responseERROR(err.dump(), "400 Bad Request");
      }
      const auto created = store.insert_one(kInventory, *item);
      if (created.ok())
        return build_responseOK("{\"oid\" : \"" + created.value + "\"}");
      if (created.status == ds::Status::Unavailable)
        return database_error();
      json err = {{"status", "failure"},
                  {"cause", "Inventory Creation Failed"},
                  {"error", 400}};
      return build_responseERROR(err.dump(), "400 Bad Request");
    }
  }
  return (std::string());
}

std::string MicroService::handle_document_POST(std::string &in,
                                               ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/document")
    return {};

  const std::string content = http.body();
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l http body length %zu\n"),
             content.length()));
  const auto attachment = document_from_json(content);
  std::string company;
  if (attachment) {
    const json body = json::parse(content, nullptr, false);
    if (body.is_object() && body.contains("corporate") &&
        body["corporate"].is_string())
      company = body["corporate"].get<std::string>();
  }
  if (!attachment || (!company.empty() && !usable_collection_name(company))) {
    json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }

  const auto created = store.add_document(company, *attachment);
  if (created.ok())
    return build_responseOK("{\"oid\" : \"" + created.value + "\"}");
  if (created.status == ds::Status::Unavailable)
    return database_error();
  json err = {{"status", "failure"},
              {"cause", "attachment upload failed"},
              {"error", 400}};
  return build_responseERROR(err.dump(), "400 Bad Request");
}

std::string MicroService::handle_email_POST(std::string &in,
                                            IMongodbClient &dbInst) {
  ACE_UNUSED_ARG(dbInst);
  /* Check for Query string */
  Http http(in);
  /* Action based on uri in get request */
  std::string uri(http.uri());

  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Request uri:%s\n"),
             http.uri().c_str()));
  if (!uri.compare("/api/v1/email")) {
    /* Send e-mail with POST request */
    // {"subject": "", "to": [user-id@domain.com, user-id1@domain.com], "body":
    // ""}
    std::string json_body = http.body();
    std::vector<std::string> out_vec;
    std::vector<std::tuple<std::string, std::string>> out_list;
    std::string subj;
    std::string body;
    std::string from;
    std::string passwd;

    if (auto v = MongodbClient::from_json(json_body, "to");
        auto *p = std::get_if<JsonStrVec>(&v))
      out_vec = std::move(*p);
    if (auto v = MongodbClient::from_json(json_body, "subject");
        auto *p = std::get_if<std::string>(&v))
      subj = *p;
    if (auto v = MongodbClient::from_json(json_body, "emailbody");
        auto *p = std::get_if<std::string>(&v))
      body = *p;
    if (auto v = MongodbClient::from_json(json_body, "files");
        auto *p = std::get_if<JsonDocList>(&v))
      out_list = std::move(*p);
    if (auto v = MongodbClient::from_json(json_body, "from");
        auto *p = std::get_if<std::string>(&v))
      from = *p;
    if (auto v = MongodbClient::from_json(json_body, "passwd");
        auto *p = std::get_if<std::string>(&v))
      passwd = *p;

    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [Worker:%t] %M %N:%l email to %zu recipient(s)\n"),
               out_vec.size()));

    SMTP::Account::instance().to_email(out_vec);
    SMTP::Account::instance().email_subject(subj);
    SMTP::Account::instance().email_body(body);
    SMTP::Account::instance().from_email(from);
    SMTP::Account::instance().from_password(passwd);

    if (!out_list.empty()) {
      /* e-mail with attachment */
      SMTP::Account::instance().attachment(out_list);
    }

    SMTP::User email;
    email.startEmailTransaction();
    std::string rsp("{\"status\": \"success\"");
    return (build_responseOK(rsp));
  }
  return (std::string());
}

std::string MicroService::handle_GET(std::string &in, IMongodbClient &dbInst) {
  /* Check for Query string */
  Http http(in);

  /* Action based on uri in get request */
  std::string uri(http.uri());
  if (!uri.compare(0, 12, "/api/v1/sso/")) {
    return (handle_sso(in, dbInst));
  } else if (!uri.compare(0, 12, "/api/v1/idp/") ||
             uri == "/.well-known/openid-configuration") {
    return (handle_idp(in, dbInst));
  } else if (!uri.compare(0, 16, "/api/v1/shipment")) {
    return data_store() ? handle_shipment_GET(in, *data_store())
                        : database_error();
  } else if (!uri.compare(0, 17, "/api/v1/inventory")) {
    return data_store() ? handle_inventory_GET(in, *data_store())
                        : database_error();
  } else if (!uri.compare(0, 16, "/api/v1/document")) {
    return data_store() ? handle_document_GET(in, *data_store())
                        : database_error();
  } else if (!uri.compare(0, 15, "/api/v1/account")) {
    return data_store() ? handle_account_GET(in, *data_store())
                        : database_error();
  } else if (!uri.compare(0, 5, "/idp/")) {
    // IdP login portal — ui-idp dist, baked at /opt/xAPP/webgui/idp/.
    // Same shape as the /webui/ branch below: serve a literal file if
    // the URI has an extension (assets, JS, CSS), otherwise fall back
    // to index.html so the Angular router takes over the route. The
    // SPA was built with `--base-href /idp/`, so absolute asset URLs
    // (main.js, styles.css, favicon.ico) all start with /idp/ — they
    // route here cleanly.
    std::string newFile;
    std::string ext;
    std::size_t found = uri.find_last_of('.');
    if (found != std::string::npos) {
      ext     = uri.substr(found + 1);
      newFile = "../webgui/idp" + uri.substr(4);  // strip the "/idp" prefix
    } else {
      newFile = "../webgui/idp/index.html";
      ext     = "html";
    }
    std::ifstream ifs(newFile.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
      // Unknown path under /idp/ — fall back to index.html so any
      // Angular client-side route renders the SPA, not a 404.
      newFile = "../webgui/idp/index.html";
      ext     = "html";
      ifs.open(newFile.c_str(), std::ios::binary);
      if (!ifs.is_open()) {
        json err = {{"status", "failure"}, {"cause", newFile}, {"error", 404}};
        return build_responseERROR(err.dump(), "404 Not Found");
      }
    }
    std::stringstream _str("");
    _str << ifs.rdbuf();
    ifs.close();
    return (build_responseOK(_str.str(),
                              ext == "html" ? std::string{"text/html"}
                                            : get_contentType(ext),
                              get_cache_control(uri.substr(5), ext)));

  } else if ((!uri.compare(0, 7, "/webui/"))) {
    // ACE_DEBUG((LM_DEBUG,
    //            ACE_TEXT("%D [worker:%t] %M %N:%l frontend Request %s\n"),
    //            uri.c_str()));
    /* build the file name now */
    std::string fileName("");
    std::string ext("");

    std::size_t found = uri.find_last_of(".");
    if (found != std::string::npos) {
      ext = uri.substr((found + 1), (uri.length() - found));
      fileName = uri.substr(6, (uri.length() - 6));
      std::string newFile = "../webgui/webui/" + fileName;
      // ACE_DEBUG((LM_DEBUG,
      //            ACE_TEXT("%D [worker:%t] %M %N:%l newFile Name is %s The "
      //                     "extension is %s\n"),
      //            newFile.c_str(), ext.c_str()));
      /* Open the index.html file and send it to web browser. */
      std::ifstream ifs(newFile.c_str());
      std::stringstream _str("");

      if (!ifs.is_open()) {
        ACE_ERROR((LM_CRITICAL,
                   ACE_TEXT("%D [Worker:%t] %M %N:%l Unable to open file:%s\n"),
                   newFile.c_str()));
        json err = {{"status", "failure"}, {"cause", newFile}, {"error", 400}};
        return build_responseERROR(err.dump(), "400 Bad Request");
      }
      std::string cntType("");
      cntType = get_contentType(ext);

      _str << ifs.rdbuf();
      ifs.close();
      return (build_responseOK(_str.str(), cntType,
                               get_cache_control(fileName, ext)));
    } else {
      std::string newFile = "../webgui/webui/index.html";
      // ACE_DEBUG((LM_DEBUG,
      //            ACE_TEXT("%D [worker:%t] %M %N:%l newFile Name is %s \n"),
      //            newFile.c_str()));
      /* Open the index.html file and send it to web browser. */
      std::ifstream ifs(newFile.c_str(), std::ios::binary);
      std::stringstream _str("");
      std::string cntType("");

      if (!ifs.is_open()) {
        ACE_ERROR((LM_CRITICAL,
                   ACE_TEXT("%D [Worker:%t] %M %N:%l Unable to open fiel:%s\n"),
                   newFile.c_str()));
        json err = {{"status", "failure"}, {"cause", newFile}, {"error", 400}};
        return build_responseERROR(err.dump(), "400 Bad Request");
      }
      cntType = "text/html";
      _str << ifs.rdbuf();
      ifs.close();

      return (build_responseOK(_str.str(), cntType, "no-cache"));
    }
  } else if (!uri.compare(0, 8, "/assets/")) {
    std::string ext;
    std::size_t found = uri.find_last_of(".");
    if (found != std::string::npos) {
      ext = uri.substr(found + 1);
      std::string newFile = "../webgui/webui" + uri;
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [Worker:%t] %M %N:%l newFile Name is %s The "
                          "extension is %s\n"),
                 newFile.c_str(), ext.c_str()));
      std::ifstream ifs(newFile.c_str(), std::ios::binary);
      std::stringstream _str;
      if (ifs.is_open()) {
        ACE_DEBUG((LM_DEBUG,
                   ACE_TEXT("%D [Worker:%t] %M %N:%l Request file %s - open "
                            "successfully.\n"),
                   uri.c_str()));
        _str << ifs.rdbuf();
        return (build_responseOK(_str.str(), get_contentType(ext),
                                 get_cache_control(uri, ext)));
      }
    }
  } else if (!uri.compare(0, 1, "/")) {
    // Catch-all SPA shell. Which SPA depends on the dyno's posture:
    // when IDP_ISSUER is set this is the idp dyno (serve ui-idp's
    // index.html so visitors land on /idp/login via the SPA's `**`
    // route), otherwise it's the marvel dyno (serve the marvel SPA).
    // Same posture switch as handle_idp(): one env var decides which
    // app this binary is "being" right now.
    const char *idp_env = std::getenv("IDP_ISSUER");
    const std::string newFile = (idp_env && *idp_env)
                                    ? "../webgui/idp/index.html"
                                    : "../webgui/webui/index.html";
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [Worker:%t] %M %N:%l newFile Name is %s \n"),
               newFile.c_str()));
    std::ifstream ifs(newFile.c_str(), std::ios::binary);
    std::stringstream _str;
    if (!ifs.is_open()) {
      ACE_ERROR(
          (LM_CRITICAL,
           ACE_TEXT("%D [Worker:%t] %M %N:%l Unable to open the file:%s\n"),
           newFile.c_str()));
      json err = {{"status", "failure"}, {"cause", newFile}, {"error", 400}};
      return build_responseERROR(err.dump(), "400 Bad Request");
    }
    _str << ifs.rdbuf();
    return (build_responseOK(_str.str(), "text/html", "no-cache"));
  }

  return (build_responseOK(std::string()));
}

std::string MicroService::handle_shipment_GET(std::string &in,
                                              ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/shipment/shipping")
    return {};

  // Query the collection and return the appropriate HTTP response
  auto fetch_and_respond = [&](const ds::Filter &filter,
                               const std::string &cause) {
    const auto found = store.find_many(kShipments, filter, {{}, {"_id"}});
    if (!found.ok())
      return database_error();
    if (!found.value.empty()) {
      std::string list("[");
      for (const auto &record : found.value)
        list += ds::mongo_json(record) + ",";
      list.back() = ']';
      return build_responseOK(list);
    }
    json err = {{"status", "failure"}, {"cause", cause}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  };

  const auto awbNo = http.get_element("awbNo");
  const auto altRefNo = http.get_element("altRefNo");
  const auto senderRefNo = http.get_element("senderRefNo");
  const auto accountCode = http.get_element("accountCode");
  const auto fromDate = http.get_element("fromDate");
  const auto toDate = http.get_element("toDate");
  const auto country = http.get_element("country");

  // Records whose @p field is one of the listed values, for one account if given.
  auto by_reference = [&](const char *field, const std::string &csv) {
    ds::Filter filter;
    filter.one_of(field, csv_values(csv));
    if (!accountCode.empty())
      filter.equals(kAccountNo, accountCode);
    return filter;
  };

  if (!awbNo.empty())
    return fetch_and_respond(by_reference("shipment.awbno", awbNo),
                             "Invalid AWB Bill No.");

  if (!altRefNo.empty())
    return fetch_and_respond(by_reference("shipment.altRefNo", altRefNo),
                             "Invalid ALT REF No.");

  if (!senderRefNo.empty())
    return fetch_and_respond(by_reference(kSenderRefNo, senderRefNo),
                             "Invalid Sender REF No.");

  if (!fromDate.empty() && !toDate.empty()) {
    ds::Filter filter;
    filter.at_least("shipment.shipmentInformation.createdOn", fromDate)
        .at_most("shipment.shipmentInformation.createdOn", toDate);
    if (!accountCode.empty())
      filter.one_of(kAccountNo, csv_values(accountCode));
    if (!country.empty())
      filter.equals("shipment.receiverInformation.country", country);
    return fetch_and_respond(filter, "Invalid input for detailed report.");
  }

  return {};
}

std::string MicroService::handle_account_GET(std::string &in,
                                             ds::IDataStore &store) {
  Http http(in);
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Request uri:%s\n"),
             http.uri().c_str()));

  if (http.uri() != "/api/v1/account/account")
    return {};

  // Password fields never leave the server.
  const ds::Fields fields{{},
                          {"_id", "loginCredentials.passwordHash",
                           "loginCredentials.accountPassword"}};

  // Fetch a single account; return OK on hit, ERROR with given status on miss
  auto fetch_one = [&](const ds::Filter &filter, const std::string &http_err,
                       const json &err_body) {
    const auto account = store.find_one(kAccounts, filter, fields);
    if (account.ok())
      return build_responseOK(ds::mongo_json(account.value));
    // Invalid: the database cannot hold what was searched for, as with an old
    // plain-text password on PostgreSQL.
    if (account.status != ds::Status::NotFound &&
        account.status != ds::Status::Invalid)
      return database_error();
    return build_responseERROR(err_body.dump(), http_err);
  };

  const auto userId = http.get_element("userId");
  const auto pwd = http.get_element("password");
  const auto accCode = http.get_element("accountCode");

  // Anyone who is not staff may read their own record only.
  if (!is_staff()) {
    const auto &target = (!userId.empty() && !pwd.empty()) ? userId : accCode;
    if (!m_authContext.valid || target.empty() ||
        target != m_authContext.account_code)
      return build_forbidden();
  }

  if (!userId.empty() && !pwd.empty()) {
    json err = {{"status", "failure"},
                {"cause", "Invalid Credentials"},
                {"error", 404}};
    return fetch_one(account_filter(userId).equals(
                         "loginCredentials.accountPassword", pwd),
                     "400 Bad Request", err);
  }

  if (!accCode.empty()) {
    json err = {{"status", "failure"},
                {"cause", "Invalid Account Code"},
                {"error", 400}};
    return fetch_one(account_filter(accCode), "400 Bad Request", err);
  }

  // No filter: return the full account list
  const auto accounts = store.find_many(kAccounts, ds::Filter::all(), fields);
  if (!accounts.ok())
    return database_error();
  if (accounts.value.empty()) {
    json err = {{"status", "failure"},
                {"cause", "There's no customer record"},
                {"error", 404}};
    return build_responseERROR(err.dump(), "404 Not Found");
  }
  // Not logged: it is every customer's personal data.
  std::string list("[");
  for (const auto &account : accounts.value)
    list += ds::mongo_json(account) + ",";
  list.back() = ']';
  return build_responseOK(list);
}

std::string MicroService::handle_inventory_GET(std::string &in,
                                               ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/inventory")
    return {};

  const auto sku = http.get_element("sku");
  const auto accCode = http.get_element("accountCode");

  // Filter on whichever params are present; none fetches all.
  ds::Filter filter = sku.empty() && accCode.empty() ? ds::Filter::all()
                                                     : ds::Filter{};
  if (!accCode.empty())
    filter.equals("accountCode", accCode);
  if (!sku.empty())
    filter.equals("sku", sku);

  const auto items = store.find_many(kInventory, filter, {{}, {"_id"}});
  if (!items.ok())
    return database_error();

  if (!items.value.empty()) {
    std::string list("[");
    for (const auto &item : items.value)
      list += ds::mongo_json(item) + ",";
    list.back() = ']';
    return build_responseOK(list);
  }

  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l No Record found\n")));
  json err = {{"status", "failure"},
              {"cause", "There's no Inventory Record"},
              {"error", 404}};
  return build_responseERROR(err.dump(), "404 Not Found");
}

std::string MicroService::handle_email_GET(std::string &in,
                                           IMongodbClient &dbInst) {
  ACE_UNUSED_ARG(in);
  ACE_UNUSED_ARG(dbInst);
  return {};
}

std::string MicroService::handle_document_GET(std::string &in,
                                              ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/document")
    return {};

  const auto corporate = http.get_element("corporate");
  const auto userId = http.get_element("userId");
  const auto fileName = http.get_element("file");

  ds::Filter filter;
  filter.equals("corporate", corporate);
  if (!userId.empty())
    filter.equals("userId", userId).equals("file", fileName);

  if (usable_collection_name(corporate)) {
    const auto found = store.find_documents(corporate, filter);
    if (!found.ok())
      return database_error();
    if (!found.value.empty()) {
      std::string list("[");
      for (const auto &item : found.value)
        list += ds::mongo_json(item) + ",";
      list.back() = ']';
      return build_responseOK(list);
    }
  }
  json err = {
      {"status", "failure"}, {"cause", "Document not found"}, {"error", 404}};
  return build_responseERROR(err.dump(), "404 Not Found");
}

std::string MicroService::handle_config_GET(std::string &in,
                                            IMongodbClient &dbInst) {
  ACE_UNUSED_ARG(in);
  ACE_UNUSED_ARG(dbInst);
  return {};
}

/**
 * @brief this member function is used to Update the collection for a given uri.
 *
 * @param in
 * @param dbInst
 * @return std::string
 */
std::string MicroService::handle_PUT(std::string &in, IMongodbClient &dbInst) {
  /* Check for Query string */
  Http http(in);

  /* Action based on uri in get request */
  std::string uri(http.uri());

  if (!uri.compare(0, 16, "/api/v1/shipment")) {
    return data_store() ? handle_shipment_PUT(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 17, "/api/v1/inventory")) {
    return data_store() ? handle_inventory_PUT(in, *data_store())
                        : database_error();

  } else if (!uri.compare(0, 15, "/api/v1/account")) {
    return data_store() ? handle_account_PUT(in, *data_store())
                        : database_error();

  } else {
    std::string err("400 Bad Request");
    std::string err_message("{\"status\" : \"faiure\", \"cause\" : \"Shipment "
                            "Updated Failed\", \"error\" : 400}");
    return (build_responseERROR(err_message, err));
  }
}

std::string MicroService::handle_shipment_PUT(std::string &in,
                                              ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/shipment/shipping")
    return {};

  const auto content = http.body();
  const auto awbNo = http.get_element("shipmentNo");
  const auto accCode = http.get_element("accountCode");
  const auto isSingleShipment = http.get_element("isSingleShipment");

  // Without isSingleShipment the body is one activity, all of it text.
  std::string text = content;
  if (json parsed = json::parse(content, nullptr, false); parsed.is_object()) {
    if (!isSingleShipment.empty())
      shipment_text(parsed);
    else
      numbers_to_text(parsed);
    text = parsed.dump();
  }
  const auto body = document_from_json(text);
  if (!body) {
    json err = {{"status", "failure"}, {"cause", "Invalid JSON"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }

  // A delivered shipment is never changed again.
  ds::Filter filter;
  ds::Change change;
  if (!isSingleShipment.empty()) {
    // Single-awb: exact match on awbno, set the fields of the body
    filter.equals("shipment.awbno", awbNo);
    for (const auto &[field, value] : *body)
      change.set(field, value);
  } else {
    // Multi-awb: csv list, append the body to each activity history
    filter.one_of("shipment.awbno", csv_values(awbNo));
    change.append("shipment.shipmentInformation.activity", *body);
  }
  filter.not_equal("shipment.shipmentInformation.activity.event",
                   "Proof of Delivery");
  if (!accCode.empty())
    filter.equals(kAccountNo, accCode);

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l shipment update:%s\n"),
             awbNo.c_str()));
  const auto updated = store.update(kShipments, filter, change);
  if (updated.ok() && updated.value > 0)
    return build_responseOK(json{{"status", "success"}}.dump());
  if (updated.status == ds::Status::Unavailable)
    return database_error();
  json err = {{"status", "failure"},
              {"cause", "Shipment Update Failed"},
              {"error", 400}};
  return build_responseERROR(err.dump(), "400 Bad Request");
}

std::string MicroService::handle_inventory_PUT(std::string &in,
                                               ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/inventory")
    return {};

  const auto sku = http.get_element("sku");
  const auto qty = http.get_element("qty");
  const auto acc = http.get_element("accountCode");
  const auto isUpdate = http.get_element("isUpdate");

  // An empty filter would change every item.
  if (sku.empty() && acc.empty()) {
    json err = {{"status", "failure"},
                {"cause", "Missing sku or accountCode"},
                {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }
  ds::Filter filter;
  if (!sku.empty())
    filter.equals("sku", sku);
  if (!acc.empty())
    filter.equals("accountCode", acc);

  std::int32_t count = 0;
  const char *end = qty.data() + qty.size();
  const auto parsed = std::from_chars(qty.data(), end, count);
  if (parsed.ec != std::errc() || parsed.ptr != end) {
    json err = {{"status", "failure"}, {"cause", "Invalid qty"}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  }
  const std::int64_t delta =
      isUpdate.empty() ? -std::int64_t{count} : std::int64_t{count};

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l inventory sku:%s account:%s\n"),
             sku.c_str(), acc.c_str()));
  const auto updated =
      store.update(kInventory, filter, ds::Change{}.increment("qty", delta));
  if (updated.ok() && updated.value > 0)
    return build_responseOK(json{{"status", "success"}}.dump());
  if (updated.status == ds::Status::Unavailable)
    return database_error();

  json err = {{"status", "failure"},
              {"cause", "Inventory Update Failed"},
              {"error", 400}};
  return build_responseERROR(err.dump(), "400 Bad Request");
}

std::string MicroService::handle_account_PUT(std::string &in,
                                             ds::IDataStore &store) {
  Http http(in);
  if (http.uri() != "/api/v1/account/account")
    return {};

  auto bad_request = [this](const char *cause) {
    json err = {{"status", "failure"}, {"cause", cause}, {"error", 400}};
    return build_responseERROR(err.dump(), "400 Bad Request");
  };

  // Without it the filter would be empty and match every account.
  const auto accCode = http.get_element("userId");
  if (accCode.empty())
    return bad_request("Missing userId");

  const bool admin = is_admin();
  if (!admin &&
      (!m_authContext.valid || accCode != m_authContext.account_code))
    return build_forbidden();

  const json body = json::parse(http.body(), nullptr, false);
  if (!body.is_object())
    return bad_request("Invalid JSON");

  // Dotted paths, so that $set changes single fields: setting a whole section
  // would drop whatever the request leaves out, such as the password hash.
  json set = json::object();
  for (const auto &[key, value] : body.items()) {
    if (value.is_object() && (key == "loginCredentials" ||
                              key == "personalInfo" || key == "customerInfo")) {
      for (const auto &[sub, subValue] : value.items())
        set[key + "." + sub] = subValue;
    } else {
      set[key] = value;
    }
  }

  // A blank password field means "leave it as it is".
  const std::string password_key("loginCredentials.accountPassword");
  if (set.contains(password_key) &&
      (set[password_key].is_null() || set[password_key] == ""))
    set.erase(password_key);

  if (!admin) {
    // Restating one's own account code is harmless.
    const std::string code_key("loginCredentials.accountCode");
    if (set.contains(code_key) && set[code_key] == accCode)
      set.erase(code_key);

    // Own password and contact details only. Not role, and not email, which
    // SSO uses to match a sign-in to an account.
    static const std::set<std::string> self_service = {
        password_key,           "personalInfo.name",
        "personalInfo.contact", "personalInfo.address",
        "personalInfo.city",    "personalInfo.state",
        "personalInfo.country", "personalInfo.postalCode",
        "personalInfo.photoBase64"};
    for (const auto &[key, value] : set.items()) {
      if (!self_service.count(key) || !value.is_string())
        return build_forbidden();
    }
  }

  if (set.contains(password_key)) {
    if (!set[password_key].is_string())
      return bad_request("Invalid password");
    set["loginCredentials.passwordHash"] =
        MongodbClient::hash_password(set[password_key].get<std::string>());
    set.erase(password_key);
  }

  if (set.empty())
    return bad_request("Nothing to update");

  const auto values = document_from_json(set.dump());
  if (!values)
    return bad_request("Invalid JSON");
  ds::Change change;
  for (const auto &[field, value] : *values)
    change.set(field, value);

  // The values may hold a password hash, so only the account is logged.
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l account update:%s\n"),
             accCode.c_str()));
  const auto updated = store.update(kAccounts, account_filter(accCode), change);
  if (updated.ok() && updated.value > 0)
    return build_responseOK(json{{"status", "success"}}.dump());
  if (updated.status == ds::Status::Unavailable)
    return database_error();

  json err = {{"status", "failure"},
              {"cause", "Account Update Failed"},
              {"error", 400}};
  return build_responseERROR(err.dump(), "400 Bad Request");
}

std::string MicroService::handle_OPTIONS(std::string &in) {
  ACE_UNUSED_ARG(in);
  std::string http_header;
  http_header = "HTTP/1.1 200 OK\r\n";
  http_header +=
      "Access-Control-Allow-Methods: GET, POST, OPTIONS, PUT, DELETE\r\n";
  http_header +=
      "Access-Control-Allow-Headers: DNT, User-Agent, X-Requested-With, "
      "If-Modified-Since, Cache-Control, Content-Type, Range\r\n";
  http_header += "Access-Control-Max-Age: 1728000\r\n";
  http_header +=
      cors_headers(cors_allowed_origin(m_requestOrigin, m_corsAllowList));
  http_header += "Content-Type: text/plain; charset=utf-8\r\n";
  http_header += "Content-Length: 0\r\n";
  http_header += "\r\n\r\n";
  // ACE_Message_Block* rsp = nullptr;

  // ACE_NEW_RETURN(rsp, ACE_Message_Block(512), nullptr);

  // std::memcpy(rsp->wr_ptr(), http_header.c_str(), http_header.length());
  // rsp->wr_ptr(http_header.length());

  // ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [worker:%t] %M %N:%l respone length %d
  // response %s \n"), http_header.length(), http_header.c_str()));
  return (http_header);
}

std::string MicroService::cors_allowed_origin(
    const std::string &request_origin,
    const std::vector<std::string> &allow_list) {
  if (request_origin.empty()) return {};
  // The Angular dev server is always permitted — a browser at localhost is
  // the developer's own machine, not an attacker-controlled origin.
  if (request_origin == "http://localhost:4200") return request_origin;
  if (std::find(allow_list.begin(), allow_list.end(), request_origin) !=
      allow_list.end())
    return request_origin;
  return {};
}

std::string MicroService::build_responseCreated() {
  return http_build_created(
      cors_allowed_origin(m_requestOrigin, m_corsAllowList));
}

std::string MicroService::build_responseOK(std::string httpBody,
                                           std::string contentType) {
  return http_build_ok(std::move(httpBody), contentType, "",
                       cors_allowed_origin(m_requestOrigin, m_corsAllowList));
}

std::string MicroService::build_responseOK(std::string httpBody,
                                           std::string contentType,
                                           const std::string &cacheControl) {
  return http_build_ok(std::move(httpBody), contentType, cacheControl,
                       cors_allowed_origin(m_requestOrigin, m_corsAllowList));
}

std::string MicroService::build_responseERROR(std::string httpBody,
                                              std::string error) {
  return http_build_error(std::move(httpBody), error,
                          cors_allowed_origin(m_requestOrigin, m_corsAllowList));
}

std::string MicroService::build_redirect(const std::string &location) {
  std::string hdr = "HTTP/1.1 302 Found\r\n"
                    "Connection: keep-alive\r\n"
                    "Keep-Alive: timeout=5, max=100\r\n";
  hdr += cors_headers(cors_allowed_origin(m_requestOrigin, m_corsAllowList));
  hdr += "Location: " + location + "\r\n";
  hdr += "Content-Length: 0\r\n";
  hdr += "\r\n";
  return hdr;
}

std::string MicroService::attach_set_cookie(const std::string &response,
                                            const std::string &cookie) {
  const std::size_t hdr_end = response.find("\r\n\r\n");
  if (hdr_end == std::string::npos) return response;  // malformed — leave as-is
  return response.substr(0, hdr_end) + "\r\nSet-Cookie: " + cookie +
         response.substr(hdr_end);
}

ds::IDataStore *MicroService::data_store() {
  return m_parent ? &m_parent->dataStore() : m_testStore;
}

sso::AuthContext MicroService::resolve_session(const std::string &cookie_header,
                                               sso::SessionManager &sm) {
  const std::string sid = sso::parse_session_cookie(cookie_header);
  if (sid.empty()) return {};  // no session cookie → unauthenticated
  return sm.lookup(sid);
}

namespace {

// Percent-decode an application/x-www-form-urlencoded token ('+' is a space).
std::string sso_url_decode(const std::string &s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      const int hi = hex(s[i + 1]);
      const int lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += static_cast<char>(hi * 16 + lo);
        i += 2;
        continue;
      }
      out += s[i];
    } else if (s[i] == '+') {
      out += ' ';
    } else {
      out += s[i];
    }
  }
  return out;
}

// Extract one field from an application/x-www-form-urlencoded body.
std::string sso_form_field(const std::string &body, const std::string &key) {
  std::size_t pos = 0;
  while (pos < body.size()) {
    const std::size_t amp = body.find('&', pos);
    const std::string pair = body.substr(
        pos, amp == std::string::npos ? std::string::npos : amp - pos);
    const std::size_t eq = pair.find('=');
    if (eq != std::string::npos && pair.substr(0, eq) == key)
      return sso_url_decode(pair.substr(eq + 1));
    if (amp == std::string::npos) break;
    pos = amp + 1;
  }
  return {};
}

} // namespace

// ── SSO endpoints (/api/v1/sso/*) ──────────────────────────────────────────────
// Thin adapter: parse the request, dispatch to the transport-agnostic logic in
// sso_endpoints.hpp, then render the SsoHttpResult onto the wire. See
// docs/design/sso/sso-design.md §8.
std::string MicroService::handle_sso(std::string &in, IMongodbClient &dbInst) {
  Http http(in);
  const std::string uri(http.uri());
  const std::string method(http.method());

  // handle_sso is only reachable from the live server; m_parent is null only
  // in unit tests, which exercise the sso_endpoints logic directly instead.
  if (m_parent == nullptr) {
    json err = {{"status", "failure"},
                {"cause", "SSO unavailable"},
                {"error", 500}};
    return build_responseERROR(err.dump(), "500 Internal Server Error");
  }
  WebServer &srv = *m_parent;

  sso::SsoHttpResult res;
  bool routed = true;

  if (method == "GET" && uri == "/api/v1/sso/providers") {
    res = sso::sso_list_providers(srv.ssoConfig());

  } else if (method == "GET" && uri == "/api/v1/sso/login") {
    std::string return_to = http.get_element("return_to");
    if (return_to.empty()) return_to = "/";
    // Hold the shared_ptr for the whole call — a concurrent hot-reload may
    // drop the provider from the registry mid-request.
    const std::shared_ptr<sso::IIdentityProvider> provider =
        srv.ssoProvider(http.get_element("provider"));
    res = sso::sso_begin_login(provider.get(), return_to);

  } else if (method == "GET" &&
             !uri.compare(0, 21, "/api/v1/sso/callback/")) {
    const std::string pid(uri.substr(21));
    const std::shared_ptr<sso::IIdentityProvider> provider =
        srv.ssoProvider(pid);
    const sso::SsoConfig cfg = srv.ssoConfig();
    const sso::ProviderConfig *pc = nullptr;
    for (const sso::ProviderConfig &c : cfg.providers)
      if (c.id == pid) { pc = &c; break; }
    res = sso::sso_complete_callback(provider.get(), pc,
                                     http.get_element("code"),
                                     http.get_element("state"), srv.dataStore(),
                                     srv.sessionManager());

  } else if (method == "POST" &&
             !uri.compare(0, 21, "/api/v1/sso/callback/")) {
    // SAML HTTP-POST binding: the IdP posts SAMLResponse + RelayState as an
    // application/x-www-form-urlencoded body to the ACS URL.
    const std::string pid(uri.substr(21));
    const std::shared_ptr<sso::IIdentityProvider> provider =
        srv.ssoProvider(pid);
    const sso::SsoConfig cfg = srv.ssoConfig();
    const sso::ProviderConfig *pc = nullptr;
    for (const sso::ProviderConfig &c : cfg.providers)
      if (c.id == pid) { pc = &c; break; }
    const std::string body = http.body();
    res = sso::sso_complete_callback(provider.get(), pc,
                                     sso_form_field(body, "SAMLResponse"),
                                     sso_form_field(body, "RelayState"),
                                     srv.dataStore(), srv.sessionManager());

  } else if (method == "GET" && uri == "/api/v1/sso/session") {
    res = sso::sso_session_info(http.get_element("cookie"),
                                srv.sessionManager());

  } else if (method == "POST" && uri == "/api/v1/sso/logout") {
    res = sso::sso_logout(http.get_element("cookie"), srv.sessionManager());

  } else {
    routed = false;
  }

  if (!routed) {
    json err = {{"status", "failure"},
                {"cause", "Not Found"},
                {"error", 404}};
    return build_responseERROR(err.dump(), "404 Not Found");
  }

  std::string rsp;
  switch (res.status) {
  case 302:
    rsp = build_redirect(res.location);
    break;
  case 400:
    rsp = build_responseERROR(res.body, "400 Bad Request");
    break;
  case 401:
    rsp = build_responseERROR(res.body, "401 Unauthorized");
    break;
  default:
    rsp = build_responseOK(res.body, res.content_type);
    break;
  }
  if (!res.set_cookie.empty())
    rsp = attach_set_cookie(rsp, res.set_cookie);
  return rsp;
}

// ── In-house IdP endpoints ─────────────────────────────────────────────────────
// Adapter for /.well-known/openid-configuration + /api/v1/idp/*. Same shape as
// handle_sso: parse, dispatch to the transport-agnostic handlers in
// modules/module/inhouseidp/inc/idp_*.hpp, render the SsoHttpResult onto the
// wire. Reused SsoHttpResult intentionally — the contract is identical and the
// renderer below works for both modules.
//
// This slice wires only the deterministic read-only routes (discovery + JWKS).
// The routes that need a JWT signer (token), a password verifier (login), or
// an email + password hasher (password reset) return 501 until Phase H wires
// them; the routing exists so the next slice is a 5-line edit per route.
std::string MicroService::handle_idp(std::string &in, IMongodbClient &dbInst) {
  Http http(in);
  const std::string uri(http.uri());
  const std::string method(http.method());

  // The IdP issuer is read from the IDP_ISSUER env var on every request — no
  // WebServer state is involved, which lets the same uniservice binary serve
  // both the marvel routes (IDP_ISSUER unset) and the idp routes (set to
  // e.g. "https://idp-63c97365e6ef.herokuapp.com"). When unset every IdP
  // route returns 503 — making the binary's posture toward IdP traffic a
  // pure deploy-time decision.
  const char *issuer_env = std::getenv("IDP_ISSUER");
  if (!issuer_env || !*issuer_env) {
    json err = {{"status", "failure"},
                {"cause", "IdP not enabled on this dyno (set IDP_ISSUER)"},
                {"error", 503}};
    return build_responseERROR(err.dump(), "503 Service Unavailable");
  }
  const std::string issuer(issuer_env);

  sso::SsoHttpResult res;
  bool routed = true;

  if (method == "GET" &&
      (uri == "/.well-known/openid-configuration" ||
       uri == "/api/v1/idp/.well-known/openid-configuration")) {
    // OIDC discovery URL is `<issuer>/.well-known/openid-configuration`
    // (path-concatenated per OIDC core §4 / RFC 8414). Our issuer has a
    // path: `https://idp-…/api/v1/idp` — so the spec-correct discovery
    // URL is `https://idp-…/api/v1/idp/.well-known/openid-configuration`.
    // Marvel's `sso::fetch_discovery` constructs exactly that. We also
    // accept the bare root `/.well-known/openid-configuration` for
    // tooling that probes there directly (curl, browser plugins, OIDC
    // RP libraries that strip issuer paths). Both are served by the
    // same handler — `issuer` is the canonical value either way.
    res = idp::handle_idp_discovery_GET(issuer);

  } else if (method == "GET" && uri == "/api/v1/idp/jwks") {
    if (!data_store()) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    // SystemClock here, not the WebServer's — the JWKS handler uses `now`
    // purely to filter notAfter-expired keys, so per-request clock is fine.
    sso::SystemClock clock;
    res = idp::handle_idp_jwks_GET(*data_store(), clock.now_unix());

  } else if (method == "GET" && uri == "/api/v1/idp/authorize") {
    if (!m_parent) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    // Snapshot the registry (concurrent reload-safe) and construct a
    // session manager — both cheap, no per-process state to plumb.
    idp::IdpClientRegistry reg = m_parent->idpClientRegistry();
    sso::SystemClock clock;
    idp::IdpSessionManager sm(*data_store(), clock);
    std::map<std::string, std::string> q;
    for (const char *k : {"response_type", "client_id", "redirect_uri",
                            "scope", "state", "nonce",
                            "code_challenge", "code_challenge_method"}) {
      std::string v = http.get_element(k);
      if (!v.empty()) q[k] = std::move(v);
    }
    res = idp::authorize(q, http.get_element("cookie"),
                          *data_store(), reg, sm, clock);

  } else if (method == "GET" && uri == "/api/v1/idp/userinfo") {
    if (!data_store()) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    sso::SystemClock clock;
    res = idp::userinfo(http.get_element("authorization"), *data_store(), clock);

  } else if (method == "POST" && uri == "/api/v1/idp/end_session") {
    if (!m_parent) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    idp::IdpClientRegistry reg = m_parent->idpClientRegistry();
    sso::SystemClock clock;
    idp::IdpSessionManager sm(*data_store(), clock);
    std::map<std::string, std::string> q;
    for (const char *k : {"client_id", "post_logout_redirect_uri"}) {
      std::string v = http.get_element(k);
      if (!v.empty()) q[k] = std::move(v);
    }
    res = idp::end_session(q, http.get_element("cookie"),
                            *data_store(), reg, sm);

  } else if (method == "POST" && uri == "/api/v1/idp/login") {
    if (!data_store()) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    // Form fields: user + password, body is application/x-www-form-
    // urlencoded (the ui-idp SPA POSTs that shape; see Phase F).
    const std::string body = http.body();
    sso::SystemClock clock;
    idp::IdpSessionManager sm(*data_store(), clock);
    idp::PbkdfPasswordVerifier verifier;
    res = idp::login(sso_form_field(body, "user"),
                       sso_form_field(body, "password"),
                       http.get_element("cookie"),
                       *data_store(), sm, verifier, clock);

  } else if (method == "POST" && uri == "/api/v1/idp/token") {
    // /token signs the id_token via WsdbJwtSigner → wsdbagent
    // SIGN_JWT op → on-prem RSA. The signer needs a WsDbServer
    // (IWsDispatcher); in local-DB mode there is none, so /token
    // can only serve traffic on a --remote-db dyno (which is what
    // Heroku always uses).
    if (!m_parent || !m_parent->wsDbServer()) {
      json err = {{"status", "failure"},
                  {"cause", "/token requires --remote-db mode (wsdbagent)"},
                  {"error", 503}};
      return build_responseERROR(err.dump(), "503 Service Unavailable");
    }
    const std::string body = http.body();
    std::map<std::string, std::string> form;
    for (const char *k : {"grant_type", "code", "code_verifier",
                            "client_id", "client_secret", "redirect_uri"}) {
      std::string v = sso_form_field(body, k);
      if (!v.empty()) form[k] = std::move(v);
    }
    sso::SystemClock clock;
    idp::WsdbJwtSigner signer(*m_parent->wsDbServer());
    res = idp::token(form, *data_store(), signer, issuer, clock);

  } else if (method == "POST" && uri == "/api/v1/idp/password/reset_request") {
    if (!data_store()) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    // Body shape: application/x-www-form-urlencoded with `email`
    // (preferred) or `accountCode`. ALWAYS returns 200 — no
    // enumeration of which addresses exist.
    const std::string body = http.body();
    sso::SystemClock clock;
    idp::SmtpEmailSender sender;
    idp::PasswordResetConfig cfg;
    cfg.portal_base_url = issuer;   // IDP_ISSUER for the {portal}/idp/password/reset?token=… link
    cfg.from_address    = std::getenv("SMTP_FROM_EMAIL") ? std::getenv("SMTP_FROM_EMAIL") : "";
    res = idp::reset_request(sso_form_field(body, "email"),
                               sso_form_field(body, "accountCode"),
                               *data_store(), sender, clock, cfg);

  } else if (method == "POST" && uri == "/api/v1/idp/password/reset_confirm") {
    if (!data_store()) {
      json err = {{"status", "failure"},
                  {"cause", "IdP not available — server not started"},
                  {"error", 500}};
      return build_responseERROR(err.dump(), "500 Internal Server Error");
    }
    const std::string body = http.body();
    sso::SystemClock clock;
    idp::IdpSessionManager sm(*data_store(), clock);
    idp::PbkdfPasswordHasher hasher;
    idp::PasswordResetConfig cfg;
    cfg.portal_base_url = issuer;
    res = idp::reset_confirm(sso_form_field(body, "token"),
                               sso_form_field(body, "new_password"),
                               *data_store(), hasher, sm, clock, cfg);

  } else if (method == "POST" && !uri.compare(0, 24, "/api/v1/idp/password/")) { routed = false; }
  else                                                                  { routed = false; }

  if (!routed) {
    // Known-shape but not-yet-wired vs truly unknown — same 501 today; will
    // diverge in the next slice when wiring lands.
    json err = {{"status", "failure"},
                {"cause", "IdP route not yet wired (see Phase H)"},
                {"error", 501}};
    return build_responseERROR(err.dump(), "501 Not Implemented");
  }

  std::string rsp;
  switch (res.status) {
  case 302: rsp = build_redirect(res.location);                         break;
  case 400: rsp = build_responseERROR(res.body, "400 Bad Request");     break;
  case 401: rsp = build_responseERROR(res.body, "401 Unauthorized");    break;
  case 403: rsp = build_responseERROR(res.body, "403 Forbidden");       break;
  case 404: rsp = build_responseERROR(res.body, "404 Not Found");       break;
  case 500: rsp = build_responseERROR(res.body, "500 Internal Server Error"); break;
  case 503: rsp = build_responseERROR(res.body, "503 Service Unavailable"); break;
  // 200 + every other 2xx falls to the OK path. Earlier this default
  // also accidentally rendered 500 / 503 as HTTP 200 (the IdP's
  // `/token` 500 "signing failed" landed on marvel as a 200 with no
  // id_token, which marvel then logged as `callback_failed`).
  default:  rsp = build_responseOK(res.body, res.content_type);         break;
  }
  if (!res.set_cookie.empty())
    rsp = attach_set_cookie(rsp, res.set_cookie);
  return rsp;
}

ACE_INT32 MicroService::handle_signal(int signum, siginfo_t *s, ucontext_t *u) {
  ACE_UNUSED_ARG(s);
  ACE_UNUSED_ARG(u);
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l Micro service gets signal %d\n"),
             signum));
  m_continue = false;

  return (0);
}

int MicroService::open(void *arg) {
  ACE_UNUSED_ARG(arg);
  /*! Number of threads are 5, which is 2nd argument. */
  activate();
  return (0);
}

int MicroService::close(u_long flag) {
  ACE_UNUSED_ARG(flag);
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l Micro service is closing\n")));
  return (0);
}

/*
 * @brief: This function is the entry point for Thread. Once the thread is
 * spawned, control comes here and It blocks on message queue. The thread is
 * termed as Worker.
 * @param: none
 * @return:
 */
int MicroService::svc() {
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [Worker:%t] %M %N:%l Worker service is spawned\n")));

  webServer().semaphore().release();

  while (m_continue) {
    ACE_Message_Block *mb = nullptr;

    if (getq(mb) == -1) {
      ACE_ERROR(
          (LM_ERROR,
           ACE_TEXT("%D [Worker:%t] %M %N:%l Worker service is stopped\n")));
      m_continue = false;
      break;
    }

    switch (mb->msg_type()) {
    case ACE_Message_Block::MB_DATA: {
      ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l MB_DATA\n")));

      WorkCtx *ctx = nullptr;
      std::memcpy(&ctx, mb->rd_ptr(), sizeof(ctx));
      mb->release();

      process_request(ctx->handle, ctx->request, *ctx->db);
      delete ctx;
      break;
    }

    case ACE_Message_Block::MB_PCSIG:
    default:
      ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l MB_PCSIG\n")));
      mb->release();
      msg_queue()->deactivate();
      webServer().semaphore().release();
      m_continue = false;
      break;
    }
  }
  return 0;
}

MicroService::MicroService()
    : ACE_Task<ACE_MT_SYNCH>(), m_continue(false),
      m_threadId(0), m_iAmDone(false), m_parent(nullptr) {}

MicroService::MicroService(ACE_Thread_Manager *thr_mgr, WebServer &parent)
    : ACE_Task<ACE_MT_SYNCH>(thr_mgr), m_continue(true),
      m_threadId(thr_mgr->thr_self()), m_iAmDone(false), m_parent(&parent) {}

MicroService::~MicroService() {
  ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [Worker:%t] %M %N:%l Worker dtor\n")));
}

/*
 * +--------------------------------------------------------------------------+
 * | | |  W   W  EEEEE  BBBBB   SSSSS  EEEEE  RRRR   V   V  EEEEE  RRRR | |  W
 * W  E      B    B  S      E      R   R   V   V  E      R   R        | |  W W
 * W  EEEE   BBBBB    SSS   EEEE   RRRR    V   V  EEEE   RRRR         | |  W W
 * W  E      B    B      S  E      R  R     V V   E      R  R          | |   W
 * W   EEEEE  BBBBB   SSSSS  EEEEE  R   R    V    EEEEE  R   R         | | |
 * +--------------------------------------------------------------------------+
 */

ACE_INT32 WebServer::handle_timeout(const ACE_Time_Value &tv, const void *act) {
  ACE_UNUSED_ARG(tv);
  ACE_UNUSED_ARG(act);
  return (0);
}

ACE_INT32 WebServer::handle_input(ACE_HANDLE handle) {
  ACE_UNUSED_ARG(handle);
  ACE_SOCK_Stream peerStream;
  ACE_INET_Addr peerAddr;

  if (m_server.accept(peerStream, &peerAddr) != 0) {
    ACE_ERROR(
        (LM_ERROR, ACE_TEXT("%D [WebServer:%t] %M %N:%l accept failed\n")));
    return (0);
  }

  const ACE_HANDLE &fd = peerStream.get_handle();

  // The OS occasionally recycles a file descriptor whose pool entry was not
  // cleaned up (e.g. due to an earlier error path).  Nullify the stale
  // handler's handle before erasing so that its destructor does not call
  // close() on the fd we just accepted.
  auto it = m_connectionPool.find(fd);
  if (it != std::end(m_connectionPool)) {
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [WebServe:%t] %M %N:%l stale pool entry for "
                        "handle:%d — removing before reuse\n"),
               fd));
    // ACE_Reactor::instance()->remove_handler(it->second.get(),
    //                                         ACE_Event_Handler::READ_MASK |
    //                                             ACE_Event_Handler::SIGNAL_MASK);
    m_connectionPool.erase(it);
  }

  // auto connEnt = std::make_unique<WebConnection>(this, peerStream,
  // peerAddr);
  m_connectionPool.emplace(
      fd, std::make_unique<WebConnection>(*this, peerStream, peerAddr));

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebServer:%t] %M %N:%l new connection handle:%d "
                      "peer:%s:%d active:%zu\n"),
             fd, peerAddr.get_host_addr(), peerAddr.get_port_number(),
             m_connectionPool.size()));

  return (0);
}

ACE_INT32 WebServer::handle_signal(int signum, siginfo_t *s, ucontext_t *ctx) {
  ACE_UNUSED_ARG(s);
  ACE_UNUSED_ARG(ctx);

  ACE_ERROR((LM_ERROR,
             ACE_TEXT("%D [WebServer:%t] %M %N:%l signal %d (%S) received, "
                      "initiating shutdown\n"),
             signum, signum));

  // Unregister every active client connection from the reactor before
  // destroying the handlers, preventing dangling raw pointer access.
  for (auto &[fd, conn] : m_connectionPool) {
    ACE_Reactor::instance()->remove_handler(
        fd, ACE_Event_Handler::READ_MASK | ACE_Event_Handler::SIGNAL_MASK |
                ACE_Event_Handler::DONT_CALL);
  }
  m_connectionPool.clear();

  // Stop accepting new connections and deregister the server handler.
  ACE_Reactor::instance()->remove_handler(m_server.get_handle(),
                                          ACE_Event_Handler::ACCEPT_MASK |
                                              ACE_Event_Handler::SIGNAL_MASK);

  // Send a poison pill to every worker so MicroService::svc() exits cleanly.
  for (auto &w : m_workerPool) {
    auto *mb = new ACE_Message_Block(0, ACE_Message_Block::MB_PCSIG);
    w->putq(mb);
  }

  return (0);
}

ACE_INT32 WebServer::handle_close(ACE_HANDLE handle, ACE_Reactor_Mask mask) {
  ACE_UNUSED_ARG(mask);
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebServer:%t] %M %N:%l handle_close "
                      "handle:%d\n"),
             handle));

  if (handle != ACE_INVALID_HANDLE) {
    m_server.close();
    m_stopMe = true;
  }

  return (0);
}

ACE_HANDLE WebServer::get_handle() const { return (m_server.get_handle()); }

// Load the SSO configuration once, then start the hot-reload poll. SSO is
// simply disabled (password login unaffected) when no valid config is present.
void WebServer::init_sso() {
  m_ssoHttp = std::make_unique<sso::HttpClient>();
  reload_sso();  // first load — synchronous, before the server accepts traffic

  // Poll the sso_config document every ~60 s so an operator edit in the
  // on-prem Vaadin admin UI takes effect without a redeploy (design §10).
  // The sleep is split into 1 s slices so shutdown stays responsive.
  m_ssoReloadThread = std::thread([this] {
    while (!m_ssoReloadStop.load()) {
      for (int i = 0; i < 60 && !m_ssoReloadStop.load(); ++i)
        std::this_thread::sleep_for(std::chrono::seconds(1));
      if (!m_ssoReloadStop.load())
        reload_sso();
    }
  });
}

// Re-read the sso_config document and, on a change, rebuild the providers.
// The sso_config collection is the single source of truth (design §10) — the
// on-prem Vaadin admin UI manages SSO by writing it directly, and this poll
// picks up the change. A blocking network discovery happens per OIDC provider;
// a provider whose discovery fails is skipped, leaving the rest usable.
void WebServer::reload_sso() {
  const auto found = m_store->find_one({"xpmile", "sso_config"},
                                       ds::Filter::all(), {{}, {"_id"}});
  if (!found.ok())
    return;  // collection not seeded / unreadable — SSO stays as it was
  const std::string raw = ds::mongo_json(found.value);

  // Change detection + parse-or-keep-last-good, guarding m_ssoRegistry.
  sso::SsoConfig cfg;
  {
    std::lock_guard<std::mutex> guard(m_ssoMutex);
    if (!m_ssoRegistry.reload_if_changed(raw))
      return;  // unchanged, or changed-but-invalid (last-good kept)
    cfg = m_ssoRegistry.config();
  }

  // Build the providers outside the lock — OIDC discovery is a blocking call.
  std::map<std::string, std::shared_ptr<sso::IIdentityProvider>> built;
  for (const sso::ProviderConfig &p : cfg.providers) {
    if (p.protocol == sso::Protocol::Saml) {
      // SAML needs no discovery — the IdP endpoints and signing certificate
      // are static configuration.
      built[p.id] = std::make_shared<sso::SamlProvider>(
          p, cfg.public_base_url, *m_store, m_clock);
      continue;
    }

    sso::OidcEndpoints endpoints;
    std::string err;
    if (!sso::fetch_discovery(*m_ssoHttp, p.issuer, endpoints, err)) {
      ACE_ERROR((LM_ERROR,
                 ACE_TEXT("%D [WebServer:%t] %M %N:%l OIDC discovery failed "
                          "for provider '%s': %s\n"),
                 p.id.c_str(), err.c_str()));
      continue;  // skip this provider; the rest stay usable
    }
    built[p.id] = std::make_shared<sso::OidcProvider>(
        p, endpoints, cfg.public_base_url, *m_store, *m_ssoHttp, m_clock);
  }

  const std::size_t ready = built.size();
  {
    std::lock_guard<std::mutex> guard(m_ssoMutex);
    m_ssoProviders = std::move(built);
  }
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebServer:%t] %M %N:%l SSO config loaded — %u "
                      "OIDC provider(s) ready\n"),
             static_cast<unsigned>(ready)));
}

sso::SsoConfig WebServer::ssoConfig() {
  std::lock_guard<std::mutex> guard(m_ssoMutex);
  return m_ssoRegistry.config();
}

std::shared_ptr<sso::IIdentityProvider>
WebServer::ssoProvider(const std::string &id) {
  std::lock_guard<std::mutex> guard(m_ssoMutex);
  auto it = m_ssoProviders.find(id);
  return it != m_ssoProviders.end() ? it->second : nullptr;
}

// Load the IdP client registry once, then start the hot-reload poll. On the
// marvel dyno the idp_clients collection is empty, so the registry stays
// empty and every /authorize call returns "unknown client_id" — that's the
// right behaviour for a dyno that never serves IdP traffic.
void WebServer::init_idp() {
  reload_idp();
  m_idpReloadThread = std::thread([this] {
    while (!m_idpReloadStop.load()) {
      for (int i = 0; i < 60 && !m_idpReloadStop.load(); ++i)
        std::this_thread::sleep_for(std::chrono::seconds(1));
      if (!m_idpReloadStop.load())
        reload_idp();
    }
  });
}

void WebServer::reload_idp() {
  // Build into a fresh registry first, then swap under the lock — keeps the
  // critical section to a single move and lets the previous snapshot remain
  // readable from concurrent handlers all the way through.
  idp::IdpClientRegistry next;
  const std::int32_t loaded = next.reload(*m_store);
  if (loaded < 0)
    return; // unreadable: keep the last good list
  {
    std::lock_guard<std::mutex> guard(m_idpMutex);
    m_idpClientRegistry = std::move(next);
  }
  if (loaded > 0) {
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [WebServer:%t] %M %N:%l IdP client registry "
                        "loaded — %d client(s) ready\n"),
               static_cast<int>(loaded)));
  }
}

idp::IdpClientRegistry WebServer::idpClientRegistry() {
  std::lock_guard<std::mutex> guard(m_idpMutex);
  return m_idpClientRegistry;  // value snapshot
}

WebServer::WebServer(std::string ipStr, ACE_UINT16 listenPort,
                     ACE_UINT32 workerPool, std::string dbUri,
                     std::string dbConnPool, std::string dbName, ds::Schemas schemas) {
  std::string addr;
  addr.clear();

  if (ipStr.length()) {
    addr = ipStr;
    addr += ":";
    addr += std::to_string(listenPort);
    m_listen.set_address(addr.c_str(), addr.length());
  } else {
    addr = std::to_string(listenPort);
    m_listen.set_port_number(listenPort);
  }

  /* Stop the Webserver when this m_stopMe becomes true. */
  m_stopMe = false;

  /* Mongo DB interface */
  std::string uri("mongodb://127.0.0.1:27017");
  std::string _dbName("bayt");
  std::uint32_t _pool = 50;

  ACE_UNUSED_ARG(_pool);

  if (dbUri.length()) {
    uri.assign(dbUri);
  }

  if (dbConnPool.length()) {
    _pool = std::stoi(dbConnPool);
  }

  if (dbName.length()) {
    _dbName.assign(dbName);
  }

  // mMongodbc = new MongodbClient(uri);
  auto local = std::make_unique<MongodbClient>(uri);
  m_schemas = std::move(schemas);
  use_store(std::make_unique<ds::MongoStore>(*local));
  mMongodbc = std::move(local);
  m_sessionManager = std::make_unique<sso::SessionManager>(*m_store, m_clock);
  init_sso();
  init_idp();

  m_semaphore = std::make_unique<ACE_Semaphore>();

  m_workerPool.clear();
  for (ACE_UINT32 cnt = 0; cnt < workerPool; ++cnt) {
    auto *worker = new MicroService(ACE_Thread_Manager::instance(), *this);
    worker->open();
    semaphore().acquire();
    m_workerPool.push_back(std::unique_ptr<MicroService>(worker));
  }
  m_currentWorker = std::end(m_workerPool);
  /* Start listening for incoming connection */
  int reuse_addr = 1;
  if (m_server.open(m_listen, reuse_addr)) {
    ACE_ERROR(
        (LM_CRITICAL,
         ACE_TEXT("%D [WebServer:%t] %M %N:%l Starting of WebServer failed "
                  "- opening of port:%d hostname:%s exiting...\n"),
         m_listen.get_port_number(), m_listen.get_host_name()));
    ::exit(-1);
  } else {
    ACE_DEBUG(
        (LM_DEBUG,
         ACE_TEXT(
             "%D [WebServer:%t] %M %N:%l Running webserver on handle:%d \n"),
         m_server.get_handle()));
  }
}

void WebServer::use_store(std::unique_ptr<ds::IDataStore> database) {
  m_database = std::move(database);
  if (m_schemas.empty()) {
    m_store = std::move(m_database);
    return;
  }
  // Report only: a schema that is wrong about real data must not lose writes.
  m_store = std::make_unique<ds::ValidatingStore>(
      *m_database, m_schemas, ds::ValidatingStore::Mode::Report,
      [this](const std::string &why) { report_schema_violation(why); });
}

void WebServer::report_schema_violation(const std::string &why) {
  {
    // Once each per run; a caller chooses field names, so there is a limit.
    std::lock_guard<std::mutex> lock(m_reportMutex);
    if (m_reported.size() >= 200 || !m_reported.insert(why).second)
      return;
  }
  ACE_ERROR((LM_ERROR,
             ACE_TEXT("%D [Schema:%t] %M %N:%l written, but does not fit its "
                      "schema: %s\n"),
             why.c_str()));
}

// ── SQL constructor ────────────────────────────────────────────────────────────

WebServer::WebServer(std::string ipStr, ACE_UINT16 listenPort,
                     ACE_UINT32 workerPool,
                     std::unique_ptr<ds::IDataStore> store) {
  if (ipStr.length()) {
    std::string addr = ipStr + ":" + std::to_string(listenPort);
    m_listen.set_address(addr.c_str(), addr.length());
  } else {
    m_listen.set_port_number(listenPort);
  }

  m_stopMe = false;
  // Handlers are still passed a MongoDB client and use none of its data; this
  // one is connected to nothing.
  mMongodbc = std::make_unique<MongodbClient>();
  m_store = std::move(store); // it checks its own writes
  m_sessionManager = std::make_unique<sso::SessionManager>(*m_store, m_clock);
  init_sso();
  init_idp();
  m_semaphore = std::make_unique<ACE_Semaphore>();

  for (ACE_UINT32 cnt = 0; cnt < workerPool; ++cnt) {
    auto *worker = new MicroService(ACE_Thread_Manager::instance(), *this);
    worker->open();
    semaphore().acquire();
    m_workerPool.push_back(std::unique_ptr<MicroService>(worker));
  }
  m_currentWorker = std::end(m_workerPool);

  int reuse_addr = 1;
  if (m_server.open(m_listen, reuse_addr)) {
    ACE_ERROR((LM_CRITICAL,
               ACE_TEXT("%D [WebServer:%t] %M %N:%l "
                        "WebServer (sql) failed to bind port:%d\n"),
               listenPort));
    ::exit(-1);
  }
}

// ── Remote-DB (WebSocket proxy) constructor ────────────────────────────────────

WebServer::WebServer(std::string ipStr, ACE_UINT16 listenPort,
                     ACE_UINT32 workerPool,
                     std::unique_ptr<IMongodbClient> db,
                     std::unique_ptr<WsDbServer> wsServer,
                     ds::Schemas schemas)
{
  if (ipStr.length()) {
    std::string addr = ipStr + ":" + std::to_string(listenPort);
    m_listen.set_address(addr.c_str(), addr.length());
  } else {
    m_listen.set_port_number(listenPort);
  }

  m_stopMe    = false;
  mMongodbc   = std::move(db);
  m_wsDbServer = std::move(wsServer);
  m_schemas = std::move(schemas);
  use_store(std::make_unique<ds::WsStore>(*m_wsDbServer));
  m_sessionManager = std::make_unique<sso::SessionManager>(*m_store, m_clock);
  init_sso();
  init_idp();
  m_semaphore = std::make_unique<ACE_Semaphore>();

  if (m_wsDbServer && m_wsDbServer->open() == -1) {
    ACE_ERROR((LM_CRITICAL,
               ACE_TEXT("%D [WebServer:%t] %M %N:%l WsDbServer open failed\n")));
    ::exit(-1);
  }

  m_workerPool.clear();
  for (ACE_UINT32 cnt = 0; cnt < workerPool; ++cnt) {
    auto *worker = new MicroService(ACE_Thread_Manager::instance(), *this);
    worker->open();
    semaphore().acquire();
    m_workerPool.push_back(std::unique_ptr<MicroService>(worker));
  }
  m_currentWorker = std::end(m_workerPool);

  int reuse_addr = 1;
  if (m_server.open(m_listen, reuse_addr)) {
    ACE_ERROR((LM_CRITICAL,
               ACE_TEXT("%D [WebServer:%t] %M %N:%l "
                        "WebServer (remote-db mode) failed to bind port:%d\n"),
               listenPort));
    ::exit(-1);
  }
}

WebServer::~WebServer() {
  // Stop both reload polls before tearing down the resources they touch.
  m_ssoReloadStop.store(true);
  if (m_ssoReloadThread.joinable())
    m_ssoReloadThread.join();

  m_idpReloadStop.store(true);
  if (m_idpReloadThread.joinable())
    m_idpReloadThread.join();

  mMongodbc.reset(nullptr);

  // unique_ptr elements are deleted automatically on erase/clear
  m_workerPool.clear();
  m_semaphore.reset();
}

bool WebServer::start() {
  ACE_Reactor::instance()->register_handler(
      this, ACE_Event_Handler::ACCEPT_MASK | ACE_Event_Handler::SIGNAL_MASK);
  /* subscribe for signal */
  ACE_Sig_Set ss;
  ss.empty_set();
  ss.sig_add(SIGINT);
  ss.sig_add(SIGTERM);
  ACE_Reactor::instance()->register_handler(&ss, this);

  ACE_Time_Value to(1, 0);

  while (!m_stopMe) {
    ACE_INT32 ret = ACE_Reactor::instance()->handle_events(to);
    if (ret < 0)
      break;
  }

  ACE_Reactor::instance()->remove_handler(ss);
  return (0);
}

bool WebServer::stop() { return (true); }

/*
 * +--------------------------------------------------------------------------+
 * | | |  W   W  EEEEE  BBBBB   CCCCC   OOO   N   N  N   N  EEEEE  CCCCC | |  W
 * W  E      B    B  C      O   O  NN  N  NN  N  E      C        | |  W W W
 * EEEE   BBBBB   C      O   O  N N N  N N N  EEEE   C         | |  W W W E
 * B    B  C      O   O  N  NN  N  NN  E      C        | |   W W   EEEEE  BBBBB
 * CCCCC   OOO   N   N  N   N  EEEEE  CCCCC | | |
 * +--------------------------------------------------------------------------+
 */

WebConnection::WebConnection(WebServer &parent, ACE_SOCK_Stream strm,
                             ACE_INET_Addr addr)
    : m_handle(strm.get_handle()), m_connAddr(addr), m_stream(strm),
      m_parent(parent) {
  ACE_Reactor::instance()->register_handler(
      this, ACE_Event_Handler::READ_MASK | ACE_Event_Handler::SIGNAL_MASK);
}

WebConnection::~WebConnection() {
  ACE_DEBUG(
      (LM_DEBUG,
       ACE_TEXT("%D [WebConnection:%t] %M %N:%l handle:%d closing dtor\n"),
       m_handle));

  // Don't call remove_handler after a WebSocket hand-off: the reactor
  // entry was already removed (with DONT_CALL) before the hand-off, and
  // m_handle is ACE_INVALID_HANDLE (-1). Passing -1 to remove_handler
  // corrupts the ACE handler table and causes a delayed crash.
  if (!m_handedOff) {
    ACE_Reactor::instance()->remove_handler(
        this, ACE_Event_Handler::READ_MASK | ACE_Event_Handler::SIGNAL_MASK);
  }
}

ACE_INT32 WebConnection::handle_input(ACE_HANDLE handle) {
  char tmp[65536];
  ssize_t rc = ::recv(handle, tmp, sizeof(tmp), 0);

  ACE_DEBUG((
      LM_DEBUG,
      ACE_TEXT("%D [WebConnection:%t] %M %N:%l handle_input handle:%d rc:%d\n"),
      handle, rc));

  if (rc == 0) {
    // Peer closed the connection cleanly
    /*
     * WebConnection instance will go out of scope which causes the invocation
     * od dtor where evet is removed from reactor and this cause to invoke
     * get_handle so that reactor can get the fd and in this fd it invokes
     * handle_close where fd is closed.*/
    parent().connectionPool().erase(handle);
    return (0);
  }

  if (rc < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      // Spurious reactor wakeup — data not ready yet, keep the connection
      // open
      return (0);
    }
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [WebConnection:%t] %M %N:%l recv error errno:%d\n"),
               errno));
    parent().connectionPool().erase(handle);
    return (0);
  }

  m_recvBuf.append(tmp, rc);

  // Process all complete messages that have accumulated in the buffer.
  // A single recv() may deliver more than one pipelined request, and a
  // single request may arrive across multiple recv() calls, so we loop
  // until no full message remains.
  while (!m_recvBuf.empty()) {
    std::size_t msgLen = Http::message_length(m_recvBuf);

    if (msgLen == 0 || m_recvBuf.size() < msgLen) {
      // Headers not yet complete, or body not yet fully received — wait
      // for the next handle_input() call to deliver the remaining bytes.
      ACE_DEBUG(
          (LM_DEBUG,
           ACE_TEXT("%D [WebConnection:%t] %M %N:%l partial message buffered "
                    "(%zu bytes), waiting for more\n"),
           m_recvBuf.size()));
      break;
    }

    std::string request = m_recvBuf.substr(0, msgLen);
    m_recvBuf.erase(0, msgLen);

    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [WebConnection:%t] %M %N:%l complete request "
                        "(%zu bytes): %s\n"),
               msgLen, first_line(request).c_str()));

    // ── WebSocket upgrade detection ────────────────────────────────────────
    // If this is a WS upgrade to /ws/db and we have a WsDbServer, hand off
    // the socket instead of dispatching to a MicroService worker.
    if (parent().wsDbServer()) {
      Http ws_http(request);
      bool is_ws_upgrade = (ws_http.method() == "GET") &&
                           (ws_http.uri()    == "/ws/db") &&
                           !ws_http.get_element("sec-websocket-key").empty();

      if (is_ws_upgrade) {
        std::string key    = ws_http.get_element("sec-websocket-key");
        std::string accept = wsframe::accept_key(key);
        std::string rsp    = "HTTP/1.1 101 Switching Protocols\r\n"
                             "Upgrade: websocket\r\n"
                             "Connection: Upgrade\r\n"
                             "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
        m_stream.send_n(rsp.data(), rsp.size());

        // Hand socket to WsDbServer; prevent handle_close from closing it.
        m_handedOff = true;
        ACE_HANDLE raw = m_handle;
        m_stream.set_handle(ACE_INVALID_HANDLE);

        // Remove this handler from the reactor WITHOUT invoking handle_close.
        // Must be called BEFORE m_handle is cleared — remove_handler calls
        // get_handle() internally to find which fd to deregister from epoll.
        reactor()->remove_handler(this,
            ACE_Event_Handler::READ_MASK | ACE_Event_Handler::DONT_CALL);
        m_handle = ACE_INVALID_HANDLE;

        parent().wsDbServer()->on_agent_connected(raw);
        // Erase from the pool here (deletes this); the fd is already out of
        // epoll so the reactor will never dispatch to us again.
        parent().connectionPool().erase(raw);
        return 0;
      }
    }

    const auto it = parent().currentWorker();
    if (it != std::end(parent().workerPool())) {
      auto *ctx =
          new WorkCtx{handle, parent().mongodbcInst(), std::move(request)};
      auto *mb = new ACE_Message_Block(sizeof(ctx));
      mb->copy(reinterpret_cast<const char *>(&ctx), sizeof(ctx));
      (*it)->putq(mb);
    } else {
      // WebServiceEntry wentry;
      // wentry.process_request(handle, request, *(parent()->mongodbcInst()));
      ACE_ERROR((LM_CRITICAL,
                 ACE_TEXT("%D [WebConnection:%t] %M %N:%l Ubanle to allocate "
                          "Worker for this "
                          "request on handle:%d\n"),
                 handle));
    }
  }

  return (0);
}

ACE_INT32 WebConnection::handle_signal(int signum, siginfo_t *s,
                                       ucontext_t *u) {
  ACE_UNUSED_ARG(s);
  ACE_UNUSED_ARG(u);
  ACE_DEBUG(
      (LM_DEBUG,
       ACE_TEXT("%D [WebConnection:%t] %M %N:%l signal:%d (%S) received on "
                "handle:%d\n"),
       signum, signum, m_handle));
  return (0);
}

ACE_INT32 WebConnection::handle_close(ACE_HANDLE handle,
                                      ACE_Reactor_Mask mask) {
  ACE_UNUSED_ARG(mask);
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebConnection:%t] %M %N:%l handle_close for "
                      "handle:%d\n"),
             handle));
  // Socket ownership was transferred to WsDbServer on WebSocket upgrade —
  // do not close it here.
  if (!m_handedOff) {
    ::close(handle);
  }
  return (0);
}

ACE_HANDLE WebConnection::get_handle() const {
  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebConnection:%t] %M %N:%l "
                      "get_handle - handle:%d\n"),
             m_handle));
  return (m_handle);
}

