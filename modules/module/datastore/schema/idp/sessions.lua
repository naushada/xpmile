-- idp.sessions: users signed in to the identity provider.
-- No request principal can reach it.

return {
  collection = "sessions",
  namespace  = "idp",
  version    = 1,
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    accountCode = { type = "string", required = true, index = true },
    email       = { type = "string" },
    name        = { type = "string" },
    role        = { type = "string" },
    createdAt   = { type = "int" },
    lastSeenAt  = { type = "int" },
    expiresAt   = { type = "int" },
  },
}
