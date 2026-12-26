# Off-server backups

The VPS sends an encrypted copy of each backup to another machine running
restic's `rest-server` in **append-only** mode: a compromised VPS can add
backups but cannot delete or overwrite earlier ones.

```
VPS  ── HTTPS ──▶  backup machine (rest-server, append-only)
```

## Backup machine

It must be reachable from the VPS over HTTPS (behind NAT: forward port 443) and
must not be the VPS itself. Point a DNS name, such as `in-backup.duckdns.org`,
at it.

`docker-compose.yml`:

```yaml
services:
  rest-server:
    image: docker.io/restic/rest-server:latest
    restart: unless-stopped
    environment:
      OPTIONS: "--append-only --private-repos"
    volumes:
      - ./data:/data
  caddy:
    image: docker.io/library/caddy:2
    restart: unless-stopped
    ports: ["80:80", "443:443"]
    volumes:
      - ./Caddyfile:/etc/caddy/Caddyfile:ro
      - caddy-data:/data
volumes:
  caddy-data:
```

`Caddyfile`:

```
in-backup.duckdns.org {
    reverse_proxy rest-server:8000
}
```

Start it and create the login (letters and digits only):

```sh
docker compose up -d
docker compose exec rest-server create_user xpmile <password>
```

## VPS

```sh
sudo apt-get install restic
```

In `/opt/xpmile/.env`:

```sh
BACKUP_URL='rest:https://xpmile:<password>@in-backup.duckdns.org/xpmile/'
BACKUP_PASSWORD=<openssl rand -hex 24>
```

Then run `sudo /opt/xpmile/backup.sh` once and check that it reports a saved
snapshot. The nightly job does the same from then on, logging to
`/var/log/xpmile-backup.log`.

**Store `BACKUP_PASSWORD` and `.env` somewhere other than the VPS.**

## Looking after the backup machine

- **Clean up there**, never from the VPS. Keep by age, so junk uploads cannot push
  good copies out: `restic forget --keep-within 60d --prune`, run against the
  local `data/xpmile` folder. This needs restic and `BACKUP_PASSWORD` on that
  machine.
- **Watch the disk**: an attacker can still fill it.
- **Check** now and then that a new snapshot arrives each day, and restore one on
  a spare machine.
