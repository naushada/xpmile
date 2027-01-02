#ifndef DATASTORE_HPP
#define DATASTORE_HPP

/**
 * @file datastore.hpp
 * @brief The database layer that belongs to neither MongoDB nor SQL
 *        (docs/design/sqldb/sqldb-design.md, section 2).
 */

#include "query.hpp"

namespace ds {

enum class Status { Ok, NotFound, Forbidden, Invalid, Unavailable };

template <typename T> struct Result {
  Status      status = Status::Ok;
  T           value{};
  std::string error; ///< for logs; never holds record values
  bool ok() const { return status == Status::Ok; }
};

/**
 * Every record has a text `_id`, generated when the caller supplies none.
 * No match is an empty result, never an error.
 */
class IDataStore {
public:
  virtual ~IDataStore() = default;

  /// NotFound when nothing matches.
  virtual Result<Document> find_one(const Collection &c, const Filter &f,
                                    const Fields &fields = {}) = 0;
  /// Ok with an empty list when nothing matches.
  virtual Result<std::vector<Document>> find_many(const Collection &c,
                                                  const Filter &f,
                                                  const Fields &fields = {}) = 0;
  /// The new record's id.
  virtual Result<std::string> insert_one(const Collection &c,
                                         const Document &d) = 0;
  /// How many were inserted; a failing record does not stop the others.
  virtual Result<std::size_t> insert_many(const Collection &c,
                                          const std::vector<Document> &d) = 0;
  /// Changes all matching records; returns how many matched.
  virtual Result<std::size_t> update(const Collection &c, const Filter &f,
                                     const Change &change) = 0;
  /// Returns how many were removed.
  virtual Result<std::size_t> remove(const Collection &c, const Filter &f) = 0;
  /// Sets @p field on the record. True for exactly one caller, ever.
  virtual Result<bool> claim_once(const Collection &c, const std::string &id,
                                  const std::string &field = "consumed") = 0;
  /// The next AWB number, prefixed.
  virtual Result<std::string> next_number(const std::string &prefix) = 0;

  /// A company's document; @p company may be empty. As MongoDB has them, one
  /// collection per company, unless a store keeps them otherwise.
  virtual Result<std::string> add_document(const std::string &company,
                                           const Document &d) {
    return insert_one(
        {"xpmile", company.empty() ? "attachment" : company + "_attachment"}, d);
  }
  /// A company's documents, without their ids. Uploads are stored under another
  /// name than this reads, so here they are not listed.
  virtual Result<std::vector<Document>> find_documents(const std::string &company,
                                                       const Filter &f) {
    return find_many({"xpmile", company}, f, {{}, {"_id"}});
  }

  virtual Result<std::string> put_file(const std::string &name,
                                       const std::string &content_type,
                                       const std::vector<std::uint8_t> &data) = 0;
  virtual Result<std::vector<std::uint8_t>> get_file(const std::string &name) = 0;
  virtual Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &id) = 0;
  virtual Result<bool> remove_file(const std::string &id) = 0;
};

} // namespace ds

#endif // DATASTORE_HPP
