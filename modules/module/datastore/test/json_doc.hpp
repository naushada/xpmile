#ifndef DATASTORE_TEST_JSON_DOC_HPP
#define DATASTORE_TEST_JSON_DOC_HPP

/// Test records written and read as JSON.

#include "datastore.hpp"
#include "json.hpp"

namespace ds::test {

inline Value value_of(const nlohmann::json &j) {
  if (j.is_boolean()) return Value(j.get<bool>());
  if (j.is_number_integer()) return Value(j.get<std::int64_t>());
  if (j.is_number()) return Value(j.get<double>());
  if (j.is_string()) return Value(j.get<std::string>());
  if (j.is_array()) {
    Array a;
    for (const auto &e : j) a.push_back(value_of(e));
    return Value(std::move(a));
  }
  if (j.is_object()) {
    Document d;
    for (auto it = j.begin(); it != j.end(); ++it) d.emplace(it.key(), value_of(*it));
    return Value(std::move(d));
  }
  return Value(nullptr);
}

inline Document from_json(const nlohmann::json &j) {
  return std::get<Document>(value_of(j).v);
}

inline std::vector<Document> rows(const nlohmann::json &array) {
  std::vector<Document> out;
  for (const auto &e : array) out.push_back(from_json(e));
  return out;
}

inline nlohmann::json json_of(const Value &v);
inline nlohmann::json to_json(const Document &d) {
  nlohmann::json out = nlohmann::json::object();
  for (const auto &kv : d) out[kv.first] = json_of(kv.second);
  return out;
}
inline nlohmann::json json_of(const Value &v) {
  if (const auto *b = std::get_if<bool>(&v.v)) return *b;
  if (const auto *i = std::get_if<std::int64_t>(&v.v)) return *i;
  if (const auto *f = std::get_if<double>(&v.v)) return *f;
  if (const auto *s = std::get_if<std::string>(&v.v)) return *s;
  if (const auto *d = std::get_if<Document>(&v.v)) return to_json(*d);
  if (const auto *a = std::get_if<Array>(&v.v)) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto &e : *a) out.push_back(json_of(e));
    return out;
  }
  return nullptr;
}

} // namespace ds::test

#endif
