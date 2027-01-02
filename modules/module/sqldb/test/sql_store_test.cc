// SqlStore on the shipped schemas. The behaviour every store shares is in
// datastore/test/datastore_suite_test.cc; this is what only records with
// nested objects and arrays show. Needs XPMILE_TEST_SQL_URI.
#include "postgres.hpp"
#include "schema_dir.hpp"
#include "sql_store.hpp"

#include <gtest/gtest.h>
#include <libpq-fe.h>

#include <atomic>
#include <cstdlib>
#include <thread>

namespace {

using ds::Array;
using ds::Change;
using ds::Document;
using ds::Filter;
using ds::Status;
using ds::Value;

const ds::Collection kShipping{"xpmile", "shipping"};
const ds::Collection kAccount{"xpmile", "account"};

class SqlStoreShipped : public ::testing::Test {
protected:
  void SetUp() override {
    const char *env = std::getenv("XPMILE_TEST_SQL_URI");
    if (!env)
      GTEST_SKIP() << "XPMILE_TEST_SQL_URI is not set";
    PGconn *db = PQconnectdb(env);
    PQclear(PQexec(db, "DROP SCHEMA IF EXISTS idp CASCADE; DROP SCHEMA IF EXISTS xpmile CASCADE"));
    PQfinish(db);
    const auto loaded = ds::load_schema_dir(XPMILE_SCHEMA_DIR);
    ASSERT_TRUE(loaded.ok()) << loaded.error;
    schemas = loaded.value;
    const auto tables = sqldb::store_tables(schemas);
    ASSERT_TRUE(tables.ok()) << tables.error;
    const auto applied = sqldb::apply_database(env, tables.value, dialect);
    ASSERT_TRUE(applied.ok()) << applied.error;
    store = std::make_unique<sqldb::SqlStore>(env, schemas, dialect);
  }

  static Document activity(const char *event) { return {{"event", event}, {"notes", "n"}}; }

  static Document shipment(const char *awb) {
    return {{"shipment",
             Document{{"awbno", awb},
                      {"senderInformation", Document{{"accountNo", "acme"}, {"city", "Pune"}}},
                      {"shipmentInformation",
                       Document{{"weight", "2"},
                                {"activity", Array{activity("Created")}}}}}}};
  }

  Document read(const ds::Collection &c, const std::string &id) {
    auto r = store->find_one(c, Filter{}.equals("_id", id));
    EXPECT_TRUE(r.ok()) << r.error;
    return r.value;
  }

  sqldb::PostgresDialect           dialect;
  ds::Schemas                      schemas;
  std::unique_ptr<sqldb::SqlStore> store;
};

TEST_F(SqlStoreShipped, NestedRecordsComeBackAsTheyWentIn) {
  auto sent = shipment("A1");
  const auto id = store->insert_one(kShipping, sent);
  ASSERT_TRUE(id.ok()) << id.error;
  sent.emplace("_id", id.value);
  EXPECT_TRUE(read(kShipping, id.value) == sent);
}

TEST_F(SqlStoreShipped, AppendsInOrderAndReturnsEveryRecordsOwnRows) {
  store->insert_one(kShipping, shipment("A1"));
  store->insert_one(kShipping, shipment("A2"));
  const auto r = store->update(
      kShipping,
      Filter{}.one_of("shipment.awbno", {"A1"})
          .not_equal("shipment.shipmentInformation.activity.event", "Proof of Delivery"),
      Change{}.append("shipment.shipmentInformation.activity", activity("Proof of Delivery")));
  ASSERT_TRUE(r.ok()) << r.error;
  EXPECT_EQ(1u, r.value);

  const auto all = store->find_many(kShipping, Filter::all(),
                                    {{"shipment.shipmentInformation.activity.event"}, {}});
  ASSERT_EQ(2u, all.value.size());
  std::size_t events = 0;
  for (const auto &record : all.value) {
    const auto &info = std::get<Document>(
        std::get<Document>(record.at("shipment")).at("shipmentInformation"));
    const auto &list = std::get<Array>(info.at("activity"));
    EXPECT_TRUE(std::get<Document>(list[0]) == (Document{{"event", "Created"}}));
    events += list.size();
  }
  EXPECT_EQ(3u, events);
}

// MongoDB checks and changes one record in one step; so must this. The row is
// locked from outside until both callers are waiting for it.
TEST_F(SqlStoreShipped, OnlyOneCallerAppendsWhatIsNotThereYet) {
  store->insert_one(kShipping, shipment("A1"));
  PGconn *holder = PQconnectdb(std::getenv("XPMILE_TEST_SQL_URI"));
  PQclear(PQexec(holder, "BEGIN; SELECT 1 FROM xpmile.shipping FOR UPDATE"));

  std::atomic<int> winners{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < 2; ++i)
    threads.emplace_back([&] {
      const auto r = store->update(
          kShipping,
          Filter{}.equals("shipment.awbno", "A1")
              .not_equal("shipment.shipmentInformation.activity.event", "Done"),
          Change{}.append("shipment.shipmentInformation.activity", activity("Done")));
      EXPECT_TRUE(r.ok()) << r.error;
      winners += static_cast<int>(r.value);
    });
  std::this_thread::sleep_for(std::chrono::seconds(1));
  PQclear(PQexec(holder, "COMMIT"));
  PQfinish(holder);
  for (auto &t : threads)
    t.join();
  EXPECT_EQ(1, winners.load());
}

TEST_F(SqlStoreShipped, SettingAnObjectReplacesAllOfIt) {
  const auto id = store->insert_one(kShipping, shipment("A1")).value;
  const auto r = store->update(
      kShipping, Filter{}.equals("_id", id),
      Change{}.set("shipment.senderInformation", Document{{"accountNo", "other"}}));
  ASSERT_TRUE(r.ok()) << r.error;
  const auto d = read(kShipping, id);
  EXPECT_TRUE(std::get<Document>(std::get<Document>(d.at("shipment")).at("senderInformation")) ==
              (Document{{"accountNo", "other"}}));
}

TEST_F(SqlStoreShipped, KeepsTheSchemasRules) {
  Document account{{"loginCredentials", Document{{"accountCode", "acme"}}},
                   {"personalInfo", Document{{"role", "Employee"}, {"email", "A@X.Test"}}}};
  ASSERT_TRUE(store->insert_one(kAccount, account).ok());
  EXPECT_EQ(Status::Invalid, store->insert_one(kAccount, account).status); // accountCode is unique
  EXPECT_TRUE(store->find_one(kAccount, Filter{}.equals("personalInfo.email", "a@x.test")).ok());
  EXPECT_EQ(Status::Invalid, store->find_one(kAccount, Filter{}.equals("nope", 1)).status);
  EXPECT_EQ(Status::Invalid,
            store->update(kAccount, Filter::all(), Change{}.set("personalInfo.role", "Root")).status);
  EXPECT_EQ(Status::Invalid, store->insert_one(kAccount, {}).status); // required fields
}

// A failed change leaves the record, and its arrays, as they were.
TEST_F(SqlStoreShipped, AChangeIsAllOrNothing) {
  store->insert_one(kShipping, shipment("A1"));
  const auto second = store->insert_one(kShipping, shipment("A2")).value;
  const auto r = store->update(
      kShipping, Filter{}.equals("_id", second),
      Change{}.set("shipment.shipmentInformation.activity", Array{})
          .set("shipment.awbno", "A1"));
  EXPECT_EQ(Status::Invalid, r.status);
  const auto d = read(kShipping, second);
  const auto &info = std::get<Document>(
      std::get<Document>(d.at("shipment")).at("shipmentInformation"));
  EXPECT_EQ(1u, info.count("activity"));
}

TEST_F(SqlStoreShipped, DocumentsOfEveryCompanyShareOneTable) {
  const Document sent{{"corporate", "acme"}, {"userId", "u1"}, {"file", "f1"},
                      {"data", "x"}, {"pages", 2}};
  ASSERT_TRUE(store->add_document("acme", sent).ok());
  ASSERT_TRUE(store->add_document("other", {{"corporate", "other"}}).ok());
  ASSERT_TRUE(store->insert_one({"xpmile", "document"},
                                {{"corporate", "acme"}, {"file", "kept"},
                                 {"content", Value(Document{{"pages", 2}})}}).ok());
  const auto found = store->find_documents("acme", Filter{}.equals("corporate", "acme"));
  ASSERT_TRUE(found.ok()) << found.error;
  ASSERT_EQ(1u, found.value.size());
  // the migrated one only: what was uploaded is not listed
  EXPECT_TRUE(found.value[0] ==
              (Document{{"corporate", "acme"}, {"file", "kept"}, {"pages", 2}}));
  EXPECT_EQ(Status::Invalid, store->add_document("acme", {{"$where", "1"}}).status);
}

TEST_F(SqlStoreShipped, TheNewestFileOfANameWins) {
  ASSERT_TRUE(store->put_file("a.txt", "text/plain", {1}).ok());
  ASSERT_TRUE(store->put_file("a.txt", "text/plain", {2}).ok());
  EXPECT_EQ((std::vector<std::uint8_t>{2}), store->get_file("a.txt").value);
}

} // namespace
