#ifndef DATASTORE_TEST_MEMORY_STORE_HPP
#define DATASTORE_TEST_MEMORY_STORE_HPP

/**
 * @file memory_store.hpp
 * @brief In-memory IDataStore for unit tests: equality, one-of and element filters on
 *        dotted paths, `set`, `append` and `increment`, claim_once. Nothing else matches,
 *        so a test cannot pass by accident.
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
  std::string down_for; ///< "namespace.collection" that rejects inserts
  Fields last_fields; ///< what the last find asked for
  std::string last_collection; ///< "namespace.collection" of the last find

  static std::string key(const Collection &c) { return c.ns + "." + c.name; }
  std::vector<Document> &at(const std::string &k) { return data[k]; }

  Result<Document> find_one(const Collection &c, const Filter &f,
                            const Fields &fields = {}) override {
    ++finds;
    last_fields = fields;
    last_collection = key(c);
    if (down) return {Status::Unavailable, {}, "down"};
    for (const auto &d : data[key(c)])
      if (matches(d, f)) return {Status::Ok, d, {}};
    return {Status::NotFound, {}, {}};
  }
  Result<std::string> insert_one(const Collection &c, const Document &d) override {
    ++inserts;
    if (down || key(c) == down_for) return {Status::Unavailable, {}, "down"};
    Document stored = d;
    stored.emplace("_id", Value("id" + std::to_string(inserts))); // as MongoStore does
    const std::string id = std::get<std::string>(stored.at("_id"));
    data[key(c)].push_back(std::move(stored));
    return {Status::Ok, id, {}};
  }
  Result<std::size_t> update(const Collection &c, const Filter &f,
                             const Change &change) override {
    ++updates;
    if (down) return {Status::Unavailable, 0, "down"};
    std::size_t n = 0;
    for (auto &d : data[key(c)]) {
      if (!matches(d, f)) continue;
      for (const auto &s : change.steps()) {
        if (s.op == Change::Op::Set) {
          set_path(d, s.field, s.value);
        } else if (s.op == Change::Op::Append) {
          auto &slot = d[s.field];
          if (!std::holds_alternative<Array>(slot)) slot = Value(Array{});
          std::get<Array>(slot).push_back(s.value);
        } else if (s.op == Change::Op::Increment) {
          auto &slot = d[s.field];
          if (std::holds_alternative<std::nullptr_t>(slot)) slot = Value(0);
          const auto *now = std::get_if<std::int64_t>(&slot);
          if (!now) return {Status::Invalid, 0, "not a number"};
          slot = Value(*now + std::get<std::int64_t>(s.value));
        } else {
          return {Status::Invalid, 0, "unsupported change"};
        }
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

  Result<std::vector<Document>> find_many(const Collection &c, const Filter &f,
                                          const Fields &fields = {}) override {
    last_fields = fields;
    if (down) return {Status::Unavailable, {}, "down"};
    std::vector<Document> out;
    for (const auto &d : data[key(c)])
      if (matches(d, f)) out.push_back(d);
    return {Status::Ok, out, {}};
  }
  Result<std::size_t> insert_many(const Collection &c, const std::vector<Document> &all) override {
    for (const auto &d : all)
      if (const auto one = insert_one(c, d); !one.ok()) return {one.status, 0, one.error};
    return {Status::Ok, all.size(), {}};
  }
  Result<bool> claim_once(const Collection &c, const std::string &id,
                          const std::string &field = "consumed") override {
    if (down) return {Status::Unavailable, false, "down"};
    for (auto &d : data[key(c)])
      if (matches(d, Filter{}.equals("_id", Value(id))) && !d.count(field)) {
        d.emplace(field, Value(true));
        return {Status::Ok, true, {}};
      }
    return {Status::Ok, false, {}};
  }
  Result<std::string> next_number(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::string> put_file(const std::string &, const std::string &, const std::vector<std::uint8_t> &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::vector<std::uint8_t>> get_file(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &) override { return {Status::Invalid, {}, "unused"}; }
  Result<bool> remove_file(const std::string &) override { return {Status::Invalid, false, "unused"}; }

private:
  static void set_path(Document &d, const std::string &path, const Value &v) {
    const std::size_t dot = path.find('.');
    if (dot == std::string::npos) {
      d.insert_or_assign(path, v);
      return;
    }
    auto &slot = d[path.substr(0, dot)];
    if (!std::holds_alternative<Document>(slot)) slot = Value(Document{});
    set_path(std::get<Document>(slot), path.substr(dot + 1), v);
  }
  static const Value *at_path(const Document &d, const std::string &path) {
    const std::size_t dot = path.find('.');
    const auto it = d.find(path.substr(0, dot));
    if (it == d.end()) return nullptr;
    if (dot == std::string::npos) return &it->second;
    const auto *inner = std::get_if<Document>(&it->second);
    return inner ? at_path(*inner, path.substr(dot + 1)) : nullptr;
  }
  static bool matches(const Document &d, const Filter &f) {
    if (f.explicitly_all()) return true;
    return !f.conditions().empty() && all_match(d, f.conditions());
  }
  static bool all_match(const Document &d,
                        const std::vector<Filter::Condition> &conditions) {
    for (const auto &c : conditions) {
      const Value *v = at_path(d, c.field);
      if (c.op == Filter::Op::NotEqual) {  // a missing field differs too
        if (v && *v == c.values.at(0)) return false;
        continue;
      }
      if (!v) return false;
      if (c.op == Filter::Op::OneOf) {
        if (std::none_of(c.values.begin(), c.values.end(),
                         [&](const Value &one) { return *v == one; }))
          return false;
      } else if (c.op == Filter::Op::Equals) {
        if (!(*v == c.values.at(0))) return false;
      } else if (c.op == Filter::Op::Element) {
        const auto *items = std::get_if<Array>(v);
        if (!items || std::none_of(items->begin(), items->end(), [&](const Value &item) {
              const auto *doc = std::get_if<Document>(&item);
              return doc && all_match(*doc, c.element);
            }))
          return false;
      } else {
        return false;
      }
    }
    return true;
  }
};

} // namespace ds::test

#endif
