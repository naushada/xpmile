from common import show, start

start()
D = "/api/v1/document"


def post(label, body, **caller):
    show("POST " + label, "POST", D, body, **(caller or {"key": True}))


def get(label, query):
    show("GET " + label, "GET", D + query, key=True)


post("for a corporate", {"corporate": "acme", "userId": "u2", "file": "f2", "data": "x"})
post("without a corporate", {"userId": "u3", "file": "f3"})
post("signed out", {"corporate": "acme"}, cookie="x=y")
post("invalid json", "{nope")
post("array", [1])
post("empty body", "")
post("field name starting with $", {"corporate": "acme", "$where": "1"})
get("seeded corporate", "?corporate=acme")
get("by user and file", "?corporate=acme&userId=u1&file=f1")
get("wrong file", "?corporate=acme&userId=u1&file=nope")
get("unknown corporate", "?corporate=nope")
get("what was uploaded", "?corporate=acme_attachment")
get("another collection", "?corporate=account")
get("odd name", "?corporate=a%24b")
get("no corporate", "")
get("seeded corporate again", "?corporate=acme")
