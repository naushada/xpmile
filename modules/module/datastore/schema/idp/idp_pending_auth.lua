-- idp.idp_pending_auth: sign-ins awaiting a password.
-- No request principal can reach it.

return {
  collection = "idp_pending_auth",
  namespace  = "idp",
  version    = 1,
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    client_id             = { type = "string" },
    redirect_uri          = { type = "string" },
    scope                 = { type = "string" },
    nonce                 = { type = "string" },
    code_challenge        = { type = "string" },
    code_challenge_method = { type = "string" },
    state                 = { type = "string" },
    expiresAt             = { type = "int" },
  },
}
