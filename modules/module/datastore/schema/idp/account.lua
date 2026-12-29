-- idp.account: sign-in details for the identity provider.
-- No request principal can reach it.

return {
  collection = "account",
  namespace  = "idp",
  version    = 1,
  fields = {
    accountCode       = { type = "string", required = true, unique = true },
    passwordHash      = { type = "string" },
    email             = { type = "string", index = true },
    name              = { type = "string" },
    role              = { type = "string" },
    passwordUpdatedAt = { type = "int" },
  },
}
