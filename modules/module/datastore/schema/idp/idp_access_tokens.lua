-- idp.idp_access_tokens: access tokens.
-- No request principal can reach it.

return {
  collection = "idp_access_tokens",
  namespace  = "idp",
  version    = 1,
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    client_id = { type = "string" },
    sub       = { type = "string" },
    email     = { type = "string" },
    name      = { type = "string" },
    role      = { type = "string" },
    scope     = { type = "string" },
    expiresAt = { type = "int" },
  },
}
