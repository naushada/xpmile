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

} // namespace sso

#endif
