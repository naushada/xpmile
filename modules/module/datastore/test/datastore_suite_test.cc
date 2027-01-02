// Behaviour every IDataStore must have (spec section 8). Runs against a real
// database; SqlStore will run the same tests.
#include "mongo_store.hpp"
#include "postgres.hpp"
#include "schema_dir.hpp"
#include "sql_store.hpp"
#include "validating_store.hpp"
#include "sso_config.hpp"
#include "sso_provisioning.hpp"
#include "sso_session.hpp"
#include "wire.hpp"
#include "ws_store.hpp"

#include <atomic>
#include <cstdlib>
#include <set>
#include <thread>

#include <gtest/gtest.h>
#include <libpq-fe.h>

namespace {

using ds::Change;
using ds::Document;
using ds::Filter;
using ds::Status;
using ds::Value;

MongodbClient *client() {
  static MongodbClient *c = []() -> MongodbClient * {
    const char *uri = std::getenv("XPMILE_TEST_MONGO_URI");
    return uri ? new MongodbClient(uri) : nullptr;
  }();
  return c;
}

/// Stands in for the WebSocket and the agent: WsStore -> envelope -> MongoStore.
class Loopback : public IWsDispatcher {
public:
  explicit Loopback(ds::IDataStore &agent) : m_agent(agent) {}
  std::vector<std::uint8_t>
  dispatch(const std::vector<std::uint8_t> &bson) override {
    dbproto::DbRequest req;
    dbproto::DbResponse rsp;
    if (dbproto::parse_request(bson, req) && req.op == DbOp::STORE) {
      rsp.reqid = req.reqid;
      rsp.ok = true;
      rsp.data = ds::wire::serve(m_agent, req.doc);
    }
    return dbproto::build_response(rsp);
  }

private:
  ds::IDataStore &m_agent;
};

enum class Backend { Direct, Remote, Sql };

/// PostgreSQL needs a schema: every field the tests below use.
const char *kSqlFields = R"lua(
  name = { type = 'string' }, s = { type = 'string' }, code = { type = 'string' },
  x = { type = 'int' }, n = { type = 'int' }, i = { type = 'int' }, g = { type = 'int' },
  extra = { type = 'int' }, keep = { type = 'int' }, drop = { type = 'int' },
  b = { type = 'bool' }, consumed = { type = 'bool' },
  f = { type = 'json' }, a = { type = 'json' },
  t = { type = 'timestamp' }, d = { type = 'decimal' }, y = { type = 'bytes' },
  o = { type = 'object', fields = {
    k = { type = 'string' }, x = { type = 'int' }, y = { type = 'int' } } },
)lua";

class DataStore : public ::testing::TestWithParam<Backend> {
protected:
  /// A collection named after the test, with empty tables.
  void set_up_sql(const std::string &name) {
    const char *uri = std::getenv("XPMILE_TEST_SQL_URI");
    if (!uri)
      GTEST_SKIP() << "XPMILE_TEST_SQL_URI is not set";
    const auto schema = ds::load_schema(
        "return { collection = '" + name + "', namespace = 'xpmile', version = 1, fields = {" +
            kSqlFields + "log = { type = 'array', of = 'string', table = '" + name + "_log' }," +
            "ids = { type = 'array', table = '" + name + "_ids', fields = {" +
            "  p = { type = 'string' }, s = { type = 'string' } } } } }",
        "suite.lua");
    ASSERT_TRUE(schema.ok()) << schema.error;
    const auto counters = ds::load_schema(
        "return { collection = 'counters', namespace = 'xpmile', version = 1,"
        " fields = { seq = { type = 'int' } } }",
        "counters.lua");
    schemas = {{"xpmile." + name, schema.value}, {"xpmile.counters", counters.value}};
    PGconn *db = PQconnectdb(uri);
    PQclear(PQexec(db, "DROP SCHEMA IF EXISTS xpmile CASCADE"));
    PQfinish(db);
    const auto tables = sqldb::store_tables(schemas);
    ASSERT_TRUE(tables.ok()) << tables.error;
    const auto applied = sqldb::apply_database(uri, tables.value, dialect);
    ASSERT_TRUE(applied.ok()) << applied.error;
    store = std::make_unique<sqldb::SqlStore>(uri, schemas, dialect);
    c = {"xpmile", name};
  }

  void SetUp() override {
    std::string name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
    name = name.substr(0, name.find('/'));
    if (GetParam() == Backend::Sql) {
      set_up_sql(name);
      return;
    }
    // Failing, not skipping: a silent skip would pass CI without testing.
    ASSERT_NE(nullptr, client()) << "set XPMILE_TEST_MONGO_URI";
    direct = std::make_unique<ds::MongoStore>(*client());
    if (GetParam() == Backend::Remote) {
      loopback = std::make_unique<Loopback>(*direct);
      store = std::make_unique<ds::WsStore>(*loopback);
    } else {
      store = std::make_unique<ds::MongoStore>(*client());
    }
    c = {"datastore_test", name};
    store->remove(c, Filter::all());
  }
  std::string add(const Document &d) {
    const auto r = store->insert_one(c, d);
    EXPECT_TRUE(r.ok()) << r.error;
    return r.value;
  }
  std::size_t count(const Filter &f) { return store->find_many(c, f).value.size(); }

  sqldb::PostgresDialect dialect;
  ds::Schemas schemas;
  std::unique_ptr<ds::IDataStore> direct;
  std::unique_ptr<Loopback> loopback;
  std::unique_ptr<ds::IDataStore> store;
  ds::Collection c;
};

TEST_P(DataStore, InsertGivesATextIdAndFindsIt) {
  const auto id = add({{"name", "a"}});
  ASSERT_FALSE(id.empty());
  const auto r = store->find_one(c, Filter{}.equals("_id", id));
  ASSERT_TRUE(r.ok()) << r.error;
  EXPECT_EQ(Value(id), r.value.at("_id"));
  EXPECT_EQ(Value("a"), r.value.at("name"));
}

TEST_P(DataStore, NoMatchIsEmptyNotAnError) {
  EXPECT_EQ(Status::NotFound, store->find_one(c, Filter{}.equals("x", 1)).status);
  const auto many = store->find_many(c, Filter{}.equals("x", 1));
  EXPECT_EQ(Status::Ok, many.status);
  EXPECT_TRUE(many.value.empty());
}

TEST_P(DataStore, TypesSurviveTheRoundTrip) {
  const Document d = {{"b", true},
                      {"i", std::int64_t{1} << 40},
                      {"f", 1.5},
                      {"s", "text"},
                      {"t", ds::Timestamp{1700000000123}},
                      {"d", ds::Decimal{"12.50"}},
                      {"y", ds::Bytes{{0, 1, 255}}},
                      {"a", ds::Array{1, "two", nullptr}},
                      {"o", Document{{"k", "v"}}}};
  const auto id = add(d);
  auto r = store->find_one(c, Filter{}.equals("_id", id));
  ASSERT_TRUE(r.ok()) << r.error;
  r.value.erase("_id");
  EXPECT_TRUE(d == r.value);
}

TEST_P(DataStore, Conditions) {
  add({{"n", 1}, {"s", "a"}});
  add({{"n", 2}, {"s", "b"}, {"extra", 1}});
  add({{"n", 3}});
  EXPECT_EQ(2u, count(Filter{}.one_of("n", {1, 3})));
  EXPECT_EQ(0u, count(Filter{}.one_of("n", {})));
  EXPECT_EQ(1u, count(Filter{}.at_least("n", 2).at_most("n", 2)));
  EXPECT_EQ(2u, count(Filter{}.not_equal("s", "a"))); // missing counts
  EXPECT_EQ(2u, count(Filter{}.absent("extra")));
}

TEST_P(DataStore, ArrayConditions) {
  add({{"ids", ds::Array{Document{{"p", "g"}, {"s", "1"}},
                         Document{{"p", "h"}, {"s", "2"}}}}});
  // different elements satisfy separate conditions, but not one element
  EXPECT_EQ(1u, count(Filter{}.equals("ids.p", "g").equals("ids.s", "2")));
  EXPECT_EQ(0u, count(Filter{}.element("ids", Filter{}.equals("p", "g").equals("s", "2"))));
  EXPECT_EQ(1u, count(Filter{}.element("ids", Filter{}.equals("p", "h").equals("s", "2"))));
  EXPECT_EQ(0u, count(Filter{}.not_equal("ids.p", "g")));
}

TEST_P(DataStore, SelectedFields) {
  add({{"keep", 1}, {"drop", 2}, {"o", Document{{"x", 1}, {"y", 2}}}});
  auto only = store->find_one(c, {}, {{"keep", "o.x"}, {}});
  ASSERT_TRUE(only.ok()) << only.error;
  EXPECT_EQ(0u, only.value.count("drop"));
  EXPECT_TRUE((Document{{"x", 1}} == std::get<Document>(only.value.at("o"))));
  auto without = store->find_one(c, {}, {{}, {"drop"}});
  ASSERT_TRUE(without.ok()) << without.error;
  EXPECT_EQ(0u, without.value.count("drop"));
  EXPECT_EQ(1u, without.value.count("keep"));
  EXPECT_EQ(Status::Invalid, store->find_one(c, {}, {{"a"}, {"b"}}).status);
}

TEST_P(DataStore, UpdateChangesAllMatching) {
  add({{"g", 1}, {"o", Document{{"x", 1}, {"y", 2}}}});
  add({{"g", 1}});
  add({{"g", 2}});
  const auto r = store->update(c, Filter{}.equals("g", 1),
                               Change{}.set("o.x", 9).increment("n", 2).append("log", "e"));
  ASSERT_TRUE(r.ok()) << r.error;
  EXPECT_EQ(2u, r.value);
  EXPECT_EQ(2u, count(Filter{}.equals("o.x", 9).equals("n", 2).equals("log", "e")));
  EXPECT_EQ(1u, count(Filter{}.equals("o.y", 2))); // sibling field untouched
}

TEST_P(DataStore, EmptyFilterNeedsToBeExplicit) {
  add({{"n", 1}});
  EXPECT_EQ(Status::Invalid, store->update(c, {}, Change{}.set("n", 2)).status);
  EXPECT_EQ(Status::Invalid, store->remove(c, {}).status);
  EXPECT_EQ(1u, count(Filter{}.equals("n", 1)));
  EXPECT_EQ(1u, store->update(c, Filter::all(), Change{}.set("n", 2)).value);
  EXPECT_EQ(1u, store->remove(c, Filter::all()).value);
}

TEST_P(DataStore, InsertManyKeepsGoingPastADuplicate) {
  const auto r = store->insert_many(
      c, {{{"_id", "a"}}, {{"_id", "a"}}, {{"_id", "b"}}});
  EXPECT_EQ(2u, r.value);
  EXPECT_EQ(2u, count({}));
  EXPECT_EQ(Status::Invalid, store->insert_one(c, {{"_id", "a"}}).status);
}

TEST_P(DataStore, OnlyOneCallerClaims) {
  const auto id = add({{"code", "x"}});
  std::atomic<int> winners{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < 20; ++i)
    threads.emplace_back([&] {
      const auto r = store->claim_once(c, id);
      if (r.ok() && r.value) ++winners;
    });
  for (auto &t : threads) t.join();
  EXPECT_EQ(1, winners.load());
  EXPECT_FALSE(store->claim_once(c, "missing").value);
}

TEST_P(DataStore, NumbersNeverRepeat) {
  std::vector<std::string> got(20);
  std::vector<std::thread> threads;
  for (int i = 0; i < 20; ++i)
    threads.emplace_back([&, i] { got[i] = store->next_number("T").value; });
  for (auto &t : threads) t.join();
  const std::set<std::string> unique(got.begin(), got.end());
  EXPECT_EQ(20u, unique.size());
  EXPECT_EQ(10u, got[0].size()); // "T" and nine digits
}

TEST_P(DataStore, Files) {
  const std::vector<std::uint8_t> data = {1, 2, 3, 0, 4};
  const auto id = store->put_file("datastore-test.bin", "application/x", data);
  ASSERT_TRUE(id.ok()) << id.error;
  EXPECT_EQ(data, store->get_file("datastore-test.bin").value);
  EXPECT_EQ(data, store->get_file_by_id(id.value).value);
  EXPECT_TRUE(store->remove_file(id.value).value);
  EXPECT_EQ(Status::NotFound, store->get_file_by_id(id.value).status);
}

INSTANTIATE_TEST_SUITE_P(Stores, DataStore,
                         ::testing::Values(Backend::Direct, Backend::Remote, Backend::Sql),
                         [](const auto &info) {
                           return info.param == Backend::Sql      ? "Sql"
                                  : info.param == Backend::Remote ? "Remote"
                                                                  : "Direct";
                         });

} // namespace

// Sessions written by the previous version must stay valid after an upgrade.
TEST(SessionUpgrade, OldRecordsAreStillRead) {
  ASSERT_NE(nullptr, client());
  client()->set_database("upgrade_test");
  ds::MongoStore store(*client());
  const ds::Collection sessions{"xpmile", "sessions"};
  store.remove(sessions, ds::Filter::all());
  client()->create_document(
      "upgrade_test", "sessions",
      R"({"_id":"old","accountCode":"acme","role":"Admin","authMethod":"oidc",)"
      R"("createdAt":1700000000,"lastSeenAt":1700000000,"expiresAt":2000000000})");

  sso::SystemClock clock;
  sso::SessionManager sm(store, clock);
  const sso::AuthContext ctx = sm.lookup("old");
  EXPECT_TRUE(ctx.valid);
  EXPECT_EQ("acme", ctx.account_code);
  EXPECT_EQ(sso::AuthMethod::Oidc, ctx.auth_method);

  sm.revoke("old");
  EXPECT_EQ(ds::Status::NotFound,
            store.find_one(sessions, ds::Filter{}.equals("_id", "old")).status);
}

// Single sign-on on a real database: accounts and configuration written by the
// previous version (and by the admin console) are still found.
TEST(SsoUpgrade, OldAccountsAndConfigAreStillRead) {
  ASSERT_NE(nullptr, client());
  client()->set_database("sso_upgrade_test");
  ds::MongoStore store(*client());
  store.remove({"xpmile", "account"}, ds::Filter::all());
  store.remove({"xpmile", "sso_config"}, ds::Filter::all());
  client()->create_document(
      "sso_upgrade_test", "account",
      R"({"loginCredentials":{"accountCode":"linked","passwordHash":"h"},)"
      R"("personalInfo":{"role":"Employee","email":"l@corp.test"},)"
      R"("ssoIdentities":[{"provider":"other","subject":"s1"},{"provider":"p","subject":"s2"}]})");
  client()->create_document(
      "sso_upgrade_test", "account",
      R"({"loginCredentials":{"accountCode":"mail"},)"
      R"("personalInfo":{"role":"Admin","email":"m@corp.test"}})");

  sso::ProviderConfig provider;
  provider.id = "p";
  sso::IdentityClaims claims;
  claims.subject = "s2";
  EXPECT_EQ("linked", sso::resolve_account(store, provider, claims).account_code);

  // provider and subject must be on the same identity
  claims.subject = "s1";
  claims.email = "M@corp.test";
  claims.email_verified = true;
  const sso::ResolvedAccount by_mail = sso::resolve_account(store, provider, claims);
  EXPECT_EQ("mail", by_mail.account_code);
  EXPECT_EQ("Admin", by_mail.role);
  claims.email = "nobody@corp.test";
  EXPECT_EQ("mail", sso::resolve_account(store, provider, claims).account_code);

  client()->create_document("sso_upgrade_test", "sso_config",
      R"({"publicBaseUrl":"https://app.test","providers":[]})");
  const auto config = store.find_one({"xpmile", "sso_config"}, ds::Filter::all(),
                                     {{}, {"_id"}});
  ASSERT_TRUE(config.ok()) << config.error;
  sso::SsoConfig parsed;
  std::string error;
  EXPECT_TRUE(sso::parse_sso_config(ds::mongo_json(config.value), parsed, error))
      << error;
  EXPECT_EQ("https://app.test", parsed.public_base_url);
}

namespace {

/// An agent from before documents had operations of their own.
class OldAgent : public Loopback {
public:
  using Loopback::Loopback;
  std::vector<std::uint8_t> dispatch(const std::vector<std::uint8_t> &bson) override {
    dbproto::DbRequest req;
    if (dbproto::parse_request(bson, req) &&
        std::get<std::string>(ds::mongo_decode(req.doc).at("op")) == "add_document") {
      dbproto::DbResponse rsp;
      rsp.reqid = req.reqid;
      rsp.ok = true;
      rsp.data = ds::mongo_encode({{"status", static_cast<int>(Status::Invalid)},
                                   {"error", "bad request"},
                                   {"value", nullptr}});
      return dbproto::build_response(rsp);
    }
    return Loopback::dispatch(bson);
  }
};

} // namespace

// Server -> schema check -> WsStore -> agent -> PostgreSQL.
TEST(RemoteDocuments, ReachTheDocumentTableThroughTheAgent) {
  const char *uri = std::getenv("XPMILE_TEST_SQL_URI");
  if (!uri)
    GTEST_SKIP() << "XPMILE_TEST_SQL_URI is not set";
  const auto schemas = ds::load_schema_dir(XPMILE_SCHEMA_DIR);
  ASSERT_TRUE(schemas.ok()) << schemas.error;
  PGconn *db = PQconnectdb(uri);
  PQclear(PQexec(db, "DROP SCHEMA IF EXISTS xpmile CASCADE; DROP SCHEMA IF EXISTS idp CASCADE"));
  PQfinish(db);
  const sqldb::PostgresDialect dialect;
  const auto tables = sqldb::store_tables(schemas.value);
  ASSERT_TRUE(sqldb::apply_database(uri, tables.value, dialect).ok());

  sqldb::SqlStore sql(uri, schemas.value, dialect);
  Loopback loopback(sql);
  ds::WsStore remote(loopback);
  ds::ValidatingStore store(remote, schemas.value, ds::ValidatingStore::Mode::Report,
                            [](const std::string &) {});
  ds::IDataStore &server = store;
  const auto added = server.add_document("acme", {{"corporate", "acme"}, {"file", "f"}});
  ASSERT_TRUE(added.ok()) << added.error;
  const auto kept = server.find_many({"xpmile", "document"}, Filter{}.equals("corporate", "acme"));
  ASSERT_TRUE(kept.ok()) << kept.error;
  EXPECT_EQ(1u, kept.value.size());
  const auto listed = server.find_documents("acme", Filter{}.equals("corporate", "acme"));
  EXPECT_TRUE(listed.ok()) << listed.error;
  EXPECT_TRUE(listed.value.empty()); // uploads are not listed
}

TEST(RemoteDocuments, AnOlderAgentStillStoresThem) {
  ASSERT_NE(nullptr, client()) << "set XPMILE_TEST_MONGO_URI";
  ds::MongoStore mongo(*client());
  mongo.remove({"xpmile", "oldco_attachment"}, Filter::all());
  OldAgent agent(mongo);
  ds::WsStore remote(agent);
  const auto added = remote.add_document("oldco", {{"file", "f"}});
  ASSERT_TRUE(added.ok()) << added.error;
  EXPECT_EQ(1u, mongo.find_many({"xpmile", "oldco_attachment"}, Filter::all()).value.size());
}
