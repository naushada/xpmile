#ifndef WS_STORE_HPP
#define WS_STORE_HPP

#include "datastore.hpp"
#include "wsdbproxy.hpp"

namespace ds {

/// IDataStore in remote mode: every operation is run by wsdbagent.
class WsStore : public IDataStore {
public:
  explicit WsStore(IWsDispatcher &dispatcher) : m_dispatcher(dispatcher) {}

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
  Result<std::string> add_document(const std::string &company,
                                   const Document &d) override;
  Result<std::vector<Document>> find_documents(const std::string &company,
                                               const Filter &f) override;
  Result<std::string> put_file(const std::string &name,
                               const std::string &content_type,
                               const std::vector<std::uint8_t> &data) override;
  Result<std::vector<std::uint8_t>> get_file(const std::string &name) override;
  Result<std::vector<std::uint8_t>> get_file_by_id(const std::string &id) override;
  Result<bool> remove_file(const std::string &id) override;

private:
  /// Send one operation; the status and error of the reply go into @p out.
  template <typename T> Document call(const Document &request, Result<T> &out);
  IWsDispatcher &m_dispatcher;
};

} // namespace ds

#endif // WS_STORE_HPP
