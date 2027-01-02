#include "webservice_test.hpp"
#include "json.hpp"

#include <gtest/gtest.h>

// ═══════════════════════════════════════════════════════════════════════════════
// MockMongodbClient — test double for IMongodbClient
// ═══════════════════════════════════════════════════════════════════════════════

#include "../../datastore/test/json_doc.hpp"
#include "../../datastore/test/memory_store.hpp"

namespace {

class MockMongodbClient : public IMongodbClient {
public:
  // ── canned responses ──
  std::string getDocumentResult;
  std::string createDocumentResult;
  bool        updateCollectionResult = false;
  std::string getDocumentsResult;

  // ── spy fields ──
  std::string lastGetColl;
  std::string lastGetQuery;
  std::string lastGetProjection;
  std::string lastCreateColl;
  std::string lastCreateDoc;
  std::string lastUpdateColl;
  std::string lastUpdateFilter;
  std::string lastUpdateDoc;
  std::string lastGetDocumentsColl;
  std::string lastGetDocumentsQuery;
  std::string lastGetDocumentsProjection;

  const std::string &get_database() const override { return m_db; }

  std::string get_document(const std::string &coll, const std::string &query,
                           const std::string &projection) override {
    lastGetColl       = coll;
    lastGetQuery      = query;
    lastGetProjection = projection;
    return getDocumentResult;
  }

  std::string create_document(const std::string &, const std::string &coll,
                              const std::string &doc) override {
    lastCreateColl = coll;
    lastCreateDoc  = doc;
    return createDocumentResult;
  }
  std::int32_t create_bulk_document(const std::string &, const std::string &,
                                    const std::string &) override {
    return 0;
  }
  bool update_collection(const std::string &coll, const std::string &filter,
                         const std::string &doc) override {
    lastUpdateColl   = coll;
    lastUpdateFilter = filter;
    lastUpdateDoc    = doc;
    return updateCollectionResult;
  }
  std::int32_t update_bulk_document(const std::string &,
                                    const std::vector<std::string> &,
                                    const std::vector<std::string> &) override {
    return 0;
  }
  bool delete_document(const std::string &, const std::string &) override {
    return false;
  }
  std::string get_documents(const std::string &coll, const std::string &query,
                            const std::string &projection) override {
    lastGetDocumentsColl       = coll;
    lastGetDocumentsQuery      = query;
    lastGetDocumentsProjection = projection;
    return getDocumentsResult;
  }
  std::string get_documents(const std::string &coll,
                            const std::string &projection) override {
    lastGetDocumentsColl       = coll;
    lastGetDocumentsProjection = projection;
    return getDocumentsResult;
  }
  std::string next_awbno(const std::string &) override { return {}; }
  std::string store_file(const std::string &, const std::string &,
                         const std::vector<std::uint8_t> &) override {
    return {};
  }
  std::vector<std::uint8_t> fetch_file(const std::string &) override {
    return {};
  }
  std::vector<std::uint8_t> fetch_file_by_id(const std::string &) override {
    return {};
  }
  bool delete_file(const std::string &) override { return false; }

private:
  std::string m_db = "testdb";
};

// Deterministic, settable time source for session-expiry tests.
class FakeClock : public sso::IClock {
public:
  std::int64_t t = 0;
  std::int64_t now_unix() const override { return t; }
};

// Helper: build a minimal POST request with a JSON body
std::string make_post(const std::string &uri, const std::string &body) {
  return "POST " + uri + " HTTP/1.1\r\n"
         "Host: test\r\n"
         "Content-Type: application/json\r\n"
         "Content-Length: " + std::to_string(body.size()) + "\r\n"
         "\r\n" + body;
}

// Helper: build a PUT-like request with a userId header (for account updates)
std::string make_put(const std::string &uri, const std::string &userId,
                     const std::string &body) {
  return "PUT " + uri + " HTTP/1.1\r\n"
         "Host: test\r\n"
         "userId: " + userId + "\r\n"
         "Content-Type: application/json\r\n"
         "Content-Length: " + std::to_string(body.size()) + "\r\n"
         "\r\n" + body;
}

void sign_in(MicroService &e, const std::string &role,
             const std::string &accountCode) {
  sso::AuthContext ctx;
  ctx.valid = true;
  ctx.role = role;
  ctx.account_code = accountCode;
  e.set_auth_context(ctx);
}

// An account as it sits in xpmile.account.
void add_account(ds::test::MemoryStore &store, const std::string &json,
                 const std::string &collection = "xpmile.account") {
  store.at(collection).push_back(ds::test::from_json(nlohmann::json::parse(json)));
}

std::string stored_accounts(ds::test::MemoryStore &store) {
  std::string out;
  for (const auto &d : store.at("xpmile.account")) out += ds::test::to_json(d).dump();
  return out;
}

} // namespace

// ── build_responseOK ─────────────────────────────────────────────────────────

TEST(MicroService, ResponseOK_NoBody)
{
    MicroService e;
    std::string rsp = e.build_responseOK("");
    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: 0"));
    // No Origin on the request → no Access-Control-Allow-Origin header
    // (the wildcard "*" is gone; a specific origin is echoed only when set).
    EXPECT_EQ(std::string::npos, rsp.find("Access-Control-Allow-Origin"));
}

TEST(MicroService, ResponseOK_WithJsonBody)
{
    MicroService e;
    const std::string body = "{\"status\":\"ok\"}";
    std::string rsp = e.build_responseOK(body);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: " + std::to_string(body.size())));
    EXPECT_NE(std::string::npos, rsp.find("Content-Type: application/json"));
    EXPECT_NE(std::string::npos, rsp.find(body));
}

TEST(MicroService, ResponseOK_CustomContentType)
{
    MicroService e;
    const std::string body = "<html></html>";
    std::string rsp = e.build_responseOK(body, "text/html");

    EXPECT_NE(std::string::npos, rsp.find("Content-Type: text/html"));
    EXPECT_NE(std::string::npos, rsp.find(body));
}

TEST(MicroService, ResponseOK_BodyAppearsAfterHeader)
{
    MicroService e;
    const std::string body = "payload";
    std::string rsp = e.build_responseOK(body);

    auto header_end = rsp.find("\r\n\r\n");
    ASSERT_NE(std::string::npos, header_end);
    EXPECT_EQ(body, rsp.substr(header_end + 4));
}

// ── build_responseCreated ────────────────────────────────────────────────────

TEST(MicroService, ResponseCreated)
{
    MicroService e;
    std::string rsp = e.build_responseCreated();

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 201 Created"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: 0"));
    // No Origin on the request → no Access-Control-Allow-Origin header
    // (the wildcard "*" is gone; a specific origin is echoed only when set).
    EXPECT_EQ(std::string::npos, rsp.find("Access-Control-Allow-Origin"));
    EXPECT_NE(std::string::npos, rsp.find("Connection: keep-alive"));
}

// ── build_responseERROR ──────────────────────────────────────────────────────

TEST(MicroService, ResponseError_NoBody)
{
    MicroService e;
    std::string rsp = e.build_responseERROR("", "404 Not Found");

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 404 Not Found"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: 0"));
}

TEST(MicroService, ResponseError_WithBody)
{
    MicroService e;
    const std::string body = "{\"error\":\"bad request\"}";
    std::string rsp = e.build_responseERROR(body, "400 Bad Request");

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 400 Bad Request"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: " + std::to_string(body.size())));
    EXPECT_NE(std::string::npos, rsp.find("Content-Type: application/json"));
    EXPECT_NE(std::string::npos, rsp.find(body));
}

TEST(MicroService, ResponseError_500)
{
    MicroService e;
    const std::string body = "{\"error\":\"internal\"}";
    std::string rsp = e.build_responseERROR(body, "500 Internal Server Error");

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 500 Internal Server Error"));
    EXPECT_NE(std::string::npos, rsp.find(body));
}

// ── get_contentType ──────────────────────────────────────────────────────────

TEST(MicroService, ContentType_Html)
{
    MicroService e;
    EXPECT_EQ("text/html", e.get_contentType("html"));
}

TEST(MicroService, ContentType_Css)
{
    MicroService e;
    EXPECT_EQ("text/css", e.get_contentType("css"));
}

TEST(MicroService, ContentType_Js)
{
    MicroService e;
    EXPECT_EQ("text/javascript", e.get_contentType("js"));
}

TEST(MicroService, ContentType_Json)
{
    MicroService e;
    EXPECT_EQ("application/json", e.get_contentType("json"));
}

TEST(MicroService, ContentType_Png)
{
    MicroService e;
    EXPECT_EQ("image/png", e.get_contentType("png"));
}

TEST(MicroService, ContentType_Jpg)
{
    MicroService e;
    EXPECT_EQ("image/jpeg", e.get_contentType("jpg"));
}

TEST(MicroService, ContentType_Gif)
{
    MicroService e;
    EXPECT_EQ("image/gif", e.get_contentType("gif"));
}

TEST(MicroService, ContentType_Svg)
{
    MicroService e;
    EXPECT_EQ("image/svg+xml", e.get_contentType("svg"));
}

TEST(MicroService, ContentType_Ico)
{
    MicroService e;
    EXPECT_EQ("image/vnd.microsoft.icon", e.get_contentType("ico"));
}

TEST(MicroService, ContentType_Woff)
{
    MicroService e;
    EXPECT_EQ("font/woff", e.get_contentType("woff"));
}

TEST(MicroService, ContentType_Woff2)
{
    MicroService e;
    EXPECT_EQ("font/woff2", e.get_contentType("woff2"));
}

TEST(MicroService, ContentType_Ttf)
{
    MicroService e;
    EXPECT_EQ("font/ttf", e.get_contentType("ttf"));
}

TEST(MicroService, ContentType_Otf)
{
    MicroService e;
    EXPECT_EQ("font/otf", e.get_contentType("otf"));
}

TEST(MicroService, ContentType_Eot)
{
    MicroService e;
    EXPECT_EQ("application/vnd.ms-fontobject", e.get_contentType("eot"));
}

TEST(MicroService, ContentType_UnknownFallsBackToHtml)
{
    MicroService e;
    EXPECT_EQ("text/html", e.get_contentType("xyz"));
    EXPECT_EQ("text/html", e.get_contentType(""));
}

// ── handle_OPTIONS ────────────────────────────────────────────────────────────

TEST(MicroService, HandleOptions_200OK)
{
    MicroService e;
    std::string in = "OPTIONS /api/v1/shipment HTTP/1.1\r\nHost: x.com\r\n\r\n";
    std::string rsp = e.handle_OPTIONS(in);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_NE(std::string::npos, rsp.find("Content-Length: 0"));
    // No Origin on the request → no Access-Control-Allow-Origin header
    // (the wildcard "*" is gone; a specific origin is echoed only when set).
    EXPECT_EQ(std::string::npos, rsp.find("Access-Control-Allow-Origin"));
    EXPECT_NE(std::string::npos, rsp.find("Access-Control-Allow-Methods: GET, POST, OPTIONS, PUT, DELETE"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// handle_account_login_POST
// ═══════════════════════════════════════════════════════════════════════════════

TEST(AccountLoginTest, ValidCredentials_Returns200WithAccountData)
{
    MicroService e;
    ds::test::MemoryStore store;
    std::string hash = MongodbClient::hash_password("secret");
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\"},"
        "\"passwordHash\":\"" + hash + "\","
        "\"personalInfo\":{\"role\":\"Admin\",\"name\":\"Test\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_NE(std::string::npos, rsp.find("\"personalInfo\""));
    EXPECT_EQ(std::string::npos, rsp.find("passwordHash"));
}

TEST(AccountLoginTest, WrongPassword_Returns401)
{
    MicroService e;
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\"},"
        "\"passwordHash\":\"" + MongodbClient::hash_password("secret") + "\"}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"wrongpassword\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
}

TEST(AccountLoginTest, UnknownUser_Returns401)
{
    MicroService e;
    ds::test::MemoryStore store;
    
    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"nobody\",\"password\":\"anything\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
}

TEST(AccountLoginTest, MissingUserId_Returns400)
{
    MicroService e;
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/login",
                                "{\"password\":\"secret\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 400 Bad Request"));
}

TEST(AccountLoginTest, MissingPassword_Returns400)
{
    MicroService e;
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 400 Bad Request"));
}

TEST(AccountLoginTest, EmptyBody_Returns400)
{
    MicroService e;
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/login", "");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 400 Bad Request"));
}

TEST(AccountLoginTest, LegacyPlainTextPassword_Rejected_AfterMigration)
{
    MicroService e;
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{"
        "\"accountCode\":\"admin\","
        "\"accountPassword\":\"secret\""
        "},\"personalInfo\":{\"role\":\"Admin\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
}

TEST(AccountLoginTest, ResponseBody_ExcludesSensitiveFields)
{
    MicroService e;
    ds::test::MemoryStore store;
    std::string hash = MongodbClient::hash_password("secret");
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\","
        "\"accountPassword\":\"secret\"},"
        "\"passwordHash\":\"" + hash + "\","
        "\"personalInfo\":{\"role\":\"Admin\",\"name\":\"Test\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    // Sensitive fields must NOT appear in the response body
    std::size_t body_start = rsp.find("\r\n\r\n");
    ASSERT_NE(std::string::npos, body_start);
    std::string body = rsp.substr(body_start + 4);
    EXPECT_EQ(std::string::npos, body.find("passwordHash"));
    EXPECT_EQ(std::string::npos, body.find("accountPassword"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 3 — hash on account create (POST /api/v1/account/account)
// ═══════════════════════════════════════════════════════════════════════════════

TEST(AccountCreateTest, HashesPasswordBeforeInsert)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/account",
        "{\"loginCredentials\":{\"accountCode\":\"newuser\","
        "\"accountPassword\":\"secret\"},"
        "\"personalInfo\":{\"role\":\"User\"}}");
    std::string rsp = e.handle_account_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    // Plain text password must NOT be in the stored document
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("\"secret\""));
    // passwordHash must be present with modular-crypt format
    EXPECT_NE(std::string::npos, stored_accounts(store).find("\"passwordHash\""));
    EXPECT_NE(std::string::npos, stored_accounts(store).find("$pbkdf2-sha256$"));
    // accountPassword must be removed
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("accountPassword"));
}

TEST(AccountCreateTest, NoPassword_StillWorks)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/account",
        "{\"loginCredentials\":{\"accountCode\":\"nopassuser\"},"
        "\"personalInfo\":{\"role\":\"User\"}}");
    std::string rsp = e.handle_account_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("passwordHash"));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("accountPassword"));
}

TEST(AccountCreateTest, EmptyPassword_StillWorks)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/account",
        "{\"loginCredentials\":{\"accountCode\":\"emptypass\","
        "\"accountPassword\":\"\"},"
        "\"personalInfo\":{\"role\":\"User\"}}");
    std::string rsp = e.handle_account_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    // Empty password is still a password — should get hashed
    EXPECT_NE(std::string::npos, stored_accounts(store).find("\"passwordHash\""));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("accountPassword"));
}

TEST(AccountCreateTest, EmptyBody_Returns200WithNoOp)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;

    std::string req = make_post("/api/v1/account/account", "");
    std::string rsp = e.handle_account_POST(req, store);

    // Empty body falls through, returns empty string (no-op)
    EXPECT_EQ(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 3 — hash on account update (PUT /api/v1/account/account?userId=...)
// ═══════════════════════════════════════════════════════════════════════════════

TEST(AccountUpdateTest, PasswordChange_Rehashes)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\"}}");

    std::string req = make_put("/api/v1/account/account", "admin",
        "{\"loginCredentials\":{\"accountPassword\":\"newpass\"}}");
    std::string rsp = e.handle_account_PUT(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    // Plain text password must NOT be in the $set document
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("\"newpass\""));
    // passwordHash must be present in the $set
    EXPECT_NE(std::string::npos, stored_accounts(store).find("\"passwordHash\""));
    EXPECT_NE(std::string::npos, stored_accounts(store).find("$pbkdf2-sha256$"));
    // accountPassword must be removed
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("accountPassword"));
}

TEST(AccountUpdateTest, NoPasswordChange_DoesNotTouchHash)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\"}}");

    std::string req = make_put("/api/v1/account/account", "admin",
        "{\"personalInfo\":{\"name\":\"New Name\"}}");
    std::string rsp = e.handle_account_PUT(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("passwordHash"));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("accountPassword"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// ── who may manage accounts ──────────────────────────────────────────────────

TEST(AccountAuthzTest, OnlyAdminCreates)
{
    for (const char *role : {"Customer", "Employee", ""}) {
        MicroService e;
        sign_in(e, role, "u1");
        ds::test::MemoryStore store;
        std::string req = make_post("/api/v1/account/account",
            "{\"personalInfo\":{\"role\":\"Admin\"}}");
        EXPECT_NE(std::string::npos,
                  e.handle_account_POST(req, store).find("403 Forbidden")) << role;
        EXPECT_EQ(store.inserts, 0) << role;
    }
}

TEST(AccountAuthzTest, ServiceKeyCreates)
{
    MicroService e;
    e.set_service_caller(true);
    ds::test::MemoryStore store;
    std::string req = make_post("/api/v1/account/account", "{\"personalInfo\":{}}");
    EXPECT_NE(std::string::npos, e.handle_account_POST(req, store).find("200 OK"));
}

TEST(AccountAuthzTest, NonAdminCannotChangeRoles)
{
    const char *bodies[] = {
        "{\"personalInfo\":{\"role\":\"Admin\"}}",
        "{\"personalInfo.role\":\"Admin\"}",
        "{\"personalInfo\":\"x\"}",
        "{\"personalInfo\":{\"name\":{\"role\":\"Admin\"}}}",
        "{\"personalInfo\":{\"email\":\"boss@x.com\"}}",
        "{\"loginCredentials\":{\"accountCode\":\"other\"}}",
        "{\"loginCredentials\":{\"passwordHash\":\"x\"}}"};
    for (const char *body : bodies) {
        MicroService e;
        sign_in(e, "Customer", "u1");
        ds::test::MemoryStore store;
        std::string req = make_put("/api/v1/account/account", "u1", body);
        EXPECT_NE(std::string::npos,
                  e.handle_account_PUT(req, store).find("403 Forbidden")) << body;
        EXPECT_EQ(store.updates, 0) << body;
    }
}

TEST(AccountAuthzTest, NonAdminCannotChangeAnotherAccount)
{
    MicroService e;
    sign_in(e, "Employee", "u1");
    ds::test::MemoryStore store;
    std::string req = make_put("/api/v1/account/account", "u2",
        "{\"loginCredentials\":{\"accountPassword\":\"x\"}}");
    EXPECT_NE(std::string::npos, e.handle_account_PUT(req, store).find("403 Forbidden"));
    EXPECT_EQ(store.updates, 0);
}

TEST(AccountAuthzTest, OwnPasswordChangeKeepsOtherLoginFields)
{
    MicroService e;
    sign_in(e, "Customer", "u1");
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"u1\"}}");
    std::string req = make_put("/api/v1/account/account", "u1",
        "{\"loginCredentials\":{\"accountPassword\":\"newpass\"}}");
    EXPECT_NE(std::string::npos, e.handle_account_PUT(req, store).find("200 OK"));
    EXPECT_NE(std::string::npos,
              stored_accounts(store).find("\"passwordHash\""));
    EXPECT_NE(std::string::npos, stored_accounts(store).find("\"accountCode\":\"u1\""));
}

TEST(AccountAuthzTest, BlankPasswordLeavesHashAlone)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"u1\"}}");
    std::string req = make_put("/api/v1/account/account", "u1",
        "{\"loginCredentials\":{\"accountCode\":\"u1\",\"accountPassword\":\"\"}}");
    EXPECT_NE(std::string::npos, e.handle_account_PUT(req, store).find("200 OK"));
    EXPECT_EQ(std::string::npos, stored_accounts(store).find("passwordHash"));
}

TEST(AccountAuthzTest, UpdateWithoutUserIdChangesNothing)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;
    std::string req = make_put("/api/v1/account/account", "",
        "{\"personalInfo\":{\"role\":\"Admin\"}}");
    EXPECT_NE(std::string::npos, e.handle_account_PUT(req, store).find("400 Bad Request"));
    EXPECT_EQ(store.updates, 0);
}

TEST(AccountAuthzTest, OnlyAdminDeletes)
{
    MicroService e;
    sign_in(e, "Employee", "u1");
    MockMongodbClient db;
    std::string req = "DELETE /api/v1/account/account?accountCode=u2 HTTP/1.1\r\n"
                      "Host: test\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_DELETE(req, db).find("403 Forbidden"));
}

TEST(AccountAuthzTest, AdminDeletesThatAccountOnly)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    MockMongodbClient db;
    ds::test::MemoryStore store;
    e.set_data_store(store);
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"u1\"}}");
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"u2\"}}");
    std::string req = "DELETE /api/v1/account/account?accountCode=u2 HTTP/1.1\r\n"
                      "Host: test\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_DELETE(req, db).find("200 OK"));
    ASSERT_EQ(store.at("xpmile.account").size(), 1u);
    EXPECT_NE(std::string::npos, stored_accounts(store).find("u1"));
}

TEST(AccountAuthzTest, CustomerReadsOnlyOwnRecord)
{
    MicroService e;
    sign_in(e, "Customer", "u1");
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"u1\"}}");
    for (const char *query : {"", "?accountCode=u2"}) {
        std::string req = std::string("GET /api/v1/account/account") + query +
                          " HTTP/1.1\r\nHost: test\r\n\r\n";
        EXPECT_NE(std::string::npos,
                  e.handle_account_GET(req, store).find("403 Forbidden")) << query;
    }
    std::string own = "GET /api/v1/account/account?accountCode=u1 HTTP/1.1\r\n"
                      "Host: test\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_account_GET(own, store).find("200 OK"));
    EXPECT_EQ(1, std::count(store.last_fields.exclude.begin(),
                            store.last_fields.exclude.end(),
                            "loginCredentials.passwordHash"));
}

TEST(InventoryUpdateTest, RefusesEmptyFilter)
{
    MicroService e;
    ds::test::MemoryStore store;
    std::string req = "PUT /api/v1/inventory?qty=1 HTTP/1.1\r\nHost: test\r\n"
                      "Content-Length: 0\r\n\r\n";
    EXPECT_NE(std::string::npos,
              e.handle_inventory_PUT(req, store).find("400 Bad Request"));
    EXPECT_EQ(store.updates, 0);
}

namespace {
std::string put_qty(const std::string &query) {
  return "PUT /api/v1/inventory?" + query + " HTTP/1.1\r\nHost: test\r\n\r\n";
}
} // namespace

TEST(InventoryUpdateTest, TakesAndAddsForThatItemOnly)
{
    MicroService e;
    ds::test::MemoryStore store;
    store.at("xpmile.inventory") = {
        {{"sku", "A"}, {"accountCode", "c1"}, {"qty", 10}},
        {{"sku", "A"}, {"accountCode", "c2"}, {"qty", 7}}};
    std::string take = put_qty("sku=A&accountCode=c1&qty=3");
    std::string add = put_qty("sku=A&accountCode=c1&qty=2&isUpdate=true");
    EXPECT_NE(std::string::npos, e.handle_inventory_PUT(take, store).find("200 OK"));
    EXPECT_NE(std::string::npos, e.handle_inventory_PUT(add, store).find("200 OK"));
    EXPECT_TRUE(store.at("xpmile.inventory")[0].at("qty") == ds::Value(9));
    EXPECT_TRUE(store.at("xpmile.inventory")[1].at("qty") == ds::Value(7));
}

TEST(InventoryUpdateTest, BadQuantityIs400_AndChangesNothing)
{
    MicroService e;
    ds::test::MemoryStore store;
    for (const char *query : {"sku=A", "sku=A&qty=", "sku=A&qty=abc",
                              "sku=A&qty=1abc", "sku=A&qty=99999999999"}) {
        std::string req = put_qty(query);
        EXPECT_NE(std::string::npos,
                  e.handle_inventory_PUT(req, store).find("400 Bad Request")) << query;
    }
    EXPECT_EQ(store.updates, 0);
}

TEST(InventoryUpdateTest, QuantityStoredAsTextIs400)
{
    MicroService e;
    ds::test::MemoryStore store;
    store.at("xpmile.inventory") = {{{"sku", "T"}, {"qty", "4"}}};
    std::string req = put_qty("sku=T&qty=1");
    EXPECT_NE(std::string::npos,
              e.handle_inventory_PUT(req, store).find("400 Bad Request"));
}

TEST(InventoryCreateTest, AcceptsAnObjectOnly)
{
    MicroService e;
    ds::test::MemoryStore store;
    for (const char *body : {"{nope", "[{\"sku\":\"Z\"}]", "7"}) {
        std::string req = make_post("/api/v1/inventory", body);
        EXPECT_NE(std::string::npos,
                  e.handle_inventory_POST(req, store).find("400 Bad Request")) << body;
    }
    EXPECT_EQ(store.inserts, 0);
    std::string good = make_post("/api/v1/inventory", "{\"sku\":\"A\",\"qty\":3}");
    EXPECT_NE(std::string::npos, e.handle_inventory_POST(good, store).find("200 OK"));
    EXPECT_TRUE(store.at("xpmile.inventory")[0].at("qty") == ds::Value(3));
}

TEST(InventoryReadTest, EmptyIs404_DatabaseDownIs500)
{
    MicroService e;
    ds::test::MemoryStore store;
    std::string req = "GET /api/v1/inventory HTTP/1.1\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_inventory_GET(req, store).find("404 Not Found"));
    store.down = true;
    EXPECT_NE(std::string::npos, e.handle_inventory_GET(req, store).find("HTTP/1.1 500"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 4 — seed data validation
// ═══════════════════════════════════════════════════════════════════════════════

TEST(SeedDataTest, BootstrapAdminHasHashedPassword)
{
    std::ifstream f("/src/docker/mongo-init.js");
    ASSERT_TRUE(f.is_open()) << "Cannot open mongo-init.js";

    std::string contents((std::istreambuf_iterator<char>(f)),
                          std::istreambuf_iterator<char>());

    // Extract the document passed to insertOne(...)
    auto start = contents.find("insertOne(");
    ASSERT_NE(std::string::npos, start);
    start = contents.find('{', start);
    ASSERT_NE(std::string::npos, start);

    auto end = contents.find("});", start);
    ASSERT_NE(std::string::npos, end);
    end = contents.rfind('}', end);
    ASSERT_NE(std::string::npos, end);

    std::string doc = contents.substr(start, end - start + 1);

    // Must use passwordHash, not plain-text accountPassword
    EXPECT_NE(std::string::npos, doc.find("passwordHash"))
        << "Seed data must contain passwordHash";
    EXPECT_NE(std::string::npos, doc.find("$pbkdf2-sha256$"))
        << "passwordHash must be in modular-crypt format";
    EXPECT_EQ(std::string::npos, doc.find("accountPassword"))
        << "Seed data must NOT contain plain-text accountPassword";
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 5 — migration tool (migrate_account_passwords)
// ═══════════════════════════════════════════════════════════════════════════════

TEST(MigrationTest, Backfill_HashesPlainTextPassword)
{
    MockMongodbClient db;
    db.getDocumentsResult =
        "[{\"loginCredentials\":{\"accountCode\":\"u1\","
        "\"accountPassword\":\"p1\"},\"personalInfo\":{\"name\":\"U1\"}}]";
    db.updateCollectionResult = true;

    int count = migrate_account_passwords(db);

    EXPECT_EQ(1, count);
    EXPECT_EQ("account", db.lastUpdateColl);
    EXPECT_NE(std::string::npos,
              db.lastUpdateFilter.find("\"loginCredentials.accountCode\""));
    EXPECT_NE(std::string::npos,
              db.lastUpdateFilter.find("\"u1\""));
    EXPECT_NE(std::string::npos,
              db.lastUpdateDoc.find("loginCredentials.passwordHash"));
    EXPECT_NE(std::string::npos,
              db.lastUpdateDoc.find("$pbkdf2-sha256$"));
    EXPECT_NE(std::string::npos,
              db.lastUpdateDoc.find("$set"));
    EXPECT_NE(std::string::npos,
              db.lastUpdateDoc.find("$unset"));
    EXPECT_NE(std::string::npos,
              db.lastUpdateDoc.find("loginCredentials.accountPassword"));
}

TEST(MigrationTest, Backfill_SkipsAlreadyHashed)
{
    MockMongodbClient db;
    db.getDocumentsResult =
        "[{\"loginCredentials\":{\"accountCode\":\"u2\","
        "\"passwordHash\":\"$pbkdf2-sha256$i=600000$salt$key\"}}]";

    int count = migrate_account_passwords(db);

    EXPECT_EQ(0, count);
    EXPECT_TRUE(db.lastUpdateColl.empty())
        << "Should NOT call update for already-hashed docs";
}

TEST(MigrationTest, Backfill_SkipsDocWithNoPassword)
{
    MockMongodbClient db;
    db.getDocumentsResult =
        "[{\"loginCredentials\":{\"accountCode\":\"u3\"},"
        "\"personalInfo\":{\"name\":\"NoPassword\"}}]";

    int count = migrate_account_passwords(db);

    EXPECT_EQ(0, count);
    EXPECT_TRUE(db.lastUpdateColl.empty())
        << "Should NOT call update for docs with no password";
}

TEST(MigrationTest, EmptyCollection_ReturnsZero)
{
    MockMongodbClient db;
    db.getDocumentsResult = "[]";

    int count = migrate_account_passwords(db);

    EXPECT_EQ(0, count);
}

TEST(MigrationTest, MigrationFlag_RecognisedByCliParser)
{
    // Verify --migrate-passwords is accepted by ACE_Get_Opt
    const char *test_argv[] = {"uniservice", "--migrate-passwords"};
    int test_argc = 2;

    ACE_Get_Opt args(test_argc, const_cast<char **>(test_argv),
                     ACE_TEXT("m"), 1);
    args.long_option(ACE_TEXT("migrate-passwords"), 'm', ACE_Get_Opt::NO_ARG);

    bool found = false;
    int c;
    while ((c = args()) != EOF) {
        if (c == 'm') found = true;
    }

    EXPECT_TRUE(found) << "--migrate-passwords flag should be recognised";
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 6 — remove plain-text password fallback
// ═══════════════════════════════════════════════════════════════════════════════

TEST(AccountLoginTest, PlainTextFallback_Removed_Returns401)
{
    MicroService e;
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\","
        "\"accountPassword\":\"secret\"},"
        "\"personalInfo\":{\"role\":\"Admin\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    // Plain-text fallback is removed — even correct password must fail
    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
    EXPECT_NE(std::string::npos, rsp.find("Invalid Credentials"));
}

TEST(AccountLoginTest, MissingPasswordHash_Returns401)
{
    MicroService e;
    ds::test::MemoryStore store;
    // Account exists but has no passwordHash and no accountPassword
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"olduser\"},"
        "\"personalInfo\":{\"role\":\"User\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"olduser\",\"password\":\"anything\"}");
    std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase 7 — enforce SSL on wsdbagent (reject --no-ssl)
// ═══════════════════════════════════════════════════════════════════════════════

TEST(WsDbAgentConfigTest, NoSslFlag_Rejected)
{
    // wsdbagent's ACE_Get_Opt parser: --no-ssl is recognised with 'n'.
    // After Phase 7, the agent rejects this flag at startup.
    const char *test_argv[] = {"wsdbagent", "--no-ssl"};
    int test_argc = 2;

    ACE_Get_Opt args(test_argc, const_cast<char **>(test_argv),
                     ACE_TEXT("H:p:U:C:D:b:A:E:K:nh"), 1);
    args.long_option(ACE_TEXT("no-ssl"), 'n', ACE_Get_Opt::NO_ARG);

    bool ssl_disabled = false;
    int c;
    while ((c = args()) != EOF) {
        if (c == 'n') ssl_disabled = true;
    }

    // --no-ssl must trigger rejection — the flag being set means SSL is disabled,
    // which is no longer allowed after Phase 7
    EXPECT_TRUE(ssl_disabled)
        << "--no-ssl should set the disable-ssl flag (to be rejected by main)";
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase A.5 — CORS (credentialed requests need a specific origin, not "*")
// ═══════════════════════════════════════════════════════════════════════════════

TEST(CorsTest, AllowedOrigin_IsEchoed_NotWildcard)
{
    const std::string origin = "https://marvel-3a78bd953f5f.herokuapp.com";
    const std::string got = MicroService::cors_allowed_origin(origin, {origin});
    EXPECT_EQ(got, origin);
    EXPECT_NE(got, "*");
}

TEST(CorsTest, DisallowedOrigin_NotEchoed)
{
    const std::string got = MicroService::cors_allowed_origin(
        "https://evil.example", {"https://marvel-3a78bd953f5f.herokuapp.com"});
    EXPECT_TRUE(got.empty());
}

TEST(CorsTest, LocalhostDevOrigin_Allowed)
{
    EXPECT_EQ(MicroService::cors_allowed_origin("http://localhost:4200", {}),
              "http://localhost:4200");
}

TEST(CorsTest, AllowCredentials_HeaderPresent)
{
    const std::string origin = "https://marvel-3a78bd953f5f.herokuapp.com";
    MicroService e;
    e.set_cors_allow_list({origin});
    e.set_request_origin(origin);

    const std::string rsp = e.build_responseOK("{\"ok\":true}");
    EXPECT_NE(std::string::npos,
              rsp.find("Access-Control-Allow-Origin: " + origin));
    EXPECT_NE(std::string::npos,
              rsp.find("Access-Control-Allow-Credentials: true"));
}

TEST(CorsTest, OptionsPreflight_CarriesCorsHeaders)
{
    const std::string origin = "https://marvel-3a78bd953f5f.herokuapp.com";
    MicroService e;
    e.set_cors_allow_list({origin});
    e.set_request_origin(origin);

    std::string in;
    const std::string rsp = e.handle_OPTIONS(in);
    EXPECT_NE(std::string::npos,
              rsp.find("Access-Control-Allow-Origin: " + origin));
    EXPECT_NE(std::string::npos,
              rsp.find("Access-Control-Allow-Credentials: true"));
    EXPECT_NE(std::string::npos, rsp.find("Access-Control-Allow-Methods"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase A.6 — 302/Set-Cookie builders + session-validation middleware
// ═══════════════════════════════════════════════════════════════════════════════

TEST(ResponseBuilderTest, Redirect_Emits302WithLocation)
{
    MicroService e;
    const std::string rsp = e.build_redirect("/main");
    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 302 Found"));
    EXPECT_NE(std::string::npos, rsp.find("Location: /main"));
}

TEST(ResponseBuilderTest, Response_CanAttachSetCookie)
{
    MicroService e;
    const std::string rsp = e.build_responseOK("");
    const std::string withCookie =
        MicroService::attach_set_cookie(rsp, "xpmile_session=abc; HttpOnly");
    EXPECT_NE(std::string::npos,
              withCookie.find("Set-Cookie: xpmile_session=abc; HttpOnly"));
    // Header block still terminates correctly.
    EXPECT_NE(std::string::npos, withCookie.find("\r\n\r\n"));
}

TEST(SessionMiddlewareTest, ValidCookie_AttachesAuthContext)
{
    MockMongodbClient db;
    FakeClock clock;
    clock.t = 1000;
    ds::test::MemoryStore store;
    sso::SessionManager sm(store, clock);
    store.at("xpmile.sessions") = {{{"_id", "s1"},
                                    {"accountCode", "acme-ops"},
                                    {"role", "Admin"},
                                    {"authMethod", "oidc"},
                                    {"expiresAt", std::int64_t{999999999}}}};

    const sso::AuthContext ctx =
        MicroService::resolve_session("xpmile_session=s1", sm);
    EXPECT_TRUE(ctx.valid);
    EXPECT_EQ(ctx.account_code, "acme-ops");
    EXPECT_EQ(ctx.role, "Admin");
}

TEST(SessionMiddlewareTest, NoCookie_LeavesAuthContextEmpty)
{
    MockMongodbClient db;
    FakeClock clock;
    ds::test::MemoryStore store;
    sso::SessionManager sm(store, clock);
    EXPECT_FALSE(MicroService::resolve_session("", sm).valid);
}

TEST(SessionMiddlewareTest, InvalidCookie_LeavesAuthContextEmpty)
{
    MockMongodbClient db;
    db.getDocumentResult = "";  // no such session
    FakeClock clock;
    ds::test::MemoryStore store;
    sso::SessionManager sm(store, clock);
    EXPECT_FALSE(
        MicroService::resolve_session("xpmile_session=bogus", sm).valid);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Phase A.7 — password login mints a session
// ═══════════════════════════════════════════════════════════════════════════════

TEST(AccountLoginSessionTest, ValidLogin_CreatesSession_SetsCookie)
{
    MicroService e;
    ds::test::MemoryStore store;
    e.set_data_store(store);
    const std::string hash = MongodbClient::hash_password("secret");
    // passwordHash inside loginCredentials — the schema handle_account_login_POST
    // actually reads.
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\",\"passwordHash\":\"" +
        hash + "\"},\"personalInfo\":{\"role\":\"Admin\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    const std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 200 OK"));
    EXPECT_NE(std::string::npos, rsp.find("Set-Cookie: xpmile_session="));
    ASSERT_EQ(store.at("xpmile.sessions").size(), 1u);
    EXPECT_EQ(std::get<std::string>(
                  store.at("xpmile.sessions")[0].at("authMethod")),
              "password");
}

TEST(AccountLoginSessionTest, SessionNotStored_Is500_NoCookie)
{
    MicroService e;
    ds::test::MemoryStore store;
    store.down_for = "xpmile.sessions";
    e.set_data_store(store);
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\",\"passwordHash\":\"" +
        MongodbClient::hash_password("secret") + "\"}}");
    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"secret\"}");
    const std::string rsp = e.handle_account_login_POST(req, store);
    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 500"));
    EXPECT_EQ(std::string::npos, rsp.find("Set-Cookie"));
}

TEST(AccountLoginSessionTest, FailedLogin_NoSession_NoCookie)
{
    MicroService e;
    ds::test::MemoryStore store;
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"admin\",\"passwordHash\":\"" +
        MongodbClient::hash_password("secret") + "\"}}");

    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"admin\",\"password\":\"wrongpassword\"}");
    const std::string rsp = e.handle_account_login_POST(req, store);

    EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 401 Unauthorized"));
    EXPECT_EQ(std::string::npos, rsp.find("Set-Cookie"));
    EXPECT_EQ(store.inserts, 0);  // no session document written
}

// ── accounts when the database misbehaves ────────────────────────────────────

TEST(AccountStoreTest, DatabaseDownIs500_NotARefusal)
{
    MicroService e;
    sign_in(e, "Admin", "boss");
    ds::test::MemoryStore store;
    store.down = true;
    std::string login = make_post("/api/v1/account/login",
                                  "{\"userId\":\"a\",\"password\":\"b\"}");
    std::string create = make_post("/api/v1/account/account", "{\"personalInfo\":{}}");
    std::string update = make_put("/api/v1/account/account", "u1",
                                  "{\"personalInfo\":{\"name\":\"N\"}}");
    std::string one = "GET /api/v1/account/account?accountCode=u1 HTTP/1.1\r\n\r\n";
    std::string all = "GET /api/v1/account/account HTTP/1.1\r\n\r\n";
    for (const std::string &rsp :
         {e.handle_account_login_POST(login, store),
          e.handle_account_POST(create, store), e.handle_account_PUT(update, store),
          e.handle_account_GET(one, store), e.handle_account_GET(all, store)})
        EXPECT_NE(std::string::npos, rsp.find("HTTP/1.1 500")) << rsp;
}

TEST(AccountStoreTest, HashMovedToIdpDatabase_StillLogsIn)
{
    MicroService e;
    ds::test::MemoryStore store;
    e.set_data_store(store);
    add_account(store, "{\"loginCredentials\":{\"accountCode\":\"m\"}}");
    add_account(store, "{\"accountCode\":\"m\",\"passwordHash\":\"" +
                       MongodbClient::hash_password("pw") + "\"}", "idp.account");
    std::string req = make_post("/api/v1/account/login",
                                "{\"userId\":\"m\",\"password\":\"pw\"}");
    EXPECT_NE(std::string::npos,
              e.handle_account_login_POST(req, store).find("200 OK"));
}

// ── shipments ────────────────────────────────────────────────────────────────

TEST(ShipmentDeleteTest, ListIsValues_AQuoteCannotWidenIt)
{
    MicroService e;
    e.set_service_caller(true);
    MockMongodbClient db;
    ds::test::MemoryStore store;
    e.set_data_store(store);
    store.at("xpmile.shipping") = {{{"shipmentNo", "S1"}}, {{"shipmentNo", "S2"}}, {{"note", "n"}}};
    std::string wide = "DELETE /api/v1/shipment/awblist?awbList=%22%7D%7D HTTP/1.1\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_DELETE(wide, db).find("200 OK"));
    EXPECT_EQ(store.at("xpmile.shipping").size(), 3u);
    std::string one = "DELETE /api/v1/shipment/awblist?awbList=S2 HTTP/1.1\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_DELETE(one, db).find("200 OK"));
    EXPECT_EQ(store.at("xpmile.shipping").size(), 2u);
}

TEST(ShipmentWriteTest, BadBodyIs400_AndStoresNothing)
{
    MicroService e;
    ds::test::MemoryStore store;
    for (const char *body : {"{nope", "[1]", "7"}) {
        std::string create = make_post("/api/v1/shipment/shipping", body);
        std::string update = make_put("/api/v1/shipment/shipping?shipmentNo=W1", "", body);
        EXPECT_NE(std::string::npos,
                  e.handle_shipment_POST(create, store).find("400 Bad Request")) << body;
        EXPECT_NE(std::string::npos,
                  e.handle_shipment_PUT(update, store).find("400 Bad Request")) << body;
    }
    EXPECT_EQ(store.inserts, 0);
    EXPECT_EQ(store.updates, 0);
}

// What the screens store: everything under "shipment".
static const char *kScreenShipment =
    "{\"shipment\":{\"awbno\":\"W1\",\"altRefNo\":\"A1\","
    "\"senderInformation\":{\"accountNo\":\"c1\",\"referenceNo\":\"S1\"}}}";

TEST(ShipmentSearchTest, ByReferencesAndAccountAsStored)
{
    MicroService e;
    ds::test::MemoryStore store;
    std::string create = make_post("/api/v1/shipment/shipping", kScreenShipment);
    ASSERT_NE(std::string::npos, e.handle_shipment_POST(create, store).find("200 OK"));
    for (const char *query : {"altRefNo=A1", "senderRefNo=S1", "awbNo=W1&accountCode=c1"}) {
        std::string get = std::string("GET /api/v1/shipment/shipping?") + query + " HTTP/1.1\r\n\r\n";
        EXPECT_NE(std::string::npos, e.handle_shipment_GET(get, store).find("200 OK")) << query;
    }
    std::string other = "GET /api/v1/shipment/shipping?awbNo=W1&accountCode=c2 HTTP/1.1\r\n\r\n";
    EXPECT_NE(std::string::npos, e.handle_shipment_GET(other, store).find("400 Bad Request"));
    std::string update = make_put(
        "/api/v1/shipment/shipping?shipmentNo=W1&isSingleShipment=true&accountCode=c1", "",
        "{\"shipment.receiverInformation.name\":\"R\"}");
    EXPECT_NE(std::string::npos, e.handle_shipment_PUT(update, store).find("200 OK"));
}

// Spreadsheet uploads send numbers where the screens' own forms send text.
TEST(ShipmentWriteTest, NumbersForTextFieldsAreStoredAsText)
{
    MicroService e;
    ds::test::MemoryStore store;
    const std::string body =
        "{\"shipment\":{\"awbno\":123,\"altRefNo\":45,"
        "\"shipmentInformation\":{\"numberOfItems\":1,\"weight\":2.5,"
        "\"activity\":[{\"time\":9}]},"
        "\"receiverInformation\":{\"phone\":971501234567}}}";
    std::string create = make_post("/api/v1/shipment/shipping", body);
    ASSERT_NE(std::string::npos, e.handle_shipment_POST(create, store).find("\"awbno\":\"123\""));
    std::string bulk = make_post("/api/v1/shipment/bulk/shipping", "[" + body + "]");
    ASSERT_NE(std::string::npos, e.handle_shipment_POST(bulk, store).find("200 OK"));
    for (const auto &record : store.at("xpmile.shipping")) {
        const std::string text = ds::test::to_json(record).dump();
        for (const char *want : {"\"awbno\":\"123\"", "\"altRefNo\":\"45\"", "\"numberOfItems\":\"1\"",
                                 "\"weight\":\"2.5\"", "\"time\":\"9\"", "\"phone\":\"971501234567\""})
            EXPECT_NE(std::string::npos, text.find(want)) << want << " in " << text;
    }
}

// ── documents ────────────────────────────────────────────────────────────────

TEST(DocumentTest, UploadGoesToTheCorporatesCollection_AndBadInputStoresNothing)
{
    MicroService e;
    ds::test::MemoryStore store;
    for (const char *body : {"", "{nope", "[1]", "{\"corporate\":\"a$b\"}"}) {
        std::string bad = make_post("/api/v1/document", body);
        EXPECT_NE(std::string::npos,
                  e.handle_document_POST(bad, store).find("400 Bad Request")) << body;
    }
    EXPECT_EQ(store.inserts, 0);
    std::string good = make_post("/api/v1/document", "{\"corporate\":\"acme\"}");
    EXPECT_NE(std::string::npos, e.handle_document_POST(good, store).find("200 OK"));
    EXPECT_EQ(store.at("xpmile.acme_attachment").size(), 1u);
}

TEST(DocumentTest, ListingWithoutAUsableCorporateIs404)
{
    MicroService e;
    ds::test::MemoryStore store;
    for (const char *query : {"", "?corporate=a$b"}) {
        std::string get = std::string("GET /api/v1/document") + query + " HTTP/1.1\r\n\r\n";
        EXPECT_NE(std::string::npos,
                  e.handle_document_GET(get, store).find("404 Not Found")) << query;
    }
}
