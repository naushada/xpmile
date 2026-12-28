# xpmile on a VPS

## First-time setup
Needs Docker with the compose plugin, python3, curl, and a DNS name pointing at
the server.

1. Copy this folder to `/opt/xpmile`, then `mkdir -m 700 /opt/xpmile/backups`.
2. `cp .env.example .env && chmod 600 .env`, then fill it in.
3. `sudo /opt/xpmile/start.sh`

## Day to day

    sudo /opt/xpmile/start.sh            start or update
    sudo /opt/xpmile/backup.sh           back up now (also nightly at 02:30)
    sudo /opt/xpmile/restore.sh <file>   replace the data from a backup

Without `BACKUP_URL` in `.env`, backups stay on this server and are lost with it.
Set it up with [backup-server.md](backup-server.md).

To restore from the off-server copy, list the snapshots and pick one from before
the problem:

    sudo sh -c '. /opt/xpmile/.env; RESTIC_REPOSITORY="$BACKUP_URL" RESTIC_PASSWORD="$BACKUP_PASSWORD" restic --no-cache snapshots'
    sudo /opt/xpmile/restore.sh --remote <snapshot id>

## Database on a Unix socket

Set `DB_SOCKET=1` in `.env` and run `sudo /opt/xpmile/start.sh`. The database
then has no network at all, the app runs as a non-root user, and only group
10010 can use the socket. The data stays where it is; clear the setting and run
`start.sh` again to go back.

The host's root user, and anyone who can run containers, can still reach the
database. Always use `start.sh`: a plain `docker compose up` leaves the override
out and puts the database back on the network.

`./test-socket.sh` checks all of this in throwaway containers.

## Move to another VPS
1. New server: install Docker with the compose plugin, and python3.
2. Old server: `cd /opt/xpmile && sudo docker compose stop xpmile-app && sudo ./backup.sh`
3. Copy the folder, keeping `.env`: from the old server,
   `sudo tar -C /opt -czf - xpmile` piped to the new one, unpacked with `sudo tar -C /opt -xzf -`
4. New server `.env`: set SERVER_IP; set CADDY_DIR= (empty) and CADDY_NETWORK=web
   if it has no Caddy yet, otherwise point both at its Caddy.
5. Point the DuckDNS name at the new IP.
6. `sudo /opt/xpmile/start.sh`, then `sudo /opt/xpmile/restore.sh backups/<newest file>`
