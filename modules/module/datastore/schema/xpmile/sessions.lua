-- xpmile.sessions: signed-in users.
-- No request principal can reach it.

return {
  collection = "sessions",
  namespace  = "xpmile",
  version    = 1,
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    accountCode     = { type = "string", required = true },
    role            = { type = "string" },
    authMethod      = { type = "string" },
    provider        = { type = "string" },
    subject         = { type = "string" },
    idpRefreshToken = { type = "string" },
    createdAt       = { type = "int" },
    lastSeenAt      = { type = "int" },
    expiresAt       = { type = "int" },
  },
}
