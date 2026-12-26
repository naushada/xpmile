#!/bin/bash
# sudo /opt/xpmile/restore.sh <backup.archive.gz>   - REPLACES the xpmile and idp data
set -euo pipefail
file=$(readlink -f "${1:?usage: restore.sh <backup.archive.gz>}")
cd /opt/xpmile
gzip -t "$file"
read -rp "Replace the current data with $file? Type YES: " a; [ "$a" = YES ] || exit 1
docker compose stop xpmile-app
docker compose exec -T mongodb sh -c 'mongorestore --archive --gzip --drop --nsInclude="xpmile.*" --nsInclude="idp.*" -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin' < "$file"
docker compose start xpmile-app
