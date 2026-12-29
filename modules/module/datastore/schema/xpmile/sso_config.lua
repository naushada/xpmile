-- xpmile.sso_config: single sign-on providers, one record.
local admin = { Admin = "rw" }

return {
  collection = "sso_config",
  namespace  = "xpmile",
  version    = 1,
  access     = admin,
  operations = {
    read   = { Admin = "any" },
    insert = { Admin = "any" },
    update = { Admin = "any" },
  },
  fields = {
    publicBaseUrl = { type = "string" },
    providers = { type = "array", table = "sso_provider", fields = {
      id           = { type = "string", required = true },
      protocol     = { type = "string", required = true, values = { "oidc", "saml" } },
      clientSecret = { type = "string", access = { Admin = "w" } },
      displayName    = { type = "string" },
      issuer         = { type = "string" },
      clientId       = { type = "string" },
      idpEntityId    = { type = "string" },
      idpSsoUrl      = { type = "string" },
      idpSigningCert = { type = "string" },
      spEntityId     = { type = "string" },
      defaultRole    = { type = "string" },
      scopes              = { type = "json" },
      allowedEmailDomains = { type = "json" },
      groupRoleMap        = { type = "json" },
    }},
  },
}
