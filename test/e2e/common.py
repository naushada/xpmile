"""Start the built server (local or remote database mode) and talk to it."""
import atexit, http.client, json, os, subprocess, sys, tempfile, time

BUILD = "/src/build"
PORT = 8099
API_KEY = "e2e-key"
_processes = []
_server = None
_restart = None
_logs = []
EXTRA_ARGS = []


def server_log():
    return [path for program, path in _logs if program.endswith("uniservice")][-1]


@atexit.register
def _stop():
    for p in _processes:
        p.kill()
    # not part of the answers: what the server said did not fit a schema
    for program, path in _logs:
        if program.endswith("uniservice"):
            with open(path, errors="replace") as f:
                for line in f:
                    if "does not fit its schema" in line or "schemas:" in line:
                        sys.stderr.write("schema| " + line.split(" ", 2)[-1])


def _spawn(args, env=None):
    log = tempfile.NamedTemporaryFile("w", delete=False)
    p = subprocess.Popen(args, env=env, stdout=log, stderr=subprocess.STDOUT)
    _processes.append(p)
    _logs.append((args[0], log.name))
    return p


def _certificates():
    d = tempfile.mkdtemp()
    run = lambda *a: subprocess.run(["openssl"] + list(a), cwd=d, check=True, capture_output=True)
    with open(d + "/san", "w") as f:
        f.write("subjectAltName=DNS:localhost\n")
    run("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.crt",
        "-days", "2", "-subj", "/CN=e2e-ca")
    for n in ("server", "client"):
        run("req", "-newkey", "rsa:2048", "-nodes", "-keyout", n + ".key", "-out", n + ".csr", "-subj", "/CN=localhost")
        run("x509", "-req", "-in", n + ".csr", "-CA", "ca.crt", "-CAkey", "ca.key", "-CAcreateserial",
            "-out", n + ".crt", "-days", "2", "-extfile", "san")
    return d


def fail(reason):
    """Stop the suite: show why, with the end of each program's log."""
    _dump(reason)
    raise SystemExit(reason)


def _dump(reason):
    print("@@@", reason, file=sys.stderr)
    for program, path in _logs:
        with open(path, errors="replace") as f:
            print("@@@", program, *f.readlines()[-25:], sep="\n", file=sys.stderr)


def start(database="shopdb"):
    """Start the server in the mode named by argv[1]; wait until it answers."""
    global _restart
    mode = sys.argv[1]
    uri = "mongodb://db:27017/" + database
    env = dict(os.environ, XPMILE_API_KEY=API_KEY, IDP_ISSUER="https://idp.test")
    args = [BUILD + "/uniservice", "--server-port", str(PORT), "--server-worker", "2",
            "--schema-dir", "/src/modules/module/datastore/schema"]
    sql = os.environ.get("E2E_BACKEND") == "postgres"
    database_args = ["--mongo-db-uri", uri, "--mongo-db-name", database]
    if sql:
        database_args = ["--db-backend", "sql", "--sql-uri", os.environ["E2E_SQL_URI"],
                         "--schema-dir", "/src/modules/module/datastore/schema"]
    if mode == "local":
        args += database_args[:4] if sql else ["--mongo-db-uri", uri]
    else:
        c = _certificates()
        args += ["--remote-db", "--tls-cert", c + "/server.crt", "--tls-key", c + "/server.key",
                 "--tls-ca", c + "/ca.crt"]

    def launch():
        global _server
        _stop()
        _processes.clear()
        _server = _spawn(args + EXTRA_ARGS, env)
        time.sleep(2)
        if mode == "remote":
            # stands in for the cloud router, which ends TLS in front of the server
            _spawn([sys.executable, "-B", "/e2e/tlsfront.py", c + "/server.crt", c + "/server.key"])
            time.sleep(1)
            _spawn([BUILD + "/wsdbagent", "--server-host", "localhost", "--server-port", "9443",
                    "--tls-ca", c + "/ca.crt", "--tls-cert", c + "/client.crt", "--tls-key", c + "/client.key",
                    ] + database_args)
        for _ in range(60):
            if call("GET", "/api/v1/account/account", key=True)[0] not in (None, 503):
                return
            time.sleep(0.5)
        fail("the server did not become ready")

    _restart = launch
    launch()


def call(method, path, body=None, key=False, cookie=None, headers=None, form=None):
    """(status, headers, text); status None when there is no reply."""
    h = dict(headers or {})
    if key:
        h["X-Api-Key"] = API_KEY
    if cookie:
        h["Cookie"] = cookie
    if form is not None:
        from urllib.parse import urlencode
        body, h["Content-Type"] = urlencode(form), "application/x-www-form-urlencoded"
    elif body is not None:
        body = body if isinstance(body, str) else json.dumps(body)
        h["Content-Type"] = "application/json"
    c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=30)
    try:
        c.request(method, path, body, h)
        r = c.getresponse()
        return r.status, r.headers, r.read().decode(errors="replace")
    except (OSError, http.client.HTTPException):
        return None, {}, ""


def cookie_of(headers):
    return (headers.get("Set-Cookie") or "").split(";")[0]


def _stable(value):
    """Drop what differs between runs and backends: ids, hashes, list order."""
    if isinstance(value, dict):
        return {k: "<id>" if k == "oid" else _stable(v) for k, v in value.items()}
    if isinstance(value, list):
        return sorted((_stable(v) for v in value), key=lambda v: json.dumps(v, sort_keys=True))
    return value


def show(label, method, path, body=None, **kw):
    """Make a request and print its answer. A server that exits is reported."""
    status, headers, text = call(method, path, body, **kw)
    try:
        text = json.dumps(_stable(json.loads(text)), sort_keys=True)
    except ValueError:
        text = text[:80]
    print(label, status or "no reply", text)
    if status == 503 and "wsdbagent not connected" in text:
        fail("the agent disconnected")
    if status is None:
        time.sleep(0.5)
        if _server.poll() is not None:
            print("   SERVER DIED")
            _dump("server exited with %s" % _server.returncode)
            _restart()
    return status, headers, text
