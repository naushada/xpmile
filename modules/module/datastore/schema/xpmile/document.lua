-- xpmile.document: company documents on PostgreSQL. MongoDB keeps them in a
-- collection per company instead. Nothing enforces access to them yet.
local staff = { Admin = "rw", Employee = "rw", service = "rw" }

return {
  collection = "document",
  namespace  = "xpmile",
  version    = 1,
  access     = staff,
  operations = {
    read   = { Admin = "any", service = "any", Employee = "any" },
    insert = { Admin = "any", service = "any", Employee = "any" },
  },
  fields = {
    corporate = { type = "string", index = true },
    userId    = { type = "string" },
    file      = { type = "string" },
    uploaded  = { type = "bool" }, -- sent through the API; not listed
    content   = { type = "json" }, -- whatever else the document holds
  },
}
