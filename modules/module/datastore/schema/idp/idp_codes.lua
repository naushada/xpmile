-- idp.idp_codes: authorization codes, used once.
-- No request principal can reach it.

return {
  collection = "idp_codes",
  namespace  = "idp",
  version    = 1,
  once   = "consumed",
  expiry = { field = "expiresAt", after = 0 },
  fields = {
    client_id             = { type = "string" },
    redirect_uri          = { type = "string" },
    scope                 = { type = "string" },
    nonce                 = { type = "string" },
    code_challenge        = { type = "string" },
    code_challenge_method = { type = "string" },
    user_sub              = { type = "string" },
    user_email            = { type = "string" },
    user_name             = { type = "string" },
    user_role             = { type = "string" },
    expiresAt             = { type = "int" },
    consumed              = { type = "bool" },
  },
}
