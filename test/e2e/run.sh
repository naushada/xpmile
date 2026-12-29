#!/bin/sh
# End-to-end tests: a built server, a real database, requests over HTTP.
# Answers are compared with expected/*.txt. See README.md.
#
#   test/e2e/run.sh            compare
#   test/e2e/run.sh --update   rewrite the expected answers
set -eu
cd "$(dirname "$0")/../.."

backend=${E2E_BACKEND:-mongodb}
[ "$backend" = mongodb ] || { echo "no loader for backend '$backend' yet" >&2; exit 2; }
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
podman run -d --name "$name-db" --network "$name" --network-alias db docker.io/library/mongo:7 >/dev/null
podman run -d --name "$name-app" --network "$name" -v "$PWD/test/e2e:/e2e:ro" xpmile-test sleep 3600 >/dev/null

echo "building the server and agent"
podman exec "$name-app" sh -c 'cd /src/build && make -j4 uniservice wsdbagent >/tmp/make.log 2>&1 || { tail -30 /tmp/make.log; exit 1; }'

tries=0
until podman exec "$name-db" mongosh --quiet --eval 'db.runCommand({ping:1})' >/dev/null 2>&1; do
  tries=$((tries + 1)); [ $tries -lt 60 ] || { echo "database did not start" >&2; exit 1; }
  sleep 1
done

failed=0
# suite:mode. Both modes of a suite must give the same answers.
for run in ${E2E_RUNS:-accounts:local accounts:remote inventory:local inventory:remote shipments:local shipments:remote documents:local documents:remote idp:remote logs:local}; do
  suite=${run%:*}
  mode=${run#*:}
  podman exec "$name-app" python3 -B /e2e/seed.py "$backend" "$suite" >"$seed"
  podman exec -i "$name-db" mongosh --quiet <"$seed" >/dev/null
  if ! podman exec "$name-app" python3 -B "/e2e/$suite.py" "$mode" >"$answers"; then
    # never compared, and never recorded
    echo "FAILED  $suite ($mode): the suite did not finish"
    failed=1
    continue
  fi

  if [ -n "$update" ] && { [ "$mode" = local ] || [ "$suite" = idp ]; }; then
    cp "$answers" "test/e2e/expected/$suite.txt"
  fi
  if diff -u "test/e2e/expected/$suite.txt" "$answers"; then
    echo "ok      $suite ($mode)"
  else
    echo "FAILED  $suite ($mode)"
    failed=1
  fi
done
exit $failed
