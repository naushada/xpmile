"""No password, cookie, key or token may reach the server's log."""
import common
from common import call, cookie_of, start

common.EXTRA_ARGS = ["--email-from-password", "marker-mail-option"]
start()
LOGIN = "/api/v1/account/login"
status, headers, _ = call("POST", LOGIN, {"userId": "cust", "password": "pw-c"})
print("login", status)
session = cookie_of(headers)
call("GET", "/api/v1/account/account?accountCode=cust", cookie=session)
call("POST", LOGIN + "?token=marker-query", {"userId": "cust", "password": "marker-password"})
call("GET", "/api/v1/account/account?userId=cust&password=marker-url", key=True)

with open(common.server_log(), errors="replace") as f:
    log = f.read()
print("requests are logged:", "/api/v1/account/login" in log)
for name, secret in [("password", "marker-password"), ("accepted password", "pw-c"),
                     ("password in the address", "marker-url"), ("token in the address", "marker-query"),
                     ("API key", common.API_KEY), ("session cookie", session.split("=", 1)[1]),
                     ("mail password option", "marker-mail-option"), ("reply body", "cust name")]:
    print(name, "in the log:", secret in log)
