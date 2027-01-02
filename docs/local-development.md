# Run, test and verify locally

Change code on your own machine, check it here, then ship it through a pull
request. The server never needs the source: it runs the image CI publishes.

Commands are run from the repository root and use Podman (`brew install podman
podman-compose` on macOS, then `podman machine start`).

## 1. One-time setup

Use the published toolchain image instead of building it (about 30 minutes):

```sh
podman pull docker.io/naushada/xpmile-cpp-builder:bootstrap
podman tag docker.io/naushada/xpmile-cpp-builder:bootstrap localhost/xpmile-cpp-builder:bootstrap
```

## 2. Unit tests

```sh
podman build -f docker/Dockerfile.test -t xpmile-test .
podman run --rm xpmile-test
```

The database tests (`offtarget-db`) need a throwaway MongoDB and PostgreSQL
(without `XPMILE_TEST_SQL_URI` the PostgreSQL ones are skipped):

```sh
podman network create xpds
podman run -d --name xpds-mongo --network xpds docker.io/library/mongo:7
podman run -d --name xpds-postgres --network xpds \
  -e POSTGRES_PASSWORD=throwaway docker.io/library/postgres:16
sleep 10
podman run --rm --network xpds \
  -e XPMILE_TEST_MONGO_URI=mongodb://xpds-mongo:27017/datastore_test \
  -e XPMILE_TEST_SQL_URI=postgresql://postgres:throwaway@xpds-postgres/postgres \
  xpmile-test ./offtarget-db
podman rm -f xpds-mongo xpds-postgres && podman network rm xpds
```

Never point them at a database you care about: they delete records.

To run a subset:

```sh
podman run --rm xpmile-test ./offtarget --gtest_filter='AuthEnforcement*:PathSafety*'
```

These tests use a mock database. A change to database code also needs the
checks in section 4.

## 3. Run the app

```sh
./run.sh build      # C++ server + web UI
./run.sh start      # MongoDB + app at http://localhost:8080
./run.sh logs app
./run.sh stop       # data is kept
./run.sh clean      # stop and DELETE the local data
```

Log in as `admin` / `admin@123`. That password is for local use only.

The app talks to MongoDB directly, as it does on the VPS. Leave `REMOTE_DB`
unset in `.env`, or it will wait for `wsdbagent` instead.

The session cookie is marked `Secure`. Use Chrome or Firefox: Safari may drop
it over plain `http://localhost`.

### On PostgreSQL (experimental)

```sh
./run.sh start sql     # builds, starts PostgreSQL + app, creates the first admin
./run.sh logs sql
./run.sh stop sql      # data preserved
./run.sh clean sql     # delete the data
```

The first start prints the admin's user name and password once; set
`ADMIN_USER` and `ADMIN_PASSWORD` to choose them. It is a separate stack with its
own data: nothing is shared with or copied from MongoDB. Stop the MongoDB stack
first, or set `HOST_PORT`. Each start sets a new API key unless
`XPMILE_API_KEY` is set.

At each start the tables are brought up to the schemas. A change that would lose
data is refused and the server does not start; the log says which.

This stack runs the server in local mode. `wsdbagent` can also run on
PostgreSQL (`--db-backend sql`). Single sign-on with an outside provider is
untested on it.

## 4. Verify against the running app

```sh
U=http://localhost:8080

# the UI is served                                   -> 200
curl -s -o /dev/null -w '%{http_code}\n' $U/webui/

# the API refuses a caller with no login             -> 401
curl -s -o /dev/null -w '%{http_code}\n' $U/api/v1/account/account

# `..` in a path is refused                          -> 400
curl -s -o /dev/null -w '%{http_code}\n' --path-as-is "$U/webui/%2e%2e/%2e%2e/etc/os-release"

# login stores the session cookie                    -> 200
curl -s -o /dev/null -w '%{http_code}\n' -c /tmp/xpmile.cookies \
  -H 'Content-Type: application/json' \
  -d '{"userId":"admin","password":"admin@123"}' $U/api/v1/account/login

# the same call now works                            -> 200
curl -s -o /dev/null -w '%{http_code}\n' -b /tmp/xpmile.cookies $U/api/v1/account/account
```

Then use the screens your change touches.

## 5. Admin console (Vaadin)

`docker-compose.onprem.yml` runs MongoDB, the app and the console together. No
Java or Maven is needed on your machine.

```sh
./run.sh stop                          # it reuses the same container names
export XPMILE_API_KEY=local-dev-key    # the app and the console must match
XPMILE_BACKEND_BASE_URL=http://app:8080 ONPREM_PORT=127.0.0.1:8090 \
  podman-compose -f docker-compose.onprem.yml up -d --build
```

Open <http://localhost:8090>. Stop it with
`podman-compose -f docker-compose.onprem.yml down`.

`XPMILE_BACKEND_BASE_URL` is set on the command line so that a value in `.env`
cannot point your local console at a live server.

Locally, `XPMILE_API_KEY` is any string you choose. A deployed server has its own,
generated once and kept in its `.env`:

```sh
ssh <your-vps> 'grep ^XPMILE_API_KEY= /opt/xpmile/.env'
```

The console has **no login**, so keep it bound to `127.0.0.1` as above. Without
`XPMILE_API_KEY` its account and shipment screens get 401.

After changing code under `onprem/`, rebuild only the console:

```sh
XPMILE_BACKEND_BASE_URL=http://app:8080 ONPREM_PORT=127.0.0.1:8090 \
  podman-compose -f docker-compose.onprem.yml up -d --build --no-deps onprem-ui
```

To manage a deployed server instead, set `XPMILE_BACKEND_BASE_URL` to its URL
and `XPMILE_API_KEY` to the key in its `.env`. The SSO and IdP screens still use
your local database: the server's MongoDB is not exposed.

## 6. Ship it

1. Create a branch, commit, push and open a pull request. CI runs the tests.
2. Merge, then wait for the *Publish container images* run on `main` to finish.
3. Update the server:
   ```sh
   ssh -t <your-vps> 'sudo /opt/xpmile/start.sh'
   ```

Server setup, backup and moving to another VPS:
[`deploy/vps/README.md`](../deploy/vps/README.md).

CI publishes the server image for amd64 only.
