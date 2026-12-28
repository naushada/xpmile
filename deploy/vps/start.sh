#!/bin/bash
# Run with: sudo /opt/xpmile/start.sh   (safe to run again)
set -euo pipefail
cd /opt/xpmile
. ./.env
HOST=$SITE_HOST
IP=$SERVER_IP
# CADDY_DIR set: use the Caddy already running from that folder.
# CADDY_DIR empty (a fresh server): run our own from docker-compose.caddy.yml.
if [ -n "${CADDY_DIR:-}" ]; then
  CADDYFILE=$CADDY_DIR/Caddyfile
  CADDY="docker compose -f $CADDY_DIR/compose.yml --project-directory $CADDY_DIR"
else
  docker network inspect "$CADDY_NETWORK" >/dev/null 2>&1 || docker network create "$CADDY_NETWORK"
  printf '%s {\n\treverse_proxy xpmile-app:8080\n}\n' "$HOST" > Caddyfile
fi

COMPOSE_FILE=docker-compose.yml
[ -n "${CADDY_DIR:-}" ] || COMPOSE_FILE=$COMPOSE_FILE:docker-compose.caddy.yml
# DB_SOCKET=1: database on a Unix socket only.
[ "${DB_SOCKET:-}" != 1 ] || COMPOSE_FILE=$COMPOSE_FILE:docker-compose.socket.yml
export COMPOSE_FILE

got=$(getent ahostsv4 $HOST | awk 'NR==1{print $1}')
[ "$got" = "$IP" ] || { echo "$HOST resolves to $got, not $IP. Fix it in DuckDNS first."; exit 1; }
docker network inspect "$CADDY_NETWORK" >/dev/null

docker compose pull
docker compose up -d

echo "Waiting for MongoDB and its first-run setup..."
ready=
for i in $(seq 60); do
  n=$(docker compose exec -T mongodb sh -c 'mongosh "${XPMILE_DB_URI:-mongodb://127.0.0.1:27017/}xpmile" --quiet -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin --eval "db.account.countDocuments({\"loginCredentials.accountCode\":\"admin\"})"' 2>/dev/null || true)
  [ "$n" = "1" ] && { ready=1; break; }
  sleep 3
done
[ -n "$ready" ] || { echo "MongoDB not ready, or no admin account. See: docker compose logs mongodb"; exit 1; }

# Replace the seeded admin password (only that one) before the site is reachable.
HASH=$(ADMIN_PASS="$ADMIN_PASS" python3 -I -c 'import os,hashlib,base64
s=os.urandom(16); k=hashlib.pbkdf2_hmac("sha256",os.environ["ADMIN_PASS"].encode(),s,600000,32)
print("$pbkdf2-sha256$i=600000$%s$%s"%(base64.b64encode(s).decode(),base64.b64encode(k).decode()))')
left=$(docker compose exec -T -e NEW_HASH="$HASH" mongodb sh -c 'mongosh "${XPMILE_DB_URI:-mongodb://127.0.0.1:27017/}xpmile" --quiet -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin --eval "db.account.updateOne({\"loginCredentials.passwordHash\":/jikaUK2A/},{\$set:{\"loginCredentials.passwordHash\":process.env.NEW_HASH}});db.account.countDocuments({\"loginCredentials.passwordHash\":/jikaUK2A/})"')
[ "$left" = "0" ] || { echo "Could not set the admin password; not publishing the site."; exit 1; }

# Publish. With an existing Caddy, append in place: the file is bind-mounted.
if [ -n "${CADDY_DIR:-}" ]; then
if ! grep -q "^$HOST" "$CADDYFILE"; then
  cp -p "$CADDYFILE" /opt/xpmile/Caddyfile.before-xpmile
  printf '\n%s {\n\treverse_proxy xpmile-app:8080\n}\n' "$HOST" >> "$CADDYFILE"
fi
if ! $CADDY exec -T caddy caddy validate --config /etc/caddy/Caddyfile --adapter caddyfile; then
  cat /opt/xpmile/Caddyfile.before-xpmile > "$CADDYFILE"
  echo "Caddy rejected the change; Caddyfile restored."; exit 1
fi
$CADDY exec -T caddy caddy reload --config /etc/caddy/Caddyfile --adapter caddyfile

fi

printf '30 2 * * * root /opt/xpmile/backup.sh >> /var/log/xpmile-backup.log 2>&1\n' > /etc/cron.d/xpmile-backup

curl -fsS -o /dev/null -m 10 --retry 6 --retry-delay 5 --retry-all-errors "https://$HOST/webui/" || {
  echo "The site is not answering. See: docker compose logs --tail 60 xpmile-app"; exit 1; }

echo "Done: https://$HOST  (user: admin, password: ADMIN_PASS in /opt/xpmile/.env)"
docker compose ps
