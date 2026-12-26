#!/bin/bash
# sudo /opt/xpmile/backup.sh   - writes backups/xpmile-<time>.archive.gz, keeps 14 days
set -euo pipefail
umask 077
cd /opt/xpmile
out=backups/xpmile-$(date +%Y%m%d-%H%M%S).archive.gz
docker compose exec -T mongodb sh -c 'mongodump --quiet --archive --gzip -u root -p "$MONGO_INITDB_ROOT_PASSWORD" --authenticationDatabase admin' > "$out.part"
mv "$out.part" "$out"
chown --reference=backups "$out"
find backups -name 'xpmile-*.archive.gz' -mtime +14 -delete
echo "$out"
