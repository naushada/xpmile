#include "db_options.hpp"

namespace {

DbOptions fail(const std::string &why) {
  DbOptions o;
  o.error = why;
  return o;
}

} // namespace

DbOptions resolve_db_options(const DbOptionsInput &in) {
  if (!in.location.empty() && in.location != "local" && in.location != "remote")
    return fail("--db-location must be local or remote");
  if (in.location == "local" && in.remote_db)
    return fail("--remote-db contradicts --db-location local");

  DbOptions o;
  o.remote = in.remote_db || in.location == "remote";

  if (!o.remote) {
    if (!in.agent_port.empty() || !in.tls_cert.empty() ||
        !in.tls_key.empty() || !in.tls_ca.empty())
      return fail("--agent-port and --tls-* need --db-location remote");
    // The URI holds a password, so the message does not repeat it.
    if (!in.uri.empty() && in.uri.rfind("mongodb://", 0) != 0 &&
        in.uri.rfind("mongodb+srv://", 0) != 0)
      return fail("--mongo-db-uri must start with mongodb:// or mongodb+srv://");
    return o;
  }

  if (in.tls_cert.empty() || in.tls_key.empty() || in.tls_ca.empty())
    return fail("--db-location remote needs --tls-cert, --tls-key and --tls-ca");
  return o;
}
