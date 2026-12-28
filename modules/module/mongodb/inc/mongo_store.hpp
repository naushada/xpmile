#ifndef MONGO_STORE_HPP
#define MONGO_STORE_HPP

#include <optional>

#include <bsoncxx/document/value.hpp>

#include "datastore.hpp"
#include "mongodbc.hpp"

namespace ds {

/// The filter as MongoDB sees it; empty if a field name or value is invalid.
std::optional<bsoncxx::document::value> mongo_filter(const Filter &f);
/// The update document; empty if the change is empty or invalid.
std::optional<bsoncxx::document::value> mongo_update(const Change &c);

/// A document as BSON bytes, types preserved; throws if it cannot be encoded.
std::vector<std::uint8_t> mongo_encode(const Document &d);
/// Throws if the bytes are not one valid BSON document.
Document mongo_decode(const std::vector<std::uint8_t> &bytes);

/// A document as relaxed JSON, for code that parses configuration text.
std::string mongo_json(const Document &d);

/// IDataStore on MongoDB, over MongodbClient's connection pool.
class MongoStore : public IDataStore {
public:
  explicit MongoStore(MongodbClient &client) : m_client(client) {}

  Result<Document> find_one(const Collection &c, const Filter &f,
                            const Fields &fields = {}) override;
  Result<std::vector<Document>> find_many(const Collection &c, const Filter &f,
                                          const Fields &fields = {}) override;
  Result<std::string> insert_one(const Collection &c, const Document &d) override;
  Result<std::size_t> insert_many(const Collection &c,
                                  const std::vector<Document> &d) override;
  Result<std::size_t> update(const Collection &c, const Filter &f,
                             const Change &change) override;
  Result<std::size_t> remove(const Collection &c, const Filter &f) override;
  Result<bool> claim_once(const Collection &c, const std::string &id,
                          const std::string &field = "consumed") override;
  Result<std::string> next_number(const std::string &prefix) override;
  Result<std::string> put_file(const std::string &name,
                               const std::string &content_type,
                               const std::vector<std::uint8_t> &data) override;
  Result<std::vector<std::uint8_t>> get_file(const std::string &name) override;
  Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &id) override;
  Result<bool> remove_file(const std::string &id) override;

private:
  MongodbClient &m_client;
};

} // namespace ds

#endif // MONGO_STORE_HPP
