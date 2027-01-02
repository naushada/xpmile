# TDD plan: neutral data layer and PostgreSQL backend

**Status:** Phases 0 to 3 are partly or fully implemented; see [Status](#status).

Test-first plan for [`sqldb-design.md`](sqldb-design.md).

## Status

As of 2027-01-02.

| Phase | State | What is left |
|---|---|---|
| 0: database location, Unix socket | Partly done | `--db-location` works. No Unix socket, `xpmiledb` group or non-root server and console; `docker-compose.yml` still publishes port 27017 |
| 1: `IDataStore`, `MongoStore` | Done | |
| 2: move the callers | Mostly done | Request handlers, sessions, SSO and the identity provider read and write through `IDataStore`. `IMongodbClient` remains, and is kept until PostgreSQL is verified |
| 3: Lua schema | In progress | Loader, schema files and report mode (up to pull request #123). Writes are not refused; `MongoStore` creates no indexes and purges nothing |
| 4: access control | Not started | Needs the first answer under "Needed from you" |
| 5: DDL | Done, except one item | `--sql-plan` and `--sql-apply` work (`modules/module/sqldb/`). Stopping a start on a mismatch comes with `SqlStore` in phase 6 |
| 6: `SqlStore` | In progress | The server runs on it (experimental, local only) and refuses to start if the tables differ. `wsdbagent` cannot run it. See the gaps below |
| 7 to 9: SSO, identity provider, finish | Not started | |

**On PostgreSQL** the five local-mode end-to-end suites pass. Still open:

- `DELETE /api/v1/shipment/awblist` filters on `shipmentNo` and `createdOn` at
  the top of a record, which no shipment has: MongoDB deletes nothing and answers
  success, PostgreSQL answers 400. Not changed, because correcting it starts
  deleting records.
- Writes with undeclared fields or wrong types are refused. The screens' fields
  are declared, and numbers sent for a shipment's text fields are stored as text.
- Existing MongoDB records may hold such numbers; the migration must convert them.

Documents: PostgreSQL keeps every company's in one `xpmile.document` table
(`document.lua`); MongoDB keeps a collection per company until the migration.
On both, uploads are stored but never listed: `POST` writes to
`<company>_attachment` and `GET` reads `<company>`.

`./run.sh start sql` runs the app on PostgreSQL on one machine (see
`docs/local-development.md`).

**Order from here:** phase 5, then 6, then 4. The phases keep their numbers.
Access control wraps either backend, so it can be added after `SqlStore`; until
then the role checks written in C++ stay in place. MongoDB stays in report mode:
enforcing the schema there is not a condition for the SQL work.

**Migrating the live installation** (design, section 1.4) follows phase 9 and
needs its own plan.

## Ground rules

- Every step is RED (failing test), GREEN (smallest code that passes), REFACTOR. One phase is one or more small pull requests.
- Baseline: 536 tests in `offtarget`, all green, at every step.
- **Unit tests** use mocks and need no database. They stay in `offtarget`.
- **Database tests** are new: a second binary, `offtarget-db`, run in CI against throwaway MongoDB and PostgreSQL containers. It becomes a required check in phase 1.
- Build changes: Lua and `libpq` development packages in the builder Dockerfiles.
- Code that moves gets a test of today's behaviour first, then moves.

## Phase 0: database location and Unix socket

- RED `DbOptions`: default is local; `--remote-db` means remote; local with certificate options fails; remote without certificates fails; URI that contradicts the backend fails.
- GREEN: move option parsing into a testable function.
- RED script test: no database port open; server and console connect; a container without the volume and a user outside the group are refused.
- GREEN: compose files, non-root users, group and socket settings; backup, restore and health checks use the socket.

## Phase 1: `IDataStore` and `MongoStore`

- RED `Query`, `Change`: typed values; empty filter on update or remove refused; all rows of spec 7.1 and 7.3 give the expected BSON.
- RED parity suite on a real MongoDB: each operation; `claim_once` from 20 threads gives exactly one winner; `next_number` never repeats; no match is an empty result.
- GREEN: `MongoStore` over the existing client. The same suite later runs on PostgreSQL unchanged.

## Phase 2: move the callers

- RED per area, in this order: sessions, SSO, identity provider, accounts, inventory, shipments, files.
- Write tests of current responses first, then replace `MockMongodbClient` with `MockDataStore`.
- RED `WsStore`: each operation survives the round trip; an agent with an old protocol version is refused.
- Done when no code sends MongoDB syntax and `IMongodbClient` is deleted.

## Phase 3: Lua schema

- RED `SchemaLoad`: valid file; each load error; `"own"` without `owner`; bad and over-long names.
- RED `SchemaSandbox`: `os`, `io`, `require`, `load`, bytecode and endless loops all fail.
- RED: `MongoStore` creates indexes; wrong type, unknown field and disallowed value are "invalid"; expired records are purged, including number timestamps.
- GREEN: loader and one schema per collection. Check real data for duplicates and odd types first.

## Phase 4: access control

- RED `Access`: every level and role; inheritance; deny by default; `hidden` really hides; filtering on a hidden field rejected; `"own"` on read, insert and update.
- RED: the account tests from #102 pass with the C++ checks removed.
- GREEN: `AccessControlledStore`, 403 responses. First a log-only mode, then enforcing.

## Phase 5: DDL

- RED: expected SQL text per schema; same input gives same output; drop, rename and type change refused; start stops on a mismatch.
- GREEN: `--sql-plan` and `--sql-apply`.

## Phase 6: `SqlStore`

- RED: expected SQL text for spec section 7; hostile values stay parameters.
- RED: the parity suite on PostgreSQL, plus spec 7.5: null and missing, byte-order text ranges, nested documents rebuilt in order.
- GREEN: `SqlStore` and the dialect.

## Phases 7 to 9: SSO, identity provider, finish

- RED end to end on PostgreSQL with a test identity provider: OIDC and SAML sign-up, sign-out, sign-in; concurrent replay fails; old pending logins rejected.
- RED JUnit: both console storage versions pass one shared suite; a blank secret keeps the stored one.
- RED: authorization, token and password-reset flows; one active signing key; seed script can be run twice.
- Done when a PostgreSQL-only install passes every suite with no MongoDB running.

## Needed from you

- Before phase 4: should the service key keep full access, and are hidden fields omitted or an error?
- Before phase 8: may the server hold the signing key when there is no `wsdbagent`?
