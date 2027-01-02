#include "ws_store.hpp"

#include "mongo_store.hpp" // the BSON codec
#include "wire.hpp"

namespace ds {
namespace {

Document request(const char *op) { return {{"v", wire::kVersion}, {"op", op}}; }

Document request(const char *op, const Collection &c) {
  Document r = request(op);
  r.emplace("ns", c.ns);
  r.emplace("coll", c.name);
  return r;
}

void add_fields(Document &r, const Fields &fields) {
  Array include, exclude;
  for (const auto &f : fields.include)
    include.emplace_back(f);
  for (const auto &f : fields.exclude)
    exclude.emplace_back(f);
  r.emplace("include", std::move(include));
  r.emplace("exclude", std::move(exclude));
}

/// Read the reply's value into @p out; a failed reply may carry a partial one.
void take(const Document &reply, Result<Document> &out) {
  out.value = std::get<Document>(reply.at("value"));
}
void take(const Document &reply, Result<std::vector<Document>> &out) {
  for (const auto &item : std::get<Array>(reply.at("value")))
    out.value.push_back(std::get<Document>(item));
}
void take(const Document &reply, Result<std::string> &out) {
  out.value = std::get<std::string>(reply.at("value"));
}
void take(const Document &reply, Result<std::size_t> &out) {
  out.value = static_cast<std::size_t>(
      std::get<std::int64_t>(reply.at("value")));
}
void take(const Document &reply, Result<bool> &out) {
  out.value = std::get<bool>(reply.at("value"));
}
void take(const Document &reply, Result<std::vector<std::uint8_t>> &out) {
  out.value = std::get<Bytes>(reply.at("value")).data;
}

} // namespace

template <typename T>
Document WsStore::call(const Document &req, Result<T> &out) {
  std::vector<std::uint8_t> body;
  try {
    body = mongo_encode(req);
  } catch (const std::exception &) {
    out.status = Status::Invalid;
    out.error = "request too large";
    return {};
  }

  const auto sent = dbproto::build_request(DbOp::STORE, {}, {}, body);
  dbproto::DbResponse rsp;
  const bool parsed =
      dbproto::parse_response(m_dispatcher.dispatch(sent.second), rsp);
  out.status = Status::Unavailable;
  if (!parsed || !rsp.ok) {
    out.error = rsp.errmsg == "unknown op"
                    ? "the agent is too old for this server: update wsdbagent"
                    : rsp.errmsg;
    return {};
  }
  try {
    Document reply = mongo_decode(rsp.data);
    out.status = static_cast<Status>(std::get<std::int64_t>(reply.at("status")));
    out.error = std::get<std::string>(reply.at("error"));
    // A refused request has no value to read.
    if (!std::holds_alternative<std::nullptr_t>(reply.at("value")))
      take(reply, out);
    return reply;
  } catch (const std::exception &) {
    out.status = Status::Unavailable;
    out.error = "malformed reply from the agent";
    return {};
  }
}

Result<Document> WsStore::find_one(const Collection &c, const Filter &f,
                                   const Fields &fields) {
  Document r = request("find_one", c);
  r.emplace("filter", wire::encode(f));
  add_fields(r, fields);
  Result<Document> out;
  call(r, out);
  return out;
}

Result<std::vector<Document>> WsStore::find_many(const Collection &c,
                                                 const Filter &f,
                                                 const Fields &fields) {
  Document r = request("find_many", c);
  r.emplace("filter", wire::encode(f));
  add_fields(r, fields);
  Result<std::vector<Document>> out;
  call(r, out);
  return out;
}

Result<std::string> WsStore::insert_one(const Collection &c, const Document &d) {
  Document r = request("insert_one", c);
  r.emplace("doc", d);
  Result<std::string> out;
  call(r, out);
  return out;
}

// An agent from before documents had operations of their own answers
// "bad request"; it keeps them in MongoDB, where the defaults are right.
Result<std::string> WsStore::add_document(const std::string &company,
                                          const Document &d) {
  Document r = request("add_document");
  r.emplace("company", company);
  r.emplace("doc", d);
  Result<std::string> out;
  call(r, out);
  if (out.status == Status::Invalid && out.error == "bad request")
    return IDataStore::add_document(company, d);
  return out;
}

Result<std::vector<Document>> WsStore::find_documents(const std::string &company,
                                                      const Filter &f) {
  Document r = request("find_documents");
  r.emplace("company", company);
  r.emplace("filter", wire::encode(f));
  Result<std::vector<Document>> out;
  call(r, out);
  if (out.status == Status::Invalid && out.error == "bad request")
    return IDataStore::find_documents(company, f);
  return out;
}

Result<std::size_t> WsStore::insert_many(const Collection &c,
                                         const std::vector<Document> &d) {
  Array docs;
  for (const auto &one : d)
    docs.emplace_back(one);
  Document r = request("insert_many", c);
  r.emplace("docs", std::move(docs));
  Result<std::size_t> out;
  call(r, out);
  return out;
}

Result<std::size_t> WsStore::update(const Collection &c, const Filter &f,
                                    const Change &change) {
  Document r = request("update", c);
  r.emplace("filter", wire::encode(f));
  r.emplace("change", wire::encode(change));
  Result<std::size_t> out;
  call(r, out);
  return out;
}

Result<std::size_t> WsStore::remove(const Collection &c, const Filter &f) {
  Document r = request("remove", c);
  r.emplace("filter", wire::encode(f));
  Result<std::size_t> out;
  call(r, out);
  return out;
}

Result<bool> WsStore::claim_once(const Collection &c, const std::string &id,
                                 const std::string &field) {
  Document r = request("claim_once", c);
  r.emplace("id", id);
  r.emplace("field", field);
  Result<bool> out;
  call(r, out);
  return out;
}

Result<std::string> WsStore::next_number(const std::string &prefix) {
  Document r = request("next_number");
  r.emplace("prefix", prefix);
  Result<std::string> out;
  call(r, out);
  return out;
}

Result<std::string> WsStore::put_file(const std::string &name,
                                      const std::string &content_type,
                                      const std::vector<std::uint8_t> &data) {
  Document r = request("put_file");
  r.emplace("name", name);
  r.emplace("type", content_type);
  r.emplace("data", Bytes{data});
  Result<std::string> out;
  call(r, out);
  return out;
}

Result<std::vector<std::uint8_t>> WsStore::get_file(const std::string &name) {
  Document r = request("get_file");
  r.emplace("name", name);
  Result<std::vector<std::uint8_t>> out;
  call(r, out);
  return out;
}

Result<std::vector<std::uint8_t>>
WsStore::get_file_by_id(const std::string &id) {
  Document r = request("get_file_by_id");
  r.emplace("id", id);
  Result<std::vector<std::uint8_t>> out;
  call(r, out);
  return out;
}

Result<bool> WsStore::remove_file(const std::string &id) {
  Document r = request("remove_file");
  r.emplace("id", id);
  Result<bool> out;
  call(r, out);
  return out;
}

} // namespace ds
