-- xpmile.account: accounts and their profiles.
-- The access rules state what the account routes enforce today.
local admin   = { Admin = "rw", service = "rw" }
local profile = { Admin = "rw", service = "rw", Employee = "r",  Customer = "r" }
local contact = { Admin = "rw", service = "rw", Employee = "rw", Customer = "rw" }
local secret  = { Admin = "w",  service = "w",  Employee = "w",  Customer = "w" }
local hidden  = { Admin = "-",  service = "-",  Employee = "-",  Customer = "-" }

return {
  collection = "account",
  namespace  = "xpmile",
  version    = 1,
  access     = profile,
  owner      = { field = "loginCredentials.accountCode",
                 equals = "principal.account_code" },
  operations = {
    read   = { Admin = "any", service = "any", Employee = "any", Customer = "own" },
    insert = { Admin = "any", service = "any" },
    update = { Admin = "any", service = "any", Employee = "own", Customer = "own" },
    delete = { Admin = "any", service = "any" },
  },
  fields = {
    isAccountCodeAutoGen = { type = "bool" },
    awbPrefix            = { type = "string" },
    loginCredentials = { type = "object", fields = {
      accountCode  = { type = "string", required = true, unique = true },
      passwordHash = { type = "string", access = secret },
    }},
    personalInfo = { type = "object", fields = {
      role          = { type = "string", required = true,
                        values = { "Admin", "Employee", "Customer" } },
      email         = { type = "string", index = true, case = "lower" },
      eventLocation = { type = "string" },
      name          = { type = "string", access = contact },
      contact       = { type = "string", access = contact },
      address       = { type = "string", access = contact },
      city          = { type = "string", access = contact },
      state         = { type = "string", access = contact },
      country       = { type = "string", access = contact },
      postalCode    = { type = "string", access = contact },
      photoBase64   = { type = "string", access = contact },
    }},
    customerInfo = { type = "object", access = admin, fields = {
      companyName       = { type = "string" },
      quotedAmount      = { type = "string" },
      tradingLicense    = { type = "string" },
      vat               = { type = "string" },
      currency          = { type = "string" },
      bankAccountNumber = { type = "string" },
      iban              = { type = "string" },
    }},
    ssoIdentities = { type = "array", table = "account_sso_identity", access = hidden,
      unique = { { "provider", "subject" } },
      fields = {
        provider = { type = "string", required = true },
        subject  = { type = "string", required = true },
      }},
  },
}
