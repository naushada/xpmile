# End-to-end tests

A built server, a real database and requests over HTTP. The unit tests use an
in-memory store, so only these can show that another database backend answers
the same way.

```sh
test/e2e/run.sh                            # compare with expected/*.txt
test/e2e/run.sh --update                   # record new answers; review the diff
E2E_RUNS=inventory:local test/e2e/run.sh   # one suite in one mode
```

`E2E_BACKEND=postgres test/e2e/run.sh` runs the suites on PostgreSQL, local and remote,
against the same expected answers. A suite has its own
`expected/<suite>.postgres.txt` only where PostgreSQL is meant to answer
differently: it refuses a record with no shipment, and delete-by-list matches
fields that no shipment has, which PostgreSQL rejects.

Needs podman and the builder image (`./run.sh build-bootstrap`, or the published
`docker.io/naushada/xpmile-cpp-builder:bootstrap`). Each run makes its own
containers and network and removes them. It compiles the server inside the
container, so it takes several minutes. Not run in CI yet.

| Suite | Modes | Covers |
|-------|-------|--------|
| `accounts` | local, remote | login, permissions by role, create, update, delete, AWB prefix |
| `inventory` | local, remote | create, read, quantity changes, bad input |
| `shipments` | local, remote | create, bulk create, search, status updates, delete |
| `documents` | local, remote | document upload and listing |
| `logs` | local | no password, cookie, key or token in the server log |
| `idp` | remote | authorize, login, token, userinfo, password reset, logout |

Local and remote mode are compared with the same expected file. `idp` waits for
the server's 60 s client reload.

- `seed.py` makes the starting records; passwords are hashed and the signing key
  generated at run time. Each backend has a loader there.
- The expected files hold only what the API answers, never database internals,
  with ids removed and lists sorted.
- A suite that cannot set itself up exits with an error, so it is never recorded.
- The TLS terminator (`tlsfront.py`) stands in for the cloud router. No email
  is sent.
