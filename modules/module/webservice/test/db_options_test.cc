#include "db_options.hpp"

#include <gtest/gtest.h>

namespace {

DbOptionsInput remote_with_certs() {
  DbOptionsInput in;
  in.remote_db = true;
  in.tls_cert = "server.crt";
  in.tls_key = "server.key";
  in.tls_ca = "ca.crt";
  return in;
}

TEST(DbOptions, DefaultIsLocal) {
  const auto o = resolve_db_options({});
  EXPECT_FALSE(o.remote);
  EXPECT_EQ("", o.error);
}

TEST(DbOptions, RemoteDbFlagMeansRemote) {
  const auto o = resolve_db_options(remote_with_certs());
  EXPECT_TRUE(o.remote);
  EXPECT_EQ("", o.error);
}

TEST(DbOptions, LocationRemoteMeansRemote) {
  auto in = remote_with_certs();
  in.remote_db = false;
  in.location = "remote";
  const auto o = resolve_db_options(in);
  EXPECT_TRUE(o.remote);
  EXPECT_EQ("", o.error);
}

TEST(DbOptions, UnknownLocationFails) {
  DbOptionsInput in;
  in.location = "cloud";
  EXPECT_NE("", resolve_db_options(in).error);
}

TEST(DbOptions, LocalContradictingRemoteDbFlagFails) {
  auto in = remote_with_certs();
  in.location = "local";
  EXPECT_NE("", resolve_db_options(in).error);
}

TEST(DbOptions, LocalWithAgentOrCertificateOptionsFails) {
  for (auto field : {&DbOptionsInput::agent_port, &DbOptionsInput::tls_cert,
                     &DbOptionsInput::tls_key, &DbOptionsInput::tls_ca}) {
    DbOptionsInput in;
    in.*field = "x";
    EXPECT_NE("", resolve_db_options(in).error);
  }
}

TEST(DbOptions, RemoteMissingAnyCertificateFails) {
  for (auto field : {&DbOptionsInput::tls_cert, &DbOptionsInput::tls_key,
                     &DbOptionsInput::tls_ca}) {
    auto in = remote_with_certs();
    (in.*field).clear();
    EXPECT_NE("", resolve_db_options(in).error);
  }
}

// The compose files pass a URI whether or not REMOTE_DB is set.
TEST(DbOptions, RemoteIgnoresTheUri) {
  auto in = remote_with_certs();
  in.uri = "mongodb://db:27017";
  EXPECT_EQ("", resolve_db_options(in).error);
}

TEST(DbOptions, AcceptsMongoUris) {
  for (const char *uri :
       {"mongodb://u:p@db:27017/x", "mongodb+srv://u:p@cluster/x",
        "mongodb://u:p@%2Frun%2Fxpmile-db%2Fmongodb-27017.sock/x"}) {
    DbOptionsInput in;
    in.uri = uri;
    EXPECT_EQ("", resolve_db_options(in).error) << uri;
  }
}

TEST(DbOptions, OtherUriSchemeFailsWithoutEchoingThePassword) {
  DbOptionsInput in;
  in.uri = "postgresql://u:s3cret@db/x";
  const auto error = resolve_db_options(in).error;
  EXPECT_NE("", error);
  EXPECT_EQ(std::string::npos, error.find("s3cret"));
}

} // namespace
