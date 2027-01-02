#!/bin/sh
# End-to-end tests: a built server, a real database, requests over HTTP.
# Answers are compared with expected/*.txt. See README.md.
#
#   test/e2e/run.sh            compare
#   test/e2e/run.sh --update   rewrite the expected answers
set -eu
cd "$(dirname "$0")/../.."

backend=${E2E_BACKEND:-mongodb}
case $backend in
  mongodb) default_runs="accounts:local accounts:remote inventory:local inventory:remote shipments:local shipments:remote documents:local documents:remote idp:remote logs:local" ;;
  # experimental
  postgres) default_runs="accounts:local accounts:remote inventory:local inventory:remote shipments:local shipments:remote documents:local documents:remote idp:remote logs:local" ;;
  *) echo "no loader for backend '$backend'" >&2; exit 2 ;;
esac
sql_uri=postgresql://postgres:throwaway@db/postgres
update=
[ "${1:-}" = --update ] && update=1

name=xpmile-e2e-$$
seed=$(mktemp)
answers=$(mktemp)
cleanup() {
  # only what this run created
  podman rm -f -v "$name-app" "$name-db" >/dev/null 2>&1 || true
  podman network rm "$name" >/dev/null 2>&1 || true
  rm -f "$seed" "$answers"
}
trap cleanup EXIT INT TERM

echo "building the test image"
if ! podman build -f docker/Dockerfile.test \
  --build-arg BUILDER_IMAGE="${BUILDER_IMAGE:-docker.io/naushada/xpmile-cpp-builder:bootstrap}" \
  -t xpmile-test . >"$seed" 2>&1; then
  grep -E 'error:|Error|undefined reference' "$seed" | head -20 >&2
  exit 1
fi

podman network create "$name" >/dev/null
if [ "$backend" = postgres ]; then
  podman run -d --name "$name-db" --network "$name" --network-alias db \
    -e POSTGRES_PASSWORD=throwaway docker.io/library/postgres:16 >/dev/null
else
  podman run -d --name "$name-db" --network "$name" --network-alias db docker.io/library/mongo:7 >/dev/null
fi
podman run -d --name "$name-app" --network "$name" -v "$PWD/test/e2e:/e2e:ro" \
  -e E2E_BACKEND="$backend" -e E2E_SQL_URI="$sql_uri" xpmile-test sleep 3600 >/dev/null

echo "building the server and agent"
podman exec "$name-app" sh -c 'cd /src/build && make -j4 uniservice wsdbagent >/tmp/make.log 2>&1 || { tail -30 /tmp/make.log; exit 1; }'

tries=0
database_ready() {
  if [ "$backend" = postgres ]; then
    podman exec "$name-db" pg_isready -q -h 127.0.0.1 -U postgres
  else
    podman exec "$name-db" mongosh --quiet --eval 'db.runCommand({ping:1})' >/dev/null 2>&1
  fi
}
until database_ready; do
  tries=$((tries + 1)); [ $tries -lt 60 ] || { echo "database did not start" >&2; exit 1; }
  sleep 1
done

failed=0
# suite:mode. Both modes of a suite must give the same answers.
for run in ${E2E_RUNS:-$default_runs}; do
  suite=${run%:*}
  mode=${run#*:}
  if [ "$backend" = postgres ]; then
    # empty tables, made by the server's own --sql-apply
    podman exec "$name-db" psql -q -U postgres \
      -c 'SET client_min_messages = warning; DROP SCHEMA IF EXISTS idp CASCADE; DROP SCHEMA IF EXISTS xpmile CASCADE'
    podman exec "$name-app" /src/build/uniservice --db-backend sql --sql-uri "$sql_uri" \
      --schema-dir /src/modules/module/datastore/schema --sql-apply >/dev/null 2>&1
    podman exec "$name-db" psql -U postgres -Atc "SELECT json_object_agg(t, c) FROM (
        SELECT table_schema || '.' || table_name AS t, json_agg(column_name) AS c
        FROM information_schema.columns WHERE table_schema IN ('idp', 'xpmile') GROUP BY 1) x" |
      podman exec -i "$name-app" python3 -B /e2e/seed.py "$backend" "$suite" >"$seed"
    podman exec -i "$name-db" psql -q -v ON_ERROR_STOP=1 -U postgres <"$seed" >/dev/null
  else
    podman exec "$name-app" python3 -B /e2e/seed.py "$backend" "$suite" >"$seed"
    podman exec -i "$name-db" mongosh --quiet <"$seed" >/dev/null
  fi
  if ! podman exec "$name-app" python3 -B "/e2e/$suite.py" "$mode" >"$answers"; then
    # never compared, and never recorded
    echo "FAILED  $suite ($mode): the suite did not finish"
    failed=1
    continue
  fi

  # a backend has its own file only where it is meant to answer differently
  expected=test/e2e/expected/$suite.txt
  [ ! -f "test/e2e/expected/$suite.$backend.txt" ] || expected=test/e2e/expected/$suite.$backend.txt

  if [ -n "$update" ] && { [ "$mode" = local ] || [ "$suite" = idp ]; }; then
    cp "$answers" "$expected"
  fi
  if diff -u "$expected" "$answers"; then
    echo "ok      $suite ($mode)"
  else
    echo "FAILED  $suite ($mode)"
    failed=1
  fi
done
exit $failed
