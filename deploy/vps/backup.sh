#!/bin/bash
# sudo /opt/xpmile/backup.sh   - writes backups/xpmile-<time>.archive.gz, keeps 14 days,
# and sends an encrypted copy to BACKUP_URL if .env sets one (see backup-server.md)
set -euo pipefail
umask 077
cd /opt/xpmile
out=backups/xpmile-$(date +%Y%m%d-%H%M%S).archive.gz
docker compose exec -T mongodb sh -c 'mongodump --uri="${XPMILE_DB_URI:-mongodb://127.0.0.1:27017/}" --quiet --archive --gzip -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin' > "$out.part"
mv "$out.part" "$out"
chown --reference=backups "$out"
find backups -name 'xpmile-*.archive.gz' -mtime +14 -delete
echo "$out"

. ./.env
if [ -z "${BACKUP_URL:-}" ]; then
  echo "BACKUP_URL is not set: the only copy is on this server."
  exit 0
fi
command -v restic >/dev/null || { echo "restic is not installed: sudo apt-get install restic"; exit 1; }
[ -n "${BACKUP_PASSWORD:-}" ] || { echo "Set BACKUP_PASSWORD in .env"; exit 1; }
export RESTIC_REPOSITORY=$BACKUP_URL RESTIC_PASSWORD=$BACKUP_PASSWORD
# The first run creates the repository.
restic --no-cache cat config >/dev/null 2>&1 || restic --no-cache init
restic --no-cache backup --stdin --stdin-filename xpmile.archive.gz < "$out"
