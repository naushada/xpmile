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

## 2. Where it fits

Handlers already depend on the `IMongodbClient` interface, not on MongoDB.

```
MicroService handlers
        │  IMongodbClient (JSON filter / update / projection strings)
        ▼
AccessControlledClient   ← new: enforces schema access for one principal
        │
        ├── MongodbClient      (existing)
        ├── WsMongodbProxy     (existing)
        └── SqlDbClient        ← new
```

`SqlDbClient` implements the existing interface unchanged, so no handler is
rewritten. The interface name is Mongo-specific; renaming it to `IDbClient` is a
separate, mechanical change.

Module layout:

```
modules/module/sqldb/
├── inc/    sqldbc.hpp  schema.hpp  access.hpp  query_translator.hpp  ddl.hpp
├── src/
├── schema/ account.lua  shipping.lua  inventory.lua  ...
└── test/
```

Selection: `--db-backend mongo|sql` (default `mongo`), `--sql-uri`,
`--schema-dir`. It is read once at startup. In remote mode `wsdbagent` takes the
same options, and `WsMongodbProxy` carries requests to whichever backend the
agent runs; the agent reports it on connect and a mismatch is refused.

## 3. Engine and SQL compatibility

**PostgreSQL**, through `libpq`.

"Compatible with SQL" is taken here to mean: generate ISO standard SQL wherever
it can express the operation, and keep everything else behind one `ISqlDialect`
interface. Only the PostgreSQL dialect is written now.

| Need | Standard SQL | PostgreSQL-specific, inside the dialect |
|---|---|---|
| Identifiers | double-quoted | |
| `$in` | `IN (?, ?, ...)` | parameter style `$1` |
| `$ne` | `IS DISTINCT FROM` | |
| Upsert counter | transaction with `UPDATE`, then `INSERT` if none | `INSERT ... ON CONFLICT ... RETURNING` |
| Free-form values | `JSON` / `text` | `jsonb` |
| Binary | `BLOB` | `bytea` |
| Partial bulk insert | `SAVEPOINT` | |

Translator and DDL code never write dialect syntax directly. Unit tests compare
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

A rejection becomes HTTP 403. The interface returns only strings and booleans,
so `AccessControlledClient` throws `AccessDenied` and `process_request()` catches
it. That handler does not exist yet: today an exception in a worker ends the
process.

Field access alone would let a `Customer` read every customer's shipments, which
is why `row_scope` is part of this design.

The role field itself must be writable by `Admin` only, or a user could promote
themselves through account update.

The wrapper is built per request from `m_authContext`. Because it wraps the
interface, the same rules can apply to the MongoDB backend once collections have
schemas. A collection with no schema is refused for every role but `system`.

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

## 7. Query translation

The set the code uses today:

| Mongo | SQL |
|---|---|
| `{f: v}` | `f = $1` |
| `$in` | `f IN (...)` |
| `$gte`, `$lte` | `>=`, `<=` |
| `$ne` | `IS DISTINCT FROM` |
| `$ne` on an array element | `NOT EXISTS (child row with that value)` |
| `$elemMatch` | `EXISTS (child row matching all conditions)` |
| `$exists: false` | `IS NULL` |
| `$set` | `UPDATE ... SET` (replacing an array rewrites its child rows) |
| `$unset` | `SET column = NULL` |
| `$inc` | `SET f = f + $1` |
| `$push` | `INSERT` into the child table |
| `$oid`, `$date`, `$numberLong` | unwrapped to the column type |

Anything else is an error, never ignored. All values are bound parameters; all
identifiers come from the schema, never from the request.

## 8. Behaviour that must match

- **Atomic claims.** One-time codes and SSO transactions rely on updating with
  `consumed: {$exists: false}`. This must be one `UPDATE ... WHERE consumed IS
  NULL` statement whose row count decides the result. Never read then write.
- `update_collection` updates **all** matching rows and returns true if at least
  one matched.
- Multi-statement writes (child tables, bulk insert) run in a transaction. Bulk
  insert today is unordered and can partly succeed; the proposal is to keep that
  with a savepoint per row.
- `next_awbno` uses a counter row with `UPDATE ... RETURNING`.
- `get_document` returns an empty string when nothing matches.
- `get_documents` returns a JSON array. MongoDB currently returns `]` for no
  matches; SQL should return `[]`, and the MongoDB code should be fixed to agree.
- Cross-database calls (`idp`) map to a PostgreSQL namespace.
- GridFS calls (`store_file` and others) use a `files` table with a `bytea`
  column.
- MongoDB's expiry (TTL) indexes become a periodic delete.
- The bootstrap admin from `mongo-init.js` needs a SQL seed with a password that
  is not a fixed default.

## 9. Single sign-on on SQL

SSO code reaches the database only through `IMongodbClient`, so the OIDC, SAML
and session logic does not change. It runs as the `system` principal.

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
  `account_sso_identity`. The `$elemMatch` lookup requires both on the same row.
- **Just-in-time accounts.** Creating the account and its identity is one
  transaction.
- **Email match.** The code looks up the lower-cased address, so stored emails
  must be lower-cased on write. Two accounts with one email must not be linked
  to automatically; make the address unique or refuse the match.
- **Roles.** `defaultRole` and `groupRoleMap` values must be `Admin`,
  `Employee` or `Customer`. A config naming another role is rejected.
- **Single use.** The `consumed` claim follows section 8. A SAML replay and an
  OIDC code replay must both fail under concurrency.
- **Expiry.** Transactions have `createdAt` but no `expiresAt`, and the OIDC and
  SAML callbacks do not check their age. The SQL backend purges them by
  `createdAt`; the callbacks should also reject old ones.
- **Sessions.** Expired rows are purged periodically, in place of the TTL index.
- **Hot reload.** The server reloads SSO config about every 60 s and detects a
  change by comparing the JSON text, so `SqlDbClient` must return rows and keys
  in a fixed order.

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

- **Namespaces.** Two tables are called `account` and two `sessions`. A call
  that names no database uses the connection's default namespace, as MongoDB
  does, so an identity provider instance must default to `idp`.
- **Signing with `wsdbagent`.** As today: the agent reads the key, through
  `SqlDbClient`, and returns only the signature.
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
- Translation: each row of the table in section 7; unknown operators; hostile
  names and values.
- Parity: one suite run against both backends with real servers.
- SSO: the existing `sso` tests stay on mocks; add end-to-end runs of section
  9.4 against PostgreSQL with a test identity provider, plus concurrent replay.

## 12. Known gaps and risks

- **Some existing filters look wrong.** `altRefNo`, `senderRefNo` and
  `accountCode` are queried at the top level, but the UI model puts shipment data
  under `shipment.`; bulk delete uses `shipmentNo` and `createdOn` the same way.
  MongoDB silently matches nothing. A strict translator will reject unknown
  fields, so these must be checked against real data first.
- **Dates are stored as strings.** Range queries on them are only correct if the
  format sorts chronologically. Confirm the formats before choosing
  `timestamp`.
- Existing documents may hold fields no schema lists. Migration needs a survey
  of real data.

## 13. Phases

0. `--db-location`, and Unix sockets for MongoDB. Both are useful before any
   SQL work exists.
1. Lua loader and validation.
2. DDL generation and `--sql-plan` / `--sql-apply`.
3. `SqlDbClient` and the query translator, plus the startup checks of 1.1.
4. SSO: its schemas, purge jobs, console storage, end-to-end test.
5. Identity provider: its schemas, signer, console storage, seed script.
6. `AccessControlledClient`, with the 403 handling.
7. Remaining schemas, seed data, parity tests.

`--db-backend sql` stays marked experimental until all phases are done: until
then an installation could not run entirely on PostgreSQL.

## 14. Open questions

1. Is "compatible with SQL" meant as in section 3, or must a second engine
   (which one?) work in the first version?
2. Without `wsdbagent`, is it acceptable for the server to hold the signing key?
   (Proposed: yes, when the database is on the same machine.)
3. Is `row_scope` wanted in the first version? (Proposed: yes.)
4. Should access rules also apply to MongoDB installations? (Proposed: yes,
   after SQL.)
5. Should the `service` key get full access, or a narrower set?
6. Silent omission of unreadable fields, or an error?
