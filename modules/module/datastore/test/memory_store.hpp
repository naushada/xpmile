#ifndef DATASTORE_TEST_MEMORY_STORE_HPP
#define DATASTORE_TEST_MEMORY_STORE_HPP

/**
 * @file memory_store.hpp
 * @brief In-memory IDataStore for unit tests: equality filters and `set` only.
 *        Anything else is Invalid, so a test cannot pass by accident.
 */

#include "datastore.hpp"

#include <algorithm>
#include <map>

namespace ds::test {

class MemoryStore : public IDataStore {
public:
  /// Records by "namespace.collection".
  std::map<std::string, std::vector<Document>> data;
  int finds = 0, inserts = 0, updates = 0, removes = 0;
  bool down = false; ///< every call fails with Unavailable

  static std::string key(const Collection &c) { return c.ns + "." + c.name; }
  std::vector<Document> &at(const std::string &k) { return data[k]; }

  Result<Document> find_one(const Collection &c, const Filter &f,
                            const Fields & = {}) override {
    ++finds;
    if (down) return {Status::Unavailable, {}, "down"};
    for (const auto &d : data[key(c)])
      if (matches(d, f)) return {Status::Ok, d, {}};
    return {Status::NotFound, {}, {}};
  }
  Result<std::string> insert_one(const Collection &c, const Document &d) override {
    ++inserts;
    if (down) return {Status::Unavailable, {}, "down"};
    data[key(c)].push_back(d);
    return {Status::Ok, std::get<std::string>(d.at("_id").v), {}};
  }
  Result<std::size_t> update(const Collection &c, const Filter &f,
                             const Change &change) override {
    ++updates;
    if (down) return {Status::Unavailable, 0, "down"};
    std::size_t n = 0;
    for (auto &d : data[key(c)]) {
      if (!matches(d, f)) continue;
      for (const auto &s : change.steps()) {
        if (s.op != Change::Op::Set) return {Status::Invalid, 0, "set only"};
        d.insert_or_assign(s.field, s.value);
      }
      ++n;
    }
    return {Status::Ok, n, {}};
  }
  Result<std::size_t> remove(const Collection &c, const Filter &f) override {
    ++removes;
    if (down) return {Status::Unavailable, 0, "down"};
    auto &all = data[key(c)];
    const auto end = std::remove_if(all.begin(), all.end(), [&](const Document &d) {
      return matches(d, f);
    });
    const std::size_t n = static_cast<std::size_t>(all.end() - end);
    all.erase(end, all.end());
    return {Status::Ok, n, {}};
  }

  Result<std::vector<Document>> find_many(const Collection &, const Filter &, const Fields & = {}) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::size_t> insert_many(const Collection &, const std::vector<Document> &) override { return {Status::Invalid, 0, "unused"}; }
  Result<bool> claim_once(const Collection &, const std::string &, const std::string & = "consumed") override { return {Status::Invalid, false, "unused"}; }
  Result<std::string> next_number(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::string> put_file(const std::string &, const std::string &, const std::vector<std::uint8_t> &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::vector<std::uint8_t>> get_file(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<bool> remove_file(const std::string &) override { return {Status::Invalid, false, "unused"}; }

private:
  static bool matches(const Document &d, const Filter &f) {
    if (f.explicitly_all()) return true;
    for (const auto &c : f.conditions()) {
      if (c.op != Filter::Op::Equals) return false;
      const auto it = d.find(c.field);
      if (it == d.end() || !(it->second == c.values.at(0))) return false;
    }
    return !f.conditions().empty();
  }
};

} // namespace ds::test

#endif
