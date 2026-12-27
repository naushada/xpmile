# Design: SQL database support with a Lua schema

**Status:** Draft, for review. Nothing here is implemented.

## 1. Goals and non-goals

Goals:

1. PostgreSQL as the database, using standard SQL so another SQL engine can be
   added later.
2. Single sign-on works fully on that backend, including its configuration.
3. A SQL backend in `modules/module/sqldb/`, parallel to `modules/module/mongodb/`,
   selectable at startup.
4. Tables are described in Lua files. The SQL to create them is generated from
   that description.
5. Every field carries an access level (read, write), assigned in the schema.
6. Handlers talk to one database layer that belongs to neither MongoDB nor SQL.

Non-goals for the first version: replacing MongoDB, live dual-writing, data
migration, joins exposed to handlers, and engines other than PostgreSQL.

### 1.1 One database per installation

An installation uses **either MongoDB or PostgreSQL, never both**. The choice
covers every component and every piece of data: business data, sessions, SSO,
the identity provider, files and counters.

- `uniservice`, `wsdbagent`, the Vaadin console and the operator scripts all use
  the same backend.
- No fallback to the other backend, no dual writes, no per-collection choice.
- Giving both a MongoDB URI and a SQL URI, or a URI that does not match
  `--db-backend`, is a startup error.
- A component that does not support the selected backend refuses to start.
- Changing backend is a one-off migration, which this design does not cover.

### 1.2 Database location

`--db-location` says where the database is. It is independent of `--db-backend`,
and like it applies to both backends.

| Value | Path to the database | Certificates |
|---|---|---|
| `local` (default) | the server connects itself, on the same machine or private network | none |
| `remote` | through `wsdbagent`, for a database behind NAT | required |

`--remote-db` stays as an alias for `--db-location remote`. In `local`, giving
agent or certificate options is a startup error, so a half-configured remote
setup cannot run unnoticed. In `remote`, missing certificates are also an error
(today the server only warns and runs without inner TLS).

### 1.3 Local Unix socket

When the database runs on the same machine, it can be reached through a Unix
domain socket, selected by the connection address. **Only the server and the
Vaadin console may connect.**

```
MongoDB      mongodb://user:pass@%2Frun%2Fxpmile-db%2Fmongodb-27017.sock/xpmile?authSource=admin
PostgreSQL   postgresql://user@/xpmile?host=%2Frun%2Fxpmile-db
```

The database is locked down in layers:

1. **No network listener.** PostgreSQL runs with `listen_addresses = ''`.
   MongoDB binds only the socket path. No database port is published.
2. **Private socket directory.** A volume mounted only by the database, the
   server and the console. It is owned by the database user and a dedicated
   group `xpmiledb`, directory mode `0750`, socket mode `0770`.
3. **Membership.** Only the server and console processes run with that group,
   both as non-root users. Today both run as root, which would make the file
   permissions meaningless.
4. **Separate database users.** One for the server and one for the console, each
   with only the rights it needs.
5. **Authentication stays on.** PostgreSQL: a `pg_hba.conf` that names those two
   users (password `scram-sha-256`, or `peer` mapped to their user ids) and ends
   by rejecting every other `local` connection. MongoDB has no `peer`, so it
   uses its password login.

**Limits.** A socket restricts users and groups, not programs: anything running
as a permitted user can connect, and so can the host's `root` or anyone able to
control containers. The console has no login of its own, so whoever can reach it
reaches the database. It must stay bound to `127.0.0.1`.

**Work this implies.**

- Java needs an extra library for Unix sockets with both drivers.
- Health checks, backup, restore and seed scripts connect over TCP today and
  must use the socket. They run inside the database container, which needs its
  own administrator login.

**Done when:** the server and console work; `ss -ltn` shows no database port; a
container without the volume, and a user outside the group, both fail to
connect.

## 2. The database layer

Today handlers call `IMongodbClient` and pass MongoDB filter and update JSON.
Implementing that interface in SQL would make MongoDB's query language the
permanent contract. Instead, a neutral interface, `IDataStore`, says what the
handler wants, and each backend translates it.

```
MicroService handlers, SSO, IdP
        │  IDataStore (typed query and change objects)
        ▼
AccessControlledStore      enforces schema access for one principal
        │
        ├── MongoStore     MongoDB, over the existing MongodbClient
        ├── SqlStore       PostgreSQL
        └── WsStore        remote: forwards operations to wsdbagent,
                           which runs MongoStore or SqlStore
```

### 2.1 Operations

The set comes from what the code does today: 71 database calls outside the
clients and tests, 13 of them in `wsdbagent`'s dispatch.

| Operation | Purpose | Result |
|---|---|---|
| `find_one`, `find_many` | read selected fields of matching records | records |
| `insert_one`, `insert_many` | add records | new ids, count inserted |
| `update` | change all matching records | count matched |
| `claim_once` | mark a one-time record used | true for exactly one caller |
| `remove` | delete matching records | count removed |
| `next_number` | next AWB number for a prefix | string |
| `put_file`, `get_file` (by name or id), `remove_file` | stored files | id, bytes |

```cpp
// today
db.update_collection("idp_codes",
    R"({"_id":"abc","consumed":{"$exists":false}})",
    R"({"$set":{"consumed":true}})");

// with IDataStore
store.claim_once({"idp", "idp_codes"}, "abc");
```

### 2.2 Queries and changes

- A **collection** is always named with its namespace (`xpmile` or `idp`).
- A **filter** is a list of conditions that must all hold: equals, one of,
  at least, at most, not equal, is absent, and "one array element matching all
  of these". There is no OR and there are no joins, because no caller needs them.
- A **change** is set, increment or append.
- **Values** are typed (string, integer, decimal, bool, timestamp, bytes), in
  place of `$oid`, `$date` and `$numberLong`.
- Field names are dotted paths, the same for both backends.
- An empty filter on `update` or `remove` is refused. Changing every record must
  be requested explicitly.
- Results carry a status: ok, not found, forbidden, invalid or unavailable.

Keep it small: every addition must be built and tested twice. There is no way to
pass backend syntax through.

### 2.3 Modules

```
modules/module/datastore/   inc/ datastore.hpp  query.hpp  schema.hpp  access.hpp
                            src/  schema/*.lua  test/
modules/module/mongodb/     MongoStore
modules/module/sqldb/       SqlStore, SQL dialect, DDL generator
```

Schemas and access rules sit in `datastore/`, so both backends share them.

Selection: `--db-backend mongo|sql` (default `mongo`), `--sql-uri`,
`--schema-dir`, read once at startup. In remote mode `wsdbagent` takes the same
options; it reports its backend on connect and a mismatch is refused.

### 2.4 Getting there

1. Add `IDataStore` and `MongoStore` beside the existing interface.
2. Move handlers, SSO and IdP across a few at a time. Each step ships on MongoDB
   and keeps behaviour.
3. `wsdbagent`'s protocol gains the new operations, with a version number, so an
   old agent is refused with a clear message.
4. Remove `IMongodbClient` once nothing sends MongoDB syntax.

`SqlStore` can only be selected after step 4. Tests that mock `IMongodbClient`
must be rewritten as their callers move, which is a large part of the work.

The Java console cannot use this C++ layer. It has its own storage interfaces
(section 9.3).

## 3. Engine and SQL compatibility

**PostgreSQL**, through `libpq`.

"Compatible with SQL" is taken here to mean: generate ISO standard SQL wherever
it can express the operation, and keep everything else behind one `ISqlDialect`
interface. Only the PostgreSQL dialect is written now.

| Need | Standard SQL | PostgreSQL-specific, inside the dialect |
|---|---|---|
| Identifiers | double-quoted | |
| One of | `IN (?, ?, ...)` | parameter style `$1` |
| Not equal | `IS DISTINCT FROM` | |
| Upsert counter | transaction with `UPDATE`, then `INSERT` if none | `INSERT ... ON CONFLICT ... RETURNING` |
| Free-form values | `JSON` / `text` | `jsonb` |
| Binary | `BLOB` | `bytea` |
| Partial bulk insert | `SAVEPOINT` | |

`SqlStore` and DDL code never write dialect syntax directly. Unit tests compare
generated strings; integration tests use a PostgreSQL container.

## 4. Lua schema

One file per table. A file returns one table and may use local variables to
share policies.

```lua
-- schema/shipping.lua
local staff    = { Admin = "rw", Employee = "rw", service = "rw" }
local shared   = { Admin = "rw", Employee = "rw", service = "rw", Customer = "rw" }
-- Overrides only the roles it names; the others are inherited.
local internal = { Customer = "-" }

return {
  collection = "shipping",        -- name the handlers already use
  namespace  = "xpmile",
  version    = 1,
  access     = staff,             -- default for every field
  operations = {                  -- row-level operations
    insert = { "Admin", "Employee", "Customer", "service" },
    update = { "Admin", "Employee", "service" },
    delete = { "Admin" },
  },
  row_scope  = {
    Customer = { field = "shipment.senderInformation.accountNo",
                 equals = "principal.account_code" },
  },
  fields = {
    shipment = { type = "object", access = shared, fields = {
      awbno    = { type = "string", required = true, unique = true },
      altRefNo = { type = "string", index = true },
      senderInformation = { type = "object", fields = {
        accountNo = { type = "string", index = true },
        name      = { type = "string" },
      }},
      shipmentInformation = { type = "object", fields = {
        codAmount    = { type = "decimal" },
        customsValue = { type = "decimal", access = internal },  -- hidden from Customer
        activity = { type = "array", table = "shipping_activity", fields = {
          date      = { type = "string" },
          event     = { type = "string", index = true },
          notes     = { type = "string" },
          createdBy = { type = "string", set_by = "server" },
          updatedBy = { type = "string", access = internal },
        }},
      }},
    }},
  },
}
```

The example is abbreviated. Real files list every field.

### 4.1 Types and mapping

| Lua type | PostgreSQL type | Notes |
|---|---|---|
| `string` | `text` | |
| `int` | `bigint` | |
| `decimal` | `numeric` | |
| `bool` | `boolean` | |
| `timestamp` | `timestamptz` | |
| `bytes` | `bytea` | |
| `json` | `jsonb` | opaque; access applies to the whole value; not filterable |
| `object` | flattened columns | `shipment.awbno` becomes `shipment__awbno` |
| `array` | child table | parent id, position, then the element fields |

Field options: `type`, `required`, `unique`, `index`, `default`, `access`,
`set_by`, and for arrays `table`. Every table gets a `text` primary key `_id`,
generated when the caller supplies none.

Names are validated against `^[A-Za-z][A-Za-z0-9_]*$` (plus `_id`), may not
contain `__`, and are always quoted in SQL. Flattened names longer than
PostgreSQL's 63-byte identifier limit are a load error.

### 4.2 Loading safely

- Text chunks only (`luaL_loadbufferx` with mode `"t"`).
- An empty environment: no `os`, `io`, `require`, `load` or `debug`.
- An instruction-count hook and a memory limit.
- Schema files ship with the server image. They are never taken from a request
  or from the database.
- Any validation error stops startup. There is no partial schema.

## 5. Access levels

### 5.1 Principals

| Principal | Source |
|---|---|
| `Admin`, `Employee`, `Customer` | `role` on the session (`personalInfo.role`) |
| `service` | a request authenticated by `X-Api-Key` |
| `system` | internal code: login, sessions, SSO, IdP |

`system` bypasses field access and can only be created in C++. A schema cannot
grant it and a request cannot select it.

### 5.2 Levels

| Value | Read | Write |
|---|---|---|
| `"-"` | no | no |
| `"r"` | yes | no |
| `"w"` | no | yes (for secrets such as `passwordHash`) |
| `"rw"` | yes | yes |

### 5.3 Resolution

1. For a field and role, the nearest `access` that names the role wins: the
   field, then each enclosing object or array, then the table.
2. If none names the role, the answer is `"-"`. **Deny by default.**
3. An unknown or empty role gets `"-"` everywhere.
4. `set_by = "server"` fields are never taken from a caller. The server fills
   them, whatever the access level says.

A field's `access` therefore only needs to list the roles that differ.

### 5.4 Enforcement

| Operation | Rule | On violation |
|---|---|---|
| Read | unreadable fields are left out of results | silent |
| Filter or sort | every referenced field must be readable | reject (filtering on a hidden field leaks it) |
| Insert / update | role listed in `operations.insert` or `.update`, and every written field writable | reject the whole request |
| Delete | role listed in `operations.delete` | reject |
| Any | `row_scope` is added to the filter, and to inserted rows | rows outside scope do not exist |

A rejection is returned as the status "forbidden", and the handler answers
HTTP 403.

Field access alone would let a `Customer` read every customer's shipments, which
is why `row_scope` is part of this design.

The role field itself must be writable by `Admin` only, or a user could promote
themselves through account update.

`AccessControlledStore` is built per request from `m_authContext`. It checks
field names in the query and change objects, so there is no JSON to pick apart,
and it works the same on both backends. A collection with no schema is refused
for every role but `system`.

A request body used as a change is checked field by field like any other.

## 6. Generating SQL

`ddl.hpp` turns loaded schemas into SQL, deterministically (same input, same
output), so it can be reviewed and tested as text.

```
uniservice --db-backend sql --schema-dir schema --sql-plan    # print, change nothing
uniservice --db-backend sql --schema-dir schema --sql-apply   # apply in one transaction
```

A `schema_version` table stores each table's `version`, a hash of the structural
definition and the applied time.

- **Applied automatically:** new table, new nullable column, new index.
- **Refused with a message:** drop, rename, type change, adding `NOT NULL` or
  `UNIQUE` to existing data. These are written by hand.
- A normal start only verifies. It stops if the database does not match.
- Changing only `access` needs no SQL, just a restart.

## 7. Translation

| Neutral | MongoDB | PostgreSQL |
|---|---|---|
| equals | `{f: v}` | `f = $1` |
| one of | `$in` | `f IN (...)` |
| at least, at most | `$gte`, `$lte` | `>=`, `<=` |
| not equal | `$ne` | `IS DISTINCT FROM` |
| not equal, on an array element | `$ne` | `NOT EXISTS (child row with that value)` |
| one element matching | `$elemMatch` | `EXISTS (child row matching all conditions)` |
| is absent | `$exists: false` | `IS NULL` |
| set | `$set` | `UPDATE ... SET` (replacing an array rewrites its child rows) |
| increment | `$inc` | `SET f = f + $1` |
| append | `$push` | `INSERT` into the child table |

All values are bound parameters; all identifiers come from the schema, never
from the request.

## 8. Behaviour both backends must share

- **`claim_once`** is atomic: in SQL one `UPDATE ... WHERE consumed IS NULL`, in
  MongoDB an update filtered on `consumed` being absent. Never read then write.
- `update` changes **all** matching records and reports how many matched.
- Multi-statement writes (child tables, bulk insert) run in a transaction. Bulk
  insert today is unordered and can partly succeed; the proposal is to keep that,
  with a savepoint per row in SQL.
- `next_number` is atomic: a counter row with `UPDATE ... RETURNING` in SQL.
- No match is an empty result, never an error and never malformed JSON
  (MongoDB's `get_documents` returns `]` today).
- The `idp` namespace is a PostgreSQL schema.
- Files use GridFS in MongoDB and a `files` table with a `bytea` column in SQL.
- Expiry uses TTL indexes in MongoDB and a periodic delete in SQL.
- The bootstrap admin from `mongo-init.js` needs a SQL seed with a password that
  is not a fixed default.

## 9. Single sign-on on SQL

SSO code moves to `IDataStore` (section 2.4). Its database calls are rewritten;
the OIDC, SAML and session logic is not. It runs as the `system` principal.

### 9.1 Tables

| Table | Holds | Access for request principals |
|---|---|---|
| `account` | login, profile, password hash | as its schema says; `passwordHash` is never readable |
| `account_sso_identity` | child of `account`: `provider`, `subject` | none |
| `sessions` | session id, account, role, expiry | none |
| `sso_transactions` | state, nonce, PKCE verifier, `consumed` | none |
| `sso_config` | `publicBaseUrl` | `Admin` rw |
| `sso_provider` | child of `sso_config`: one row per provider | `Admin` rw; `clientSecret` is `w` |

`sso_provider` columns follow the keys `parse_sso_config()` reads: `id`,
`displayName`, `protocol`, `issuer`, `clientId`, `clientSecret`, `idpEntityId`,
`idpSsoUrl`, `idpSigningCert`, `spEntityId`, `defaultRole`. `scopes`,
`allowedEmailDomains` and `groupRoleMap` are `json`.

### 9.2 Requirements

- **Account linking.** `(provider, subject)` is unique in
  `account_sso_identity`. The lookup requires both on the same row.
- **Just-in-time accounts.** Creating the account and its identity is one
  transaction.
- **Email match.** The code looks up the lower-cased address, so stored emails
  must be lower-cased on write. Two accounts with one email must not be linked
  to automatically; make the address unique or refuse the match.
- **Roles.** `defaultRole` and `groupRoleMap` values must be `Admin`,
  `Employee` or `Customer`. A config naming another role is rejected.
- **Single use.** Uses `claim_once` (section 8). A SAML replay and an
  OIDC code replay must both fail under concurrency.
- **Expiry.** Transactions have `createdAt` but no `expiresAt`, and the OIDC and
  SAML callbacks do not check their age. The SQL backend purges them by
  `createdAt`; the callbacks should also reject old ones.
- **Sessions.** Expired rows are purged periodically, in place of the TTL index.
- **Hot reload.** The server reloads SSO config about every 60 s and detects a
  change by comparing the JSON text, so `SqlStore` must return rows and keys in a
  fixed order.

### 9.3 Configuring providers

The Vaadin console writes `sso_config` straight to MongoDB today. It needs a
storage interface with two implementations:

- `SsoConfigService` for MongoDB (existing behaviour)
- a JDBC version for PostgreSQL, selected by `xpmile.db.backend=sql`

Both keep the current secret rule: the secret is never sent to the screen, and
leaving it blank keeps the stored one. The console connects to PostgreSQL over
the private network or an SSH tunnel; the port is never published.

### 9.4 Done when

On a PostgreSQL-only install: an operator adds a provider in the console, the
login screen shows it within a minute, a new user signs in and gets an account
with the mapped role, signs out, and signs in again to the same account. Both
OIDC and SAML.

## 10. In-house identity provider on SQL

Required by section 1.1. The `idp` database becomes a PostgreSQL namespace.

| Table in `idp` | Holds | Notes |
|---|---|---|
| `account` | email, name, role, password hash | `passwordHash` never readable; separate from `xpmile.account` |
| `sessions` | signed-in users | purged on expiry |
| `idp_clients` | registered apps and redirect URLs | redirect URLs compared byte for byte |
| `idp_signing_keys` | key pairs | `privateKeyPem` readable only by the signer |
| `idp_pending_auth` | sign-ins awaiting a password | purged on expiry |
| `idp_codes` | authorization codes | single use, section 8 |
| `idp_access_tokens` | access tokens | purged on expiry |
| `password_reset_tokens` | reset links | single use, purged on expiry |

All identity provider routes run as `system`.

- **Namespaces.** Two tables are called `account` and two `sessions`; every call
  names its namespace (section 2.2).
- **Signing with `wsdbagent`.** As today: the agent reads the key, through
  `SqlStore`, and returns only the signature.
- **Signing without `wsdbagent`.** `/api/v1/idp/token` returns 503 in direct
  mode today. It needs a local `IJwtSigner`. The private key is then readable on
  the server, so it must be an explicit startup option.
- **Console.** The client and signing key screens get the same two storage
  implementations as SSO config (section 9.3). At most one key is active,
  enforced by a partial unique index and changed in one transaction.
- **Scripts.** `seed-default-idp-sso.sh` needs a SQL version.

## 11. Testing

- Schema loading: valid files, each validation error, sandbox escapes.
- Access: every level and role, inheritance, deny by default, filter leaks,
  row scope, role self-promotion.
- DDL: golden output per schema; refused changes.
- Translation: each row of the table in section 7; empty filters; hostile names
  and values.
- Parity: one `IDataStore` suite run against both backends with real servers.
  It is written with `MongoStore`, before any SQL exists.
- SSO: the existing `sso` tests stay on mocks; add end-to-end runs of section
  9.4 against PostgreSQL with a test identity provider, plus concurrent replay.

## 12. Known gaps and risks

- **Some existing filters look wrong.** `altRefNo`, `senderRefNo` and
  `accountCode` are queried at the top level, but the UI model puts shipment data
  under `shipment.`; bulk delete uses `shipmentNo` and `createdOn` the same way.
  MongoDB silently matches nothing. A store that checks field names will reject
  unknown ones, so these must be checked against real data first.
- **Most routes have no role checks.** Account routes are checked since pull
  request #102; shipment, inventory, document and email routes are not, so any
  signed-in user can read or delete any shipment until phase 4.

## 13. Phases

| Phase | Content | Useful on MongoDB alone |
|---|---|---|
| 0 | `--db-location`, Unix sockets | yes |
| 1 | `IDataStore`, `MongoStore`, parity suite | |
| 2 | Move all callers; `wsdbagent` protocol; remove `IMongodbClient` | |
| 3 | Lua loader and validation; schemas for all collections | |
| 4 | `AccessControlledStore`, with 403 | yes: access control |
| 5 | DDL generation, `--sql-plan` / `--sql-apply` | |
| 6 | `SqlStore` and the startup checks of 1.1 | |
| 7 | SSO on SQL: purge jobs, console storage, end-to-end test | |
| 8 | Identity provider on SQL: signer, console storage, seed script | |
| 9 | Seed data, final parity runs | |

`--db-backend sql` stays marked experimental until all phases are done: until
then an installation could not run entirely on PostgreSQL.

## 14. Open questions

1. Is "compatible with SQL" meant as in section 3, or must a second engine
   (which one?) work in the first version?
2. Without `wsdbagent`, is it acceptable for the server to hold the signing key?
   (Proposed: yes, when the database is on the same machine.)
3. Is `row_scope` wanted in the first version? (Proposed: yes.)
4. Should access rules be switched on for MongoDB installations in phase 4?
   (Proposed: yes, first logging what would be refused, then enforcing.)
5. Should the `service` key get full access, or a narrower set?
6. Silent omission of unreadable fields, or an error?
