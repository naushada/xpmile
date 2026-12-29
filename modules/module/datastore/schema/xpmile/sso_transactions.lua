-- xpmile.sso_transactions: sign-ons in progress. Kept an hour.
-- No request principal can reach it.

return {
  collection = "sso_transactions",
  namespace  = "xpmile",
  version    = 1,
  once   = "consumed",
  expiry = { field = "createdAt", after = 3600 },
  fields = {
    provider     = { type = "string", required = true },
    nonce        = { type = "string" },
    codeVerifier = { type = "string" },
    returnTo     = { type = "string" },
    createdAt    = { type = "int" },
    consumed     = { type = "bool" },
  },
}
