import re, urllib.parse
from common import call, cookie_of, show, start

start()
A = "/api/v1/account/account"
LOGIN = "/api/v1/account/login"
who = {"nobody": {}, "key": {"key": True}}
for user, password in [("admin", "pw-a"), ("emp", "pw-e"), ("cust", "pw-c"), ("moved", "pw-m")]:
    _, headers, _ = show("login " + user, "POST", LOGIN, {"userId": user, "password": password})
    who[user] = {"cookie": cookie_of(headers)}
show("login wrong password", "POST", LOGIN, {"userId": "cust", "password": "no"})
show("login unknown user", "POST", LOGIN, {"userId": "zed", "password": "no"})
show("login operator as value", "POST", LOGIN, {"userId": {"$ne": None}, "password": "x"})

reads = ["", "?accountCode=cust", "?accountCode=cust2", "?accountCode=nope", "?userId=cust&password=pw-c"]
for name, caller in who.items():
    for query in reads:
        show("GET %s %s" % (name, query or "(all)"), "GET", A + query, **caller)

for name, caller in who.items():
    new = {"loginCredentials": {"accountCode": "new-" + name, "accountPassword": "pw-n"},
           "personalInfo": {"role": "Customer", "name": "N", "n": 5, "f": 2.5, "big": 9999999999},
           "awbPrefix": "NW"}
    show("POST %s create" % name, "POST", A, new, **caller)
show("new account can log in", "POST", LOGIN, {"userId": "new-admin", "password": "pw-n"})
show("POST invalid json", "POST", A, "{nope", key=True)

changes = [("own name", "cust", {"personalInfo": {"name": "Renamed"}}),
           ("own role", "cust", {"personalInfo": {"role": "Admin"}}),
           ("other account", "cust2", {"personalInfo": {"name": "Z"}}),
           ("unknown account", "nope", {"personalInfo": {"name": "Z"}}),
           ("blank password", "cust2", {"loginCredentials": {"accountPassword": ""}})]
for name in ["nobody", "cust", "emp", "admin", "key"]:
    for label, target, body in changes:
        show("PUT %s: %s" % (name, label), "PUT", A + "?userId=" + target, body, **who[name])
for label, body in [("clashing field names", {"personalInfo": "x", "personalInfo.name": "y"}),
                    ("field name starting with $", {"$where": "1"})]:
    show("PUT " + label, "PUT", A + "?userId=cust2", body, **who["admin"])
show("PUT own password", "PUT", A + "?userId=cust", {"loginCredentials": {"accountPassword": "pw-c2"}}, **who["cust"])
show("login with it", "POST", LOGIN, {"userId": "cust", "password": "pw-c2"})

shipment = {"shipment": {"isAutoGenerate": True, "senderInformation": {"accountNo": "cust"}}}
for label, path, body in [("single", "/api/v1/shipment/shipping", shipment),
                          ("bulk", "/api/v1/shipment/bulk/shipping", [shipment])]:
    status, _, text = call("POST", path, body, **who["admin"])
    print("shipment number prefix,", label, status, re.findall(r"[A-Z]{2,}(?=\d)", text))

for name, code in [("cust", "cust2"), ("emp", "cust2"), ("admin", ""), ("admin", "cust2"),
                   ("admin", "cust2"), ("key", "new-key")]:
    show("DELETE %s %s" % (name, code), "DELETE", A + ("?accountCode=" + code if code else ""), **who[name])
wide = 'x","loginCredentials.accountCode":{"$ne":null},"y":"'
show("DELETE cannot be widened", "DELETE", A + "?accountCode=" + urllib.parse.quote(wide), **who["admin"])
show("accounts at the end", "GET", A, **who["admin"])
