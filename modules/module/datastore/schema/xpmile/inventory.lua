-- xpmile.inventory: stock records. Nothing enforces these access rules yet.
local staff = { Admin = "rw", Employee = "rw", service = "rw" }
local mine  = { Admin = "rw", Employee = "rw", service = "rw", Customer = "r" }

return {
  collection = "inventory",
  namespace  = "xpmile",
  version    = 1,
  access     = staff,
  owner      = { field = "accountCode", equals = "principal.account_code" },
  operations = {
    read   = { Admin = "any", service = "any", Employee = "any", Customer = "own" },
    insert = { Admin = "any", service = "any", Employee = "any" },
    update = { Admin = "any", service = "any", Employee = "any" },
    delete = { Admin = "any", service = "any" },
  },
  fields = {
    accountCode        = { type = "string", index = true, access = mine },
    sku                = { type = "string", index = true, access = mine },
    productDescription = { type = "string", access = mine },
    qty                = { type = "int", access = mine },
    currentDate = { type = "string" },
    currentTime = { type = "string" },
    shelf       = { type = "string" },
    rowNumber   = { type = "string" },
    createdBy   = { type = "string" },
  },
}
