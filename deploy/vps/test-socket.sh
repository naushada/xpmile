#!/bin/bash
# Acceptance test for DB_SOCKET=1 (docs/design/sqldb/sqldb-design.md, 1.3).
# Uses throwaway containers, volumes and passwords under its own project name.
#   ./test-socket.sh                          with docker compose
#   COMPOSE=podman-compose ENGINE=podman ./test-socket.sh
set -uo pipefail
cd "$(dirname "$0")"
COMPOSE=${COMPOSE:-docker compose}
ENGINE=${ENGINE:-docker}
export ROOT_PASS=testroot APP_PASS=testapp CADDY_NETWORK=xpmile-sock-test-web
export XPMILE_API_KEY=testkey
project=xpmilesocktest
dc() { $COMPOSE -p $project --env-file /dev/null -f docker-compose.yml -f docker-compose.socket.yml "$@"; }
cleanup() { dc down -v >/dev/null 2>&1; $ENGINE network rm $CADDY_NETWORK >/dev/null 2>&1; }
trap cleanup EXIT
failed=0
check() { if "${@:2}" >/tmp/$project.out 2>&1; then echo "ok    $1"; else echo "FAIL  $1"; tail -5 /tmp/$project.out; failed=1; fi; }

$ENGINE network create $CADDY_NETWORK >/dev/null
dc up -d >/dev/null 2>&1 || { echo "FAIL  stack did not start"; dc up -d; exit 1; }
db=$($ENGINE ps -q --filter name=${project}.mongodb)
app=$($ENGINE ps -q --filter name=${project}.xpmile-app)
uri='mongodb://%2Frun%2Fxpmile-db%2Fmongodb-27017.sock/'
quick='?serverSelectionTimeoutMS=3000'
admin_count() {
  $ENGINE exec $db timeout 30 mongosh "${uri}xpmile$quick" --quiet -u root -p $ROOT_PASS --authenticationDatabase admin \
    --eval 'db.account.countDocuments({"loginCredentials.accountCode":"admin"})' 2>/dev/null
}
for i in $(seq 60); do [ "$(admin_count)" = 1 ] && break; sleep 3; done

# login as the seeded admin, from inside the app container, through the server
login() {
  $ENGINE exec $app timeout 30 bash -c 'exec 3<>/dev/tcp/127.0.0.1/8080
    b="{\"userId\":\"admin\",\"password\":\"admin@123\"}"
    printf "POST /api/v1/account/login HTTP/1.1\r\nHost: t\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n%s" ${#b} "$b" >&3
    timeout 20 head -1 <&3'
}
for i in $(seq 20); do login 2>/dev/null | grep -q 200 && break; sleep 3; done

check "database set up and reachable through the socket" test "$(admin_count)" = 1
check "server signs a user in through the socket"        bash -c "[[ \"$(login)\" == *' 200 '* ]]"
check "database has no network interface but loopback"   test "$($ENGINE exec $db sh -c 'ls /sys/class/net | tr "\n" " "')" = "lo "
check "database listens on no TCP port"                  test -z "$($ENGINE exec $db sh -c 'awk "\$4==\"0A\"" /proc/net/tcp /proc/net/tcp6')"
check "server does not run as root"                      test "$($ENGINE exec $app id -u)" != 0
check "socket is closed to other users"                  test "$($ENGINE exec $db stat -c '%a %g' /run/xpmile-db/mongodb-27017.sock)" = "770 10010"
check "socket folder is closed to other users"           test "$($ENGINE exec $db stat -c '%a' /run/xpmile-db)" = 2750
# same volume, a user outside the group
vol=${project}_db-socket
check "a user outside the group cannot connect" bash -c "! $ENGINE run --rm --network none --user 12345:12345 -v $vol:/run/xpmile-db docker.io/naushada/xpmile-mongo:7 timeout 30 mongosh '$uri$quick' --quiet --eval 1"
check "a member of the group can"                $ENGINE run --rm --network none --user 12345:10010 -v $vol:/run/xpmile-db docker.io/naushada/xpmile-mongo:7 timeout 30 mongosh "$uri$quick" --quiet --eval 1
exit $failed
