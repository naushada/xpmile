-- idp.idp_signing_keys: token signing keys; at most one active.
-- No request principal can reach it.

return {
  collection = "idp_signing_keys",
  namespace  = "idp",
  version    = 1,
  unique_where = { { fields = { "active" }, where = { active = true } } },
  fields = {
    kid           = { type = "string", required = true, unique = true },
    alg           = { type = "string", values = { "RS256" } },
    publicKeyPem  = { type = "string" },
    privateKeyPem = { type = "string" },
    active        = { type = "bool" },
    createdAt     = { type = "int" },
    notAfter      = { type = "int" },
  },
}
