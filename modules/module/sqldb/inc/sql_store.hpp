#ifndef SQLDB_SQL_STORE_HPP
#define SQLDB_SQL_STORE_HPP

/**
 * @file sql_store.hpp
 * @brief IDataStore on PostgreSQL, over the tables of the Lua schemas
 *        (docs/design/sqldb/sqldb-design.md, sections 7 and 8).
 */

#include "ddl.hpp"

#include <memory>

namespace sqldb {

class SqlStore : public ds::IDataStore {
public:
  /// @p schemas must outlive the store. Connects when first used; thread-safe.
  SqlStore(std::string uri, const ds::Schemas &schemas, const ISqlDialect &dialect);
  ~SqlStore() override;

  ds::Result<ds::Document> find_one(const ds::Collection &c, const ds::Filter &f,
                                    const ds::Fields &fields = {}) override;
  ds::Result<std::vector<ds::Document>> find_many(const ds::Collection &c, const ds::Filter &f,
                                                  const ds::Fields &fields = {}) override;
  ds::Result<std::string> insert_one(const ds::Collection &c, const ds::Document &d) override;
  ds::Result<std::size_t> insert_many(const ds::Collection &c,
                                      const std::vector<ds::Document> &d) override;
  ds::Result<std::size_t> update(const ds::Collection &c, const ds::Filter &f,
                                 const ds::Change &change) override;
  ds::Result<std::size_t> remove(const ds::Collection &c, const ds::Filter &f) override;
  ds::Result<bool> claim_once(const ds::Collection &c, const std::string &id,
                              const std::string &field = "consumed") override;
  ds::Result<std::string> next_number(const std::string &prefix) override;
  /// All companies' documents are in xpmile.document. As on MongoDB, what is
  /// uploaded is kept but not listed.
  ds::Result<std::string> add_document(const std::string &company,
                                       const ds::Document &d) override;
  ds::Result<std::vector<ds::Document>> find_documents(const std::string &company,
                                                       const ds::Filter &f) override;
  ds::Result<std::string> put_file(const std::string &name, const std::string &content_type,
                                   const std::vector<std::uint8_t> &data) override;
  ds::Result<std::vector<std::uint8_t>> get_file(const std::string &name) override;
  ds::Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &id) override;
  ds::Result<bool> remove_file(const std::string &id) override;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace sqldb

#endif // SQLDB_SQL_STORE_HPP
