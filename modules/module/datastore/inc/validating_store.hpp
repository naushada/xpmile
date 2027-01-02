#ifndef DATASTORE_VALIDATING_STORE_HPP
#define DATASTORE_VALIDATING_STORE_HPP

/**
 * @file validating_store.hpp
 * @brief Checks every write against the collection's schema, the same way for
 *        both backends (docs/design/sqldb/sqldb-design.md, section 4).
 */

#include "schema.hpp"

#include <functional>

namespace ds {

/// Why @p record may not be inserted; empty when it may. Never holds values.
std::string check_insert(const Schema &schema, const Document &record);

/// Why @p change may not be made; empty when it may. Never holds values.
std::string check_change(const Schema &schema, const Change &change);

/// Keyed by "namespace.collection".
using Schemas = std::map<std::string, Schema>;

/**
 * Passes everything to another store, after checking what is written. A
 * collection without a schema is not checked. Reads, removes, claim_once and
 * files pass through: records already stored are never judged.
 */
class ValidatingStore : public IDataStore {
public:
  /// Report: tell, but write anyway. Enforce: tell, and refuse as Invalid.
  enum class Mode { Report, Enforce };
  using Reporter = std::function<void(const std::string &)>;

  ValidatingStore(IDataStore &inner, const Schemas &schemas, Mode mode,
                  Reporter report)
      : inner_(inner), schemas_(schemas), mode_(mode), report_(std::move(report)) {}

  Result<std::string> insert_one(const Collection &c, const Document &d) override;
  Result<std::size_t> insert_many(const Collection &c,
                                  const std::vector<Document> &d) override;
  Result<std::size_t> update(const Collection &c, const Filter &f,
                             const Change &change) override;

  Result<Document> find_one(const Collection &c, const Filter &f,
                            const Fields &fields = {}) override {
    return inner_.find_one(c, f, fields);
  }
  Result<std::vector<Document>> find_many(const Collection &c, const Filter &f,
                                          const Fields &fields = {}) override {
    return inner_.find_many(c, f, fields);
  }
  Result<std::size_t> remove(const Collection &c, const Filter &f) override {
    return inner_.remove(c, f);
  }
  Result<bool> claim_once(const Collection &c, const std::string &id,
                          const std::string &field = "consumed") override {
    return inner_.claim_once(c, id, field);
  }
  Result<std::string> next_number(const std::string &prefix) override {
    return inner_.next_number(prefix);
  }
  // The store behind decides where documents go.
  Result<std::string> add_document(const std::string &company,
                                   const Document &d) override {
    return inner_.add_document(company, d);
  }
  Result<std::vector<Document>> find_documents(const std::string &company,
                                               const Filter &f) override {
    return inner_.find_documents(company, f);
  }
  Result<std::string> put_file(const std::string &name, const std::string &content_type,
                               const std::vector<std::uint8_t> &data) override {
    return inner_.put_file(name, content_type, data);
  }
  Result<std::vector<std::uint8_t>> get_file(const std::string &name) override {
    return inner_.get_file(name);
  }
  Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &id) override {
    return inner_.get_file_by_id(id);
  }
  Result<bool> remove_file(const std::string &id) override {
    return inner_.remove_file(id);
  }

private:
  const Schema *schema_for(const Collection &c) const;
  /// True when the write must be refused.
  bool refuses(const Collection &c, const std::string &why) const;

  IDataStore    &inner_;
  const Schemas &schemas_;
  Mode           mode_;
  Reporter       report_;
};

} // namespace ds

#endif // DATASTORE_VALIDATING_STORE_HPP
