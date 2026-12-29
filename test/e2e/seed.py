"""Print the script that loads one suite's starting data: seed.py BACKEND SUITE.

The records are the same for every backend; only the loader differs. Passwords
are hashed and the signing key is generated here, so no secret is committed.
"""
import base64, hashlib, json, os, subprocess, sys


def password_hash(password):
    salt = os.urandom(16)
    key = hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 100000, 32)
    b64 = lambda b: base64.b64encode(b).decode()
    return "$pbkdf2-sha256$i=100000$%s$%s" % (b64(salt), b64(key))


def account(code, role, password=None, **extra):
    login = {"accountCode": code}
    if password:
        login["passwordHash"] = password_hash(password)
    person = {"role": role, "name": code + " name", "email": code + "@corp.test"}
    return dict({"loginCredentials": login, "personalInfo": person}, **extra)


def accounts():
    return {
        "xpmile.account": [
            account("admin", "Admin", "pw-a"),
            account("emp", "Employee", "pw-e"),
            account("cust", "Customer", "pw-c", awbPrefix="CU",
                    since={"$date": "1970-01-01T00:00:00Z"}, rate=2.5, count=3,
                    tags=["a", "b"]),
            account("cust2", "Customer", "pw-d"),
            # its hash lives in the identity provider's database
            account("moved", "Customer"),
        ],
        "idp.account": [{"accountCode": "moved", "passwordHash": password_hash("pw-m")}],
    }


def inventory():
    return {"xpmile.inventory": []}


def shipments():
    return {"xpmile.shipping": [], "xpmile.counters": []}


def documents():
    return {"xpmile.acme": [{"corporate": "acme", "userId": "u1", "file": "f1"}],
            "xpmile.account": [account("cust", "Customer", "pw-c")]}


def logs():
    return {"xpmile.account": [account("cust", "Customer", "pw-c")]}


def idp():
    def openssl(*args, input=None):
        return subprocess.run(("openssl",) + args, input=input, check=True, capture_output=True).stdout

    private = openssl("genrsa", "2048")
    public = openssl("rsa", "-pubout", input=private)
    return {
        "idp.idp_signing_keys": [{"kid": "k1", "alg": "RS256", "publicKeyPem": public.decode(),
                                  "privateKeyPem": private.decode(), "active": True,
                                  "createdAt": 1, "notAfter": 0}],
        "idp.idp_clients": [{"_id": "app", "clientName": "App", "redirectUris": ["https://app.test/cb"],
                             "postLogoutRedirectUris": ["https://app.test/bye"]}],
        "idp.account": [{"accountCode": "alice", "email": "alice@corp.test", "name": "Alice",
                         "role": "Admin", "passwordHash": password_hash("pw-smoke")}],
        "idp.password_reset_tokens": [{"_id": "RT1", "accountCode": "alice", "expiresAt": 2000000000}],
    }


def mongodb(records):
    # The "xpmile" namespace is whichever database the connection URI names.
    print("for (const d of ['shopdb', 'idp']) db.getSiblingDB(d).dropDatabase();")
    for name, rows in records.items():
        space, collection = name.split(".")
        if rows:
            database = "shopdb" if space == "xpmile" else space
            print("db.getSiblingDB(%s).getCollection(%s).insertMany(EJSON.parse(%s));"
                  % (json.dumps(database), json.dumps(collection), json.dumps(json.dumps(rows))))


backend, suite = sys.argv[1], sys.argv[2]
{"mongodb": mongodb}[backend]({"accounts": accounts, "inventory": inventory, "shipments": shipments, "documents": documents, "logs": logs, "idp": idp}[suite]())
