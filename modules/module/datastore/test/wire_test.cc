// The remote path when something is wrong. Working behaviour is covered by the
// database suite, which runs through WsStore too.
#include "mongo_store.hpp"
#include "wire.hpp"
#include "ws_store.hpp"

#include <gtest/gtest.h>

namespace {

using ds::Document;
using ds::Status;
using ds::Value;

struct Canned : IWsDispatcher {
  dbproto::DbResponse rsp;
  std::vector<std::uint8_t> dispatch(const std::vector<std::uint8_t> &) override {
    return dbproto::build_response(rsp);
  }
};

TEST(WsStore, OldAgentIsUnavailableAndSaysWhy) {
  Canned agent;
  agent.rsp.errmsg = "unknown op"; // what an agent without STORE answers
  ds::WsStore store(agent);
  const auto r = store.find_one({"x", "y"}, {});
  EXPECT_EQ(Status::Unavailable, r.status);
  EXPECT_NE(std::string::npos, r.error.find("update wsdbagent"));
}

TEST(WsStore, NoAgentOrGarbageReplyIsUnavailable) {
  Canned agent;
  agent.rsp.errmsg = "agent not connected";
  EXPECT_EQ(Status::Unavailable, ds::WsStore(agent).next_number("A").status);
  agent.rsp.ok = true;
  agent.rsp.data = {1, 2, 3};
  EXPECT_EQ(Status::Unavailable, ds::WsStore(agent).next_number("A").status);
  agent.rsp.data = {};
  EXPECT_EQ(Status::Unavailable, ds::WsStore(agent).next_number("A").status);
}

/// Counts calls, so a bad request can be shown to reach no store method.
struct Untouched : ds::IDataStore {
  int calls = 0;
  template <typename T> ds::Result<T> hit() { ++calls; return {}; }
  ds::Result<Document> find_one(const ds::Collection &, const ds::Filter &, const ds::Fields &) override { return hit<Document>(); }
  ds::Result<std::vector<Document>> find_many(const ds::Collection &, const ds::Filter &, const ds::Fields &) override { return hit<std::vector<Document>>(); }
  ds::Result<std::string> insert_one(const ds::Collection &, const Document &) override { return hit<std::string>(); }
  ds::Result<std::size_t> insert_many(const ds::Collection &, const std::vector<Document> &) override { return hit<std::size_t>(); }
  ds::Result<std::size_t> update(const ds::Collection &, const ds::Filter &, const ds::Change &) override { return hit<std::size_t>(); }
  ds::Result<std::size_t> remove(const ds::Collection &, const ds::Filter &) override { return hit<std::size_t>(); }
  ds::Result<bool> claim_once(const ds::Collection &, const std::string &, const std::string &) override { return hit<bool>(); }
  ds::Result<std::string> next_number(const std::string &) override { return hit<std::string>(); }
  ds::Result<std::string> put_file(const std::string &, const std::string &, const std::vector<std::uint8_t> &) override { return hit<std::string>(); }
  ds::Result<std::vector<std::uint8_t>> get_file(const std::string &) override { return hit<std::vector<std::uint8_t>>(); }
  ds::Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &) override { return hit<std::vector<std::uint8_t>>(); }
  ds::Result<bool> remove_file(const std::string &) override { return hit<bool>(); }
};

std::int64_t status_of(const std::vector<std::uint8_t> &reply) {
  return std::get<std::int64_t>(ds::mongo_decode(reply).at("status").v);
}

TEST(Wire, BadRequestsReachNoStore) {
  Untouched store;
  const Value v1(ds::wire::kVersion);
  const std::vector<std::vector<std::uint8_t>> bad = {
      {},
      {1, 2, 3},
      std::vector<std::uint8_t>(100, 0xff),
      {100, 0, 0, 0, 0},                       // claims to be longer than it is
      {12, 0, 0, 0, 2, 'v', 0, 99, 0, 0, 0, 0}, // string length past the end
      ds::mongo_encode({{"v", 99}, {"op", "remove"}}),
      ds::mongo_encode({{"v", v1}, {"op", "drop_everything"}}),
      ds::mongo_encode({{"v", v1}, {"op", "remove"}}), // no filter at all
      ds::mongo_encode({{"v", v1}, {"op", "find_one"}, {"ns", 5}}),
  };
  for (const auto &request : bad)
    EXPECT_EQ(static_cast<std::int64_t>(Status::Invalid),
              status_of(ds::wire::serve(store, request)));
  EXPECT_EQ(0, store.calls);
}

TEST(Wire, FilterAllStaysExplicit) {
  EXPECT_TRUE(ds::wire::decode_filter(ds::wire::encode(ds::Filter::all())).explicitly_all());
  EXPECT_FALSE(ds::wire::decode_filter(ds::wire::encode(ds::Filter{})).explicitly_all());
}

} // namespace
