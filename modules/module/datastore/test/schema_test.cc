#include "schema.hpp"
#include "schema_dir.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <sys/stat.h>

using ds::Access;
using ds::load_schema;
using ds::Scope;
using ds::Type;

namespace {

// The three examples of the design, section 4.
const char *kAccount = R"lua(
local admin   = { Admin = "rw", service = "rw" }
local profile = { Admin = "rw", service = "rw", Employee = "r",  Customer = "r" }
local contact = { Admin = "rw", service = "rw", Employee = "rw", Customer = "rw" }
local secret  = { Admin = "w",  service = "w",  Employee = "w",  Customer = "w" }
local hidden  = { Admin = "-",  service = "-",  Employee = "-",  Customer = "-" }

return {
  collection = "account",
  namespace  = "xpmile",
  version    = 1,
  access     = profile,
  owner      = { field = "loginCredentials.accountCode",
                 equals = "principal.account_code" },
  operations = {
    read   = { Admin = "any", service = "any", Employee = "any", Customer = "own" },
    insert = { Admin = "any", service = "any" },
    update = { Admin = "any", service = "any", Employee = "own", Customer = "own" },
    delete = { Admin = "any", service = "any" },
  },
  fields = {
    loginCredentials = { type = "object", fields = {
      accountCode  = { type = "string", required = true, unique = true },
      passwordHash = { type = "string", access = secret },
    }},
    personalInfo = { type = "object", fields = {
      role    = { type = "string", required = true,
                  values = { "Admin", "Employee", "Customer" } },
      email   = { type = "string", index = true, case = "lower" },
      name    = { type = "string", access = contact },
      contact = { type = "string", access = contact },
    }},
    customerInfo = { type = "object", access = admin, fields = {
      companyName  = { type = "string" },
      quotedAmount = { type = "string" },
    }},
    ssoIdentities = { type = "array", table = "account_sso_identity", access = hidden,
      unique = { { "provider", "subject" } },
      fields = {
        provider = { type = "string", required = true },
        subject  = { type = "string", required = true },
      }},
  },
}
)lua";

const char *kShipping = R"lua(
local staff    = { Admin = "rw", Employee = "rw", service = "rw" }
local shared   = { Admin = "rw", Employee = "rw", service = "rw", Customer = "rw" }
local internal = { Customer = "-" }

return {
  collection = "shipping",
  namespace  = "xpmile",
  version    = 1,
  access     = staff,
  owner      = { field = "shipment.senderInformation.accountNo",
                 equals = "principal.account_code" },
  operations = {
    read   = { Admin = "any", service = "any", Employee = "any", Customer = "own" },
    insert = { Admin = "any", service = "any", Employee = "any", Customer = "own" },
    update = { Admin = "any", service = "any", Employee = "any" },
    delete = { Admin = "any", service = "any" },
  },
  fields = {
    shipment = { type = "object", access = shared, fields = {
      awbno    = { type = "string", required = true, unique = true },
      altRefNo = { type = "string", index = true },
      senderInformation = { type = "object", fields = {
        accountNo = { type = "string", index = true },
      }},
      shipmentInformation = { type = "object", fields = {
        customsValue = { type = "decimal", access = internal },
        activity = { type = "array", table = "shipping_activity", fields = {
          event     = { type = "string", index = true },
          createdBy = { type = "string", set_by = "server" },
        }},
      }},
    }},
  },
}
)lua";

const char *kCodes = R"lua(
return {
  collection = "idp_codes",
  namespace  = "idp",
  version    = 1,
  once       = "consumed",
  expiry     = { field = "expiresAt", after = 0 },
  fields = {
    client_id = { type = "string", required = true },
    user_sub  = { type = "string", required = true },
    expiresAt = { type = "int", required = true },
    consumed  = { type = "bool" },
  },
}
)lua";

/// A valid schema with @p extra added to it.
std::string with(const std::string &extra,
                 const std::string &fields = R"(a = { type = "string" })") {
  return "return { collection = 'c', namespace = 'xpmile', version = 1, fields = { " +
         fields + " }, " + extra + " }";
}

void rejected(const std::string &source, const std::string &because) {
  const auto loaded = load_schema(source, "t.lua");
  EXPECT_FALSE(loaded.ok()) << source;
  EXPECT_NE(std::string::npos, loaded.error.find(because))
      << source << "\nerror was: " << loaded.error;
}

} // namespace

TEST(SchemaLoad, AccountExample) {
  const auto loaded = load_schema(kAccount, "account.lua");
  ASSERT_TRUE(loaded.ok()) << loaded.error;
  const auto &s = loaded.value;
  EXPECT_EQ(s.ns, "xpmile");
  EXPECT_EQ(s.collection, "account");
  EXPECT_EQ(s.version, 1);
  EXPECT_EQ(s.access.at("Employee"), Access::Read);
  EXPECT_EQ(s.operations.at("read").at("Customer"), Scope::Own);
  EXPECT_EQ(s.operations.at("delete").count("Customer"), 0u);
  EXPECT_EQ(s.owner->field, "loginCredentials.accountCode");
  const auto &login = s.fields.at("loginCredentials");
  EXPECT_EQ(login.type, Type::Object);
  EXPECT_TRUE(login.fields.at("accountCode").unique);
  EXPECT_EQ(login.fields.at("passwordHash").access.at("Admin"), Access::Write);
  const auto &role = s.fields.at("personalInfo").fields.at("role");
  EXPECT_EQ(role.values, (ds::Array{"Admin", "Employee", "Customer"}));
  EXPECT_TRUE(s.fields.at("personalInfo").fields.at("email").lower_case);
  const auto &sso = s.fields.at("ssoIdentities");
  EXPECT_EQ(sso.table, "account_sso_identity");
  EXPECT_EQ(sso.access.at("service"), Access::None);
  EXPECT_EQ(sso.unique_together, (ds::Unique{{"provider", "subject"}}));
}

TEST(SchemaLoad, ShipmentAndCodeExamples) {
  const auto shipping = load_schema(kShipping, "shipping.lua");
  ASSERT_TRUE(shipping.ok()) << shipping.error;
  const auto &info = shipping.value.fields.at("shipment").fields.at("shipmentInformation");
  EXPECT_EQ(info.fields.at("customsValue").type, Type::Decimal);
  EXPECT_TRUE(info.fields.at("activity").fields.at("createdBy").set_by_server);

  const auto codes = load_schema(kCodes, "idp_codes.lua");
  ASSERT_TRUE(codes.ok()) << codes.error;
  EXPECT_EQ(codes.value.once, "consumed");
  EXPECT_EQ(codes.value.expiry->field, "expiresAt");
  EXPECT_TRUE(codes.value.access.empty());
  EXPECT_TRUE(codes.value.operations.empty());
}

TEST(SchemaLoad, UniqueWhereAndDefault) {
  const auto loaded = load_schema(
      with("unique_where = { { fields = { 'active' }, where = { active = true } } }",
           "active = { type = 'bool', default = false }"),
      "t.lua");
  ASSERT_TRUE(loaded.ok()) << loaded.error;
  EXPECT_EQ(loaded.value.unique_where.at(0).fields, (std::vector<std::string>{"active"}));
  EXPECT_EQ(loaded.value.unique_where.at(0).where.at("active"), ds::Value(true));
  EXPECT_EQ(*loaded.value.fields.at("active").default_value, ds::Value(false));
}

TEST(SchemaLoad, RejectsWhatItDoesNotUnderstand) {
  rejected("return {", "t.lua");
  rejected("return 3", "table");
  rejected("return { namespace = 'xpmile', version = 1, fields = {} }", "collection");
  rejected("return { collection = 'c', version = 1, fields = {} }", "namespace");
  rejected("return { collection = 'c', namespace = 'xpmile', fields = {} }", "version");
  rejected("return { collection = 'c', namespace = 'other', version = 1, fields = {} }", "namespace");
  rejected(with("acess = {}"), "acess");
  rejected(with("", "a = { type = 'text' }"), "text");
  rejected(with("", "a = { type = 'string', requried = true }"), "requried");
  rejected(with("", "a = { type = 'string', required = 'yes' }"), "required");
  rejected(with("", "a = { type = 'object' }"), "fields");
  rejected(with("", "a = { type = 'string', fields = {} }"), "fields");
  rejected(with("", "a = { type = 'string', values = { 1 } }"), "values");
  rejected(with("", "a = { type = 'int', case = 'lower' }"), "case");
  rejected(with("", "a = { type = 'int', default = 'x' }"), "default");
  rejected(with("access = { Admin = 'x' }"), "access");
  rejected(with("access = { Root = 'rw' }"), "Root");
  rejected(with("access = { system = 'rw' }"), "system");
  rejected(with("operations = { drop = {} }"), "drop");
  rejected(with("operations = { read = { Admin = 'all' } }"), "all");
}

TEST(SchemaLoad, ReferencesMustExist) {
  rejected(with("operations = { read = { Customer = 'own' } }"), "owner");
  rejected(with("owner = { field = 'nope', equals = 'principal.account_code' }"), "nope");
  rejected(with("unique = { { 'a', 'nope' } }"), "nope");
  rejected(with("unique_where = { { fields = { 'a' }, where = { nope = true } } }"), "nope");
  rejected(with("once = 'nope'"), "nope");
  rejected(with("expiry = { field = 'nope' }"), "nope");
  rejected(with("", "a = { type = 'array', table = 't', unique = { { 'nope' } },"
                    " fields = { b = { type = 'string' } } }"), "nope");
}

TEST(SchemaLoad, Names) {
  for (const char *name : {"a b", "1a", "a__b", "$a", "a.b", "_a"})
    rejected(with("", std::string("['") + name + "'] = { type = 'string' }"), "name");
  EXPECT_TRUE(load_schema(with("", "_id = { type = 'string' }"), "t.lua").ok());
  // Flattened columns: 31 + "__" + 31 is 64 bytes, one over PostgreSQL's 63.
  const std::string part(31, 'a');
  rejected(with("", part + " = { type = 'object', fields = { " + part +
                        " = { type = 'string' } } }"), "63");
  rejected(with("", "a = { type = 'array', table = 'bad name', fields = {} }"), "name");
}

TEST(SchemaSandbox, NothingFromTheOutside) {
  for (const char *call : {"os.exit(1)", "io.write('x')", "require('os')", "load('return 1')()",
                           "dofile('x')", "debug.sethook()", "print(1)", "pcall(print)",
                           "getmetatable('')", "('x'):rep(10)", "setmetatable({}, {})"})
    rejected(std::string("local x = ") + call + "\n" + with(""), "t.lua");
}

TEST(SchemaSandbox, NoBytecode) {
  rejected(std::string("\x1bLua\x53\x00", 6), "binary");
}

TEST(SchemaSandbox, LimitsTimeMemoryAndNesting) {
  rejected("while true do end", "instruction");
  rejected("local s = 'aaaaaaaaaaaaaaaa' while true do s = s .. s end", "memory");
  rejected("local t = { type = 'object' } t.fields = { a = t } " + with("", "a = t"), "deep");
}

TEST(SchemaLoad, ArraysOfPlainValues) {
  const auto loaded = load_schema(
      with("", "a = { type = 'array', of = 'string', table = 't' }"), "t.lua");
  ASSERT_TRUE(loaded.ok()) << loaded.error;
  EXPECT_EQ(*loaded.value.fields.at("a").of, Type::String);
  rejected(with("", "a = { type = 'array', table = 't' }"), "of");
  rejected(with("", "a = { type = 'array', of = 'object', table = 't' }"), "object");
  rejected(with("", "a = { type = 'array', of = 'string', fields = {}, table = 't' }"), "of");
  rejected(with("", "a = { type = 'string', of = 'string' }"), "of");
}

// Every schema that ships loads, and says what its path says.
TEST(SchemaFiles, AllLoad) {
  for (const char *path :
       {"xpmile/account", "xpmile/shipping", "xpmile/inventory", "xpmile/counters",
        "xpmile/sessions", "xpmile/sso_transactions", "xpmile/sso_config",
        "idp/account", "idp/sessions", "idp/idp_clients", "idp/idp_signing_keys",
        "idp/idp_pending_auth", "idp/idp_codes", "idp/idp_access_tokens",
        "idp/password_reset_tokens"}) {
    std::ifstream file(std::string(XPMILE_SCHEMA_DIR) + "/" + path + ".lua");
    ASSERT_TRUE(file) << path;
    std::stringstream source;
    source << file.rdbuf();
    const auto loaded = load_schema(source.str(), path);
    ASSERT_TRUE(loaded.ok()) << loaded.error;
    EXPECT_EQ(loaded.value.ns + "/" + loaded.value.collection, path);
  }
}

TEST(SchemaDir, LoadsEveryShippedFile) {
  const auto loaded = ds::load_schema_dir(XPMILE_SCHEMA_DIR);
  ASSERT_TRUE(loaded.ok()) << loaded.error;
  EXPECT_EQ(loaded.value.size(), 16u);
  EXPECT_EQ(loaded.value.count("idp.account"), 1u);
}

TEST(SchemaDir, MissingAndWrongDirectories) {
  EXPECT_EQ(ds::load_schema_dir("/nowhere").status, ds::Status::NotFound);
  EXPECT_EQ(ds::load_schema_dir("/tmp").status, ds::Status::Invalid);
  const std::string dir = ::testing::TempDir() + "schema_dir_test";
  ::mkdir(dir.c_str(), 0700);
  ::mkdir((dir + "/xpmile").c_str(), 0700);
  std::ofstream(dir + "/xpmile/other.lua")
      << "return { collection = 'c', namespace = 'xpmile', version = 1, fields = {} }";
  const auto loaded = ds::load_schema_dir(dir);
  EXPECT_EQ(loaded.status, ds::Status::Invalid);
  EXPECT_NE(std::string::npos, loaded.error.find("describes xpmile.c")) << loaded.error;
}
