#ifndef DATASTORE_SCHEMA_DIR_HPP
#define DATASTORE_SCHEMA_DIR_HPP

#include "validating_store.hpp"

namespace ds {

/**
 * Loads <dir>/xpmile/<collection>.lua and <dir>/idp/<collection>.lua.
 * NotFound when @p dir does not exist; Invalid when it holds no schema, or any
 * file is wrong or does not describe the collection its path names.
 */
Result<Schemas> load_schema_dir(const std::string &dir);

} // namespace ds

#endif // DATASTORE_SCHEMA_DIR_HPP
