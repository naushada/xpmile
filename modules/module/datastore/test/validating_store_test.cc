#include "validating_store.hpp"

#include "memory_store.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

using ds::Array;
using ds::Change;
using ds::Document;
using ds::ValidatingStore;

namespace {

/// The schemas that ship, so the checks are tried on the real rules.
const ds::Schemas &shipped() {
  static const ds::Schemas schemas = [] {
    ds::Schemas out;
    for (const char *name : {"xpmile/account", "xpmile/shipping", "xpmile/inventory",
                             "xpmile/sessions", "xpmile/sso_config", "idp/idp_clients"}) {
      std::ifstream file(std::string(XPMILE_SCHEMA_DIR) + "/" + name + ".lua");
      std::stringstream source;
      source << file.rdbuf();
      const auto loaded = ds::load_schema(source.str(), name);
      EXPECT_TRUE(loaded.ok()) << loaded.error;
      out[loaded.value.ns + "." + loaded.value.collection] = loaded.value;
    }
    return out;
  }();
  return schemas;
}

const ds::Schema &account() { return shipped().at("xpmile.account"); }

Document login(const char *code) { return {{"accountCode", code}, {"passwordHash", "h"}}; }

Document good_account() {
  return {{"isAccountCodeAutoGen", false},
          {"awbPrefix", "AWB"},
          {"loginCredentials", login("a1")},
          {"personalInfo", Document{{"role", "Admin"}, {"email", "a@x"}, {"name", "n"},
                                    {"country", "c"}, {"photoBase64", "p"}}},
          {"customerInfo", Document{{"vat", ""}, {"iban", ""}}}};
}

/// MemoryStore does not do bulk inserts itself.
struct Store : ds::test::MemoryStore {
  ds::Result<std::size_t> insert_many(const ds::Collection &c,
                                      const std::vector<Document> &records) override {
    for (const auto &r : records)
      insert_one(c, r);
    return {ds::Status::Ok, records.size(), {}};
  }
};

void refused(const std::string &why, const std::string &because) {
  EXPECT_NE(std::string::npos, why.find(because)) << "said: '" << why << "'";
}

} // namespace

TEST(SchemaCheck, WhatTheServerWritesIsAccepted) {
  EXPECT_EQ(ds::check_insert(account(), good_account()), "");
  EXPECT_EQ(ds::check_insert(shipped().at("xpmile.sessions"),
                             {{"_id", "s"}, {"accountCode", "a"}, {"role", "Admin"},
                              {"authMethod", "password"}, {"provider", ""}, {"subject", ""},
                              {"createdAt", 1}, {"lastSeenAt", 1}, {"expiresAt", 2}}),
            "");
  EXPECT_EQ(ds::check_insert(shipped().at("xpmile.sso_config"),
                             {{"publicBaseUrl", ""}, {"providers", Array{}}}),
            "");
  EXPECT_EQ(ds::check_insert(shipped().at("idp.idp_clients"),
                             {{"_id", "spa"}, {"redirectUris", Array{"https://x"}}}),
            "");
  EXPECT_EQ(ds::check_change(account(), Change{}
                                            .set("personalInfo.name", "n")
                                            .set("loginCredentials.passwordHash", "h")
                                            .append("ssoIdentities", Document{{"provider", "p"},
                                                                              {"subject", "s"}})),
            "");
  EXPECT_EQ(ds::check_change(shipped().at("xpmile.inventory"), Change{}.increment("qty", -1)), "");
}

TEST(SchemaCheck, RefusesInserts) {
  auto with = [](const std::string &key, ds::Value v) {
    auto record = good_account();
    record.insert_or_assign(key, std::move(v));
    return ds::check_insert(account(), record);
  };
  refused(with("surprise", 1), "unknown field 'surprise'");
  refused(with("awbPrefix", 7), "'awbPrefix' must be string");
  refused(with("isAccountCodeAutoGen", "no"), "'isAccountCodeAutoGen' must be bool");
  refused(with("personalInfo", Document{{"role", "Root"}}), "'personalInfo.role' is not an allowed value");
  refused(with("personalInfo", Document{{"role", nullptr}}), "'personalInfo.role' is required");
  refused(with("personalInfo", "x"), "'personalInfo' must be object");
  refused(with("loginCredentials", Document{}), "'loginCredentials.accountCode' is required");
  refused(with("ssoIdentities", Array{Document{{"provider", "p"}}}), "'ssoIdentities.subject' is required");
  refused(with("_id", 5), "'_id' must be string");
  // A record missing a whole object is missing what that object requires.
  refused(ds::check_insert(account(), {{"personalInfo", Document{{"role", "Admin"}}}}),
          "'loginCredentials.accountCode' is required");
  refused(ds::check_insert(shipped().at("idp.idp_clients"), {{"redirectUris", Array{1}}}),
          "'redirectUris' must be string");
}

TEST(SchemaCheck, RefusesChanges) {
  auto change = [](const Change &c) { return ds::check_change(account(), c); };
  refused(change(Change{}.set("personalInfo.nickname", "n")), "unknown field 'personalInfo.nickname'");
  refused(change(Change{}.set("awbPrefix.x", "n")), "unknown field 'awbPrefix.x'");
  refused(change(Change{}.set("_id", "n")), "'_id' cannot be changed");
  refused(change(Change{}.set("personalInfo.role", "Root")), "not an allowed value");
  refused(change(Change{}.set("loginCredentials", Document{})), "is required");
  refused(change(Change{}.increment("awbPrefix", 1)), "'awbPrefix' is not an int");
  refused(change(Change{}.append("awbPrefix", "x")), "'awbPrefix' is not an array");
  refused(change(Change{}.append("ssoIdentities", "x")), "'ssoIdentities' must be object");
}

TEST(SchemaCheck, NamesAreSafeToLog) {
  auto record = good_account();
  record.insert_or_assign("a\nforged line " + std::string(200, 'x'), 1);
  const auto why = ds::check_insert(account(), record);
  EXPECT_EQ(why.find('\n'), std::string::npos);
  EXPECT_LT(why.size(), 120u);
}

TEST(ValidatingStore, EnforceRefusesAndReportWrites) {
  const ds::Collection accounts{"xpmile", "account"};
  for (const auto mode : {ValidatingStore::Mode::Report, ValidatingStore::Mode::Enforce}) {
    Store inner;
    std::vector<std::string> said;
    ValidatingStore store(inner, shipped(), mode,
                          [&](const std::string &why) { said.push_back(why); });
    const bool enforce = mode == ValidatingStore::Mode::Enforce;
    const auto status  = enforce ? ds::Status::Invalid : ds::Status::Ok;

    EXPECT_EQ(store.insert_one(accounts, {{"surprise", 1}}).status, status);
    EXPECT_EQ(store.update(accounts, ds::Filter::all(), Change{}.set("surprise", 1)).status, status);
    EXPECT_EQ(inner.inserts, enforce ? 0 : 1);
    EXPECT_EQ(inner.updates, enforce ? 0 : 1);
    ASSERT_EQ(said.size(), 2u);
    refused(said[0], "xpmile.account: ");

    // One bad record does not stop the others.
    const auto bulk = store.insert_many(accounts, {good_account(), {{"surprise", 1}}});
    EXPECT_EQ(bulk.value, enforce ? 1u : 2u);
    EXPECT_TRUE(store.insert_one(accounts, good_account()).ok());
  }
}

TEST(ValidatingStore, NoSchemaNoCheck) {
  Store inner;
  ValidatingStore store(inner, shipped(), ValidatingStore::Mode::Enforce, {});
  EXPECT_TRUE(store.insert_one({"xpmile", "acme_attachment"}, {{"anything", 1}}).ok());
}
