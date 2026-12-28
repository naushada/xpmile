#ifndef SSO_RECORD_HPP
#define SSO_RECORD_HPP

#include "datastore.hpp"

namespace sso {

/// The string at a dotted path; "" when absent or not a string.
inline std::string text(const ds::Document &d, const std::string &path) {
  const std::size_t dot = path.find('.');
  const auto it = d.find(path.substr(0, dot));
  if (it == d.end()) return {};
  if (dot == std::string::npos) {
    const auto *s = std::get_if<std::string>(&it->second.v);
    return s ? *s : std::string{};
  }
  const auto *inner = std::get_if<ds::Document>(&it->second.v);
  return inner ? text(*inner, path.substr(dot + 1)) : std::string{};
}

/// The integer at a top-level field; 0 when absent or not an integer.
inline std::int64_t number(const ds::Document &d, const std::string &field) {
  const auto it = d.find(field);
  if (it == d.end()) return 0;
  const auto *n = std::get_if<std::int64_t>(&it->second.v);
  return n ? *n : 0;
}

} // namespace sso

#endif
