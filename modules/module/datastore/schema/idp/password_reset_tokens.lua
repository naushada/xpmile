-- idp.password_reset_tokens: password reset links, deleted once used.
-- No request principal can reach it.

return {
  collection = "password_reset_tokens",
  namespace  = "idp",
  version    = 1,
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    accountCode = { type = "string", required = true },
    email       = { type = "string" },
    createdAt   = { type = "int" },
    expiresAt   = { type = "int" },
  },
}
