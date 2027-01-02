import json
from common import call, show, start

start()
ONE = "/api/v1/shipment/shipping"
BULK = "/api/v1/shipment/bulk/shipping"
DELETE = "/api/v1/shipment/awblist"
ALL = ONE + "?fromDate=2000-01-01&toDate=2999-12-31"


def shipment(awb=None, account="cust", day="2026-01-05", country="AE", alt=None, ref=None):
    """A shipment as the screens send it: everything under "shipment"."""
    info = {"createdOn": day, "activity": [{"date": day, "event": "Document Created"}]}
    body = {"shipmentInformation": info, "senderInformation": {"accountNo": account},
            "receiverInformation": {"country": country, "name": "R"}}
    if awb:
        body["awbno"] = awb
    else:
        body["isAutoGenerate"] = True
    if alt:
        body["altRefNo"] = alt
    if ref:
        body["senderInformation"]["referenceNo"] = ref
    return {"shipment": body}


def get(label, query):
    show("GET " + label, "GET", ONE + query, key=True)


show("list when empty", "GET", ALL, key=True)
show("create, number generated", "POST", ONE, shipment(alt="ALT1", ref="S1"), key=True)
show("create, number given", "POST", ONE, shipment("W1", account="cust2", day="2026-02-10", country="SA", alt="ALT2"), key=True)
show("create without shipment", "POST", ONE, {"note": "x"}, key=True)
show("create invalid json", "POST", ONE, "{nope", key=True)
show("create array", "POST", ONE, [1], key=True)
show("create empty body", "POST", ONE, "", key=True)
show("create signed out", "POST", ONE, shipment("NO"))
show("bulk, one generated one given", "POST", BULK, [shipment(day="2026-03-01"), shipment("W3", day="2026-03-02")], key=True)
show("bulk with a non-object", "POST", BULK, [shipment("W4", day="2026-03-03"), 7], key=True)
show("bulk empty list", "POST", BULK, [], key=True)
show("bulk invalid json", "POST", BULK, "[nope", key=True)

get("by awb", "?awbNo=W1")
get("by two awbs", "?awbNo=W1,W3")
get("by awb, right account", "?awbNo=W1&accountCode=cust2")
get("by awb, other account", "?awbNo=W1&accountCode=cust")
get("unknown awb", "?awbNo=nope")
get("by alt ref", "?altRefNo=ALT1,ALT2")
get("by sender ref", "?senderRefNo=S1")
get("by date", "?fromDate=2026-02-01&toDate=2026-03-01")
get("by date and accounts", "?fromDate=2026-01-01&toDate=2026-12-31&accountCode=cust,cust2")
get("by date and country", "?fromDate=2026-01-01&toDate=2026-12-31&country=SA")
get("operator as value", "?awbNo=%7B%22%24ne%22%3Anull%7D")
get("no criteria", "")


def put(label, query, body):
    show("PUT " + label, "PUT", ONE + query, body, key=True)


put("one, set a field", "?shipmentNo=W1&isSingleShipment=true", {"shipment.receiverInformation.name": "Renamed"})
put("one, wrong account", "?shipmentNo=W1&isSingleShipment=true&accountCode=cust", {"shipment.altRefNo": "Z"})
put("add activity to two", "?shipmentNo=W1,W3", {"date": "2026-04-01", "event": "Picked Up"})
put("deliver", "?shipmentNo=W3", {"date": "2026-04-02", "event": "Proof of Delivery"})
put("after delivery", "?shipmentNo=W3", {"date": "2026-04-03", "event": "Lost"})
put("after delivery, one", "?shipmentNo=W3&isSingleShipment=true", {"shipment.altRefNo": "Z"})
put("unknown awb", "?shipmentNo=nope", {"date": "2026-04-01", "event": "x"})
get("after the updates", "?awbNo=W1,W3")
put("invalid json", "?shipmentNo=W1", "{nope")
put("one, invalid json", "?shipmentNo=W1&isSingleShipment=true", "{nope")
put("one, not an object", "?shipmentNo=W1&isSingleShipment=true", "[1]")
put("one, clashing fields", "?shipmentNo=W1&isSingleShipment=true", {"shipment": 1, "shipment.awbno": "x"})
put("one, field starting with $", "?shipmentNo=W1&isSingleShipment=true", {"$where": "1"})


def left():
    status, _, text = call("GET", ALL, key=True)
    print("   left:", sorted(s["shipment"].get("awbno", "") for s in json.loads(text)) if status == 200 else status)


# spreadsheet uploads send numbers in some text fields
sheet = shipment("W5", day="2026-05-01", alt=7001, ref=42)
sheet["shipment"]["shipmentInformation"].update(numberOfItems=1, weight=2.5, codAmount=0)
sheet["shipment"]["receiverInformation"]["phone"] = 971501234567
show("bulk with numbers", "POST", BULK, [sheet], key=True)
get("numbers, by alt ref", "?altRefNo=7001")
get("numbers, by sender ref and account", "?senderRefNo=42&accountCode=cust")
get("numbers, by date and account", "?fromDate=2026-05-01&toDate=2026-05-01&accountCode=cust")


def delete(label, query, **caller):
    show("DELETE " + label, "DELETE", DELETE + query, **(caller or {"key": True}))
    left()


delete("signed out", "?awbList=W1", cookie="x=y")
delete("nothing given", "")
delete("by awb list", "?awbList=W1,W3")
delete("by date", "?startDate=2000-01-01&endDate=2999-12-31")
delete("quote in the list", "?awbList=%22%7D%7D")
show("shipments at the end", "GET", ALL, key=True)
