#include "schema_dir.hpp"

#include <dirent.h>

#include <fstream>
#include <memory>
#include <sstream>

namespace ds {
namespace {

std::unique_ptr<DIR, int (*)(DIR *)> open_dir(const std::string &path) {
  return {::opendir(path.c_str()), ::closedir};
}

} // namespace

Result<Schemas> load_schema_dir(const std::string &dir) {
  if (!open_dir(dir))
    return {Status::NotFound, {}, "no schema directory " + dir};

  Schemas schemas;
  for (const std::string space : {"xpmile", "idp"}) {
    const auto listing = open_dir(dir + "/" + space);
    if (!listing)
      continue;
    while (const dirent *entry = ::readdir(listing.get())) {
      const std::string file = entry->d_name;
      if (file.size() <= 4 || file.compare(file.size() - 4, 4, ".lua") != 0)
        continue;
      const std::string path = dir + "/" + space + "/" + file;
      std::ifstream in(path);
      std::stringstream source;
      source << in.rdbuf();
      if (!in)
        return {Status::Invalid, {}, "cannot read " + path};
      auto loaded = load_schema(source.str(), path);
      if (!loaded.ok())
        return {Status::Invalid, {}, loaded.error};
      const std::string name = file.substr(0, file.size() - 4);
      if (loaded.value.ns != space || loaded.value.collection != name)
        return {Status::Invalid, {}, path + " describes " + loaded.value.ns + "." +
                                         loaded.value.collection};
      schemas.emplace(space + "." + name, std::move(loaded.value));
    }
  }
  if (schemas.empty())
    return {Status::Invalid, {}, "no schema files in " + dir};
  return {Status::Ok, std::move(schemas), {}};
}

} // namespace ds
