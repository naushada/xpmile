from common import show, start

start()
I = "/api/v1/inventory"


def request(label, method, query="", body=None, key=True):
    show(label, method, I + query, body, key=key)


request("list when empty", "GET")
request("create", "POST", body={"sku": "A", "accountCode": "c1", "qty": 10, "name": "Box", "price": 2.5})
request("create second", "POST", body={"sku": "B", "accountCode": "c1", "qty": 5})
request("create other account", "POST", body={"sku": "A", "accountCode": "c2", "qty": 7})
request("create text qty", "POST", body={"sku": "T", "accountCode": "c3", "qty": "4"})
request("create invalid json", "POST", body="{nope")
request("create array", "POST", body=[{"sku": "Z"}])
request("create signed out", "POST", body={"sku": "N"}, key=False)
for q in ["", "?sku=A", "?accountCode=c1", "?sku=A&accountCode=c2", "?sku=nope",
          "?accountCode=%7B%22%24ne%22%3Anull%7D"]:
    request("GET " + (q or "(all)"), "GET", q)
for label, q in [("take 3", "?sku=A&accountCode=c1&qty=3"), ("add 2", "?sku=A&accountCode=c1&qty=2&isUpdate=true"),
                 ("by account, all its items", "?accountCode=c1&qty=1"), ("by sku, all accounts", "?sku=A&qty=1"),
                 ("unknown sku", "?sku=nope&qty=1"), ("no sku or account", "?qty=1"), ("on text qty", "?sku=T&qty=1"),
                 ("negative qty", "?sku=B&qty=-4"), ("qty with letters", "?sku=B&qty=1abc"),
                 ("qty not a number", "?sku=B&qty=abc"), ("qty missing", "?sku=B"),
                 ("qty too large", "?sku=B&qty=99999999999")]:
    request("PUT " + label, "PUT", q)
request("items at the end", "GET")
