"""The identity provider, in remote mode: the agent signs the tokens."""
import base64, hashlib, json, time, urllib.parse
from common import call, cookie_of, fail, start

start(database="idp")


def request(method, path, form=None, cookie=None, auth=None):
    status, headers, text = call(method, path, form=form, cookie=cookie,
                                 headers={"Authorization": auth} if auth else None)
    return status, headers.get("Location") or "" if headers else "", cookie_of(headers) if headers else "", text


def decode(part):
    return json.loads(base64.urlsafe_b64decode(part + "=" * (-len(part) % 4)))


verifier = "v" * 50
challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).decode().rstrip("=")
query = {"response_type": "code", "client_id": "app", "redirect_uri": "https://app.test/cb", "scope": "openid email",
         "state": "st", "nonce": "no", "code_challenge": challenge, "code_challenge_method": "S256"}
authorize = "/api/v1/idp/authorize?" + urllib.parse.urlencode(query)
LOGIN = "/api/v1/idp/login"
RESET = "/api/v1/idp/password/reset_"

# the server reads the client list every 60 s, the first time before the agent is connected
for _ in range(100):
    if request("GET", authorize)[0] == 302:
        break
    time.sleep(1)
else:
    fail("the test client was never loaded")

s, _, _, d = request("GET", "/api/v1/idp/jwks")
print("jwks", s, [k["kid"] for k in json.loads(d)["keys"]])
print("unknown client", request("GET", authorize.replace("client_id=app", "client_id=zzz"))[0])
s, location, pending, _ = request("GET", authorize)
print("authorize, signed out", s, location, pending.split("=")[0])
print("wrong password", request("POST", LOGIN, {"user": "alice", "password": "bad"}, pending)[0])
print("unknown user", request("POST", LOGIN, {"user": "mallory", "password": "bad"}, pending)[0])
s, _, session, d = request("POST", LOGIN, {"user": "alice", "password": "pw-smoke"}, pending)
print("login", s, session.split("=")[0], json.loads(d).get("redirect_to", d)[:40])
s, location, _, d = request("GET", authorize, cookie=session)
code = urllib.parse.parse_qs(urllib.parse.urlparse(location).query).get("code", [""])[0]
print("authorize, signed in", s, location.split("?")[0], "code" if code else d)
form = {"grant_type": "authorization_code", "code": code, "code_verifier": verifier, "client_id": "app",
        "redirect_uri": "https://app.test/cb"}
print("wrong verifier", request("POST", "/api/v1/idp/token", dict(form, code_verifier="w" * 50))[3])
s, _, _, d = request("POST", "/api/v1/idp/token", form)
tokens = json.loads(d)
header, payload, _ = tokens.get("id_token", "..").split(".")
claims = decode(payload) if payload else {}
print("token", s, decode(header) if header else d,
      {k: v for k, v in sorted(claims.items()) if k not in ("iat", "exp")})
print("code again", request("POST", "/api/v1/idp/token", form)[3])
s, _, _, d = request("GET", "/api/v1/idp/userinfo", auth="Bearer " + tokens.get("access_token", "x"))
print("userinfo", s, sorted(json.loads(d).items()))
print("userinfo, bad token", request("GET", "/api/v1/idp/userinfo", auth="Bearer nope")[0])
print("reset request", request("POST", RESET + "request", {"email": "alice@corp.test"})[0])
print("reset request, unknown", request("POST", RESET + "request", {"email": "no@corp.test"})[0])
new = {"token": "RT1", "new_password": "brand-new-password"}
print("reset confirm", request("POST", RESET + "confirm", new)[0])
print("reset token again", request("POST", RESET + "confirm", new)[0])
s, location, _, _ = request("GET", authorize, cookie=session)
print("old session after reset", s, location)
pending = request("GET", authorize)[2]
s, _, session, _ = request("POST", LOGIN, {"user": "alice", "password": "brand-new-password"}, pending)
print("login, new password", s)
s, location, _, _ = request("POST", "/api/v1/idp/end_session?client_id=app&post_logout_redirect_uri="
                            + urllib.parse.quote("https://app.test/bye", safe=""), cookie=session)
print("end session", s, location)
print("after end session", request("GET", authorize, cookie=session)[1])
