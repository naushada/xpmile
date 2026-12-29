-- idp.idp_clients: registered applications; the _id is the client id.
-- No request principal can reach it.

return {
  collection = "idp_clients",
  namespace  = "idp",
  version    = 1,
  fields = {
    clientName             = { type = "string" },
    clientSecretHash       = { type = "string" },
    redirectUris           = { type = "array", of = "string", table = "idp_client_redirect_uri" },
    postLogoutRedirectUris = { type = "array", of = "string", table = "idp_client_post_logout_uri" },
    scopes                 = { type = "array", of = "string", table = "idp_client_scope" },
    grantTypes             = { type = "array", of = "string", table = "idp_client_grant_type" },
  },
}
