#!/bin/bash
# sudo /opt/xpmile/restore.sh <backup.archive.gz>   - REPLACES the xpmile and idp data
# sudo /opt/xpmile/restore.sh --remote <snapshot>    - same, from BACKUP_URL
set -euo pipefail
usage="usage: restore.sh <backup.archive.gz> | --remote <snapshot id>"
if [ "${1:-}" = --remote ]; then
  # An id is required: after a break-in the newest snapshot may not be trustworthy.
  id=${2:?$usage}
  cd /opt/xpmile
  . ./.env
  export RESTIC_REPOSITORY=${BACKUP_URL:?set it in .env} RESTIC_PASSWORD=${BACKUP_PASSWORD:?set it in .env}
  umask 077
  file=/opt/xpmile/backups/xpmile-remote-$id.archive.gz
  restic --no-cache dump "$id" /xpmile.archive.gz > "$file"
else
  file=$(readlink -f "${1:?$usage}")
  cd /opt/xpmile
fi
gzip -t "$file"
read -rp "Replace the current data with $file? Type YES: " a; [ "$a" = YES ] || exit 1
docker compose stop xpmile-app
docker compose exec -T mongodb sh -c 'mongorestore --uri="${XPMILE_DB_URI:-mongodb://127.0.0.1:27017/}" --archive --gzip --drop --nsInclude="xpmile.*" --nsInclude="idp.*" -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin' < "$file"
docker compose start xpmile-app
