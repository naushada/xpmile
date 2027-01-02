#include <iostream>

#include "schema_dir.hpp"
#include "postgres.hpp"
#include "sql_store.hpp"
#include "db_options.hpp"
#include "emailservice.hpp"
#include "webservice.hpp"
#include "wsdbproxy.hpp"

namespace {

using Arg = CommandArgumentName;
constexpr std::size_t idx(Arg a) { return static_cast<std::size_t>(a); }
constexpr std::size_t N = idx(Arg::MAX_CMD_ARG);

int opt_int(const std::array<std::string, N> &opt, Arg key, int default_val) {
  const auto &s = opt[idx(key)];
  return s.empty() ? default_val : std::stoi(s);
}

void print_usage(const char *prog) {
  ACE_ERROR((LM_ERROR,
             ACE_TEXT("Usage: %s [OPTIONS]\n\n"
                      "  --server-ip              <addr>  Bind address (default: all interfaces)\n"
                      "  --server-port            <n>     Listen port            (default: 8080)\n"
                      "  --server-worker          <n>     Worker thread count    (default: 10)\n"
                      "  --mongo-db-uri           <uri>   MongoDB connection URI (local mode only)\n"
                      "  --mongo-db-connection-pool <n>   Connection pool size   (local mode only, default: 50)\n"
                      "  --mongo-db-name          <name>  Database name          (local mode only)\n"
                      "  --email-from-name        <name>  Outgoing email display name\n"
                      "  --email-from-id          <addr>  Outgoing email address\n"
                      "  --email-from-password    <pw>    Outgoing email password\n"
                      "  --db-location  <local|remote>    Where the database is    (default: local)\n"
                      "                                   remote: reached through ws-db-agent;\n"
                      "                                   needs --tls-cert, --tls-key, --tls-ca\n"
                      "  --remote-db                      Same as --db-location remote\n"
                      "  --agent-port             <n>     Dedicated mTLS port for ws-db-agent\n"
                      "  --tls-cert               <path>  Server certificate (PEM, mTLS mode)\n"
                      "  --tls-key                <path>  Server private key  (PEM, mTLS mode)\n"
                      "  --tls-ca                 <path>  CA cert for verifying agent cert (PEM)\n"
                      "  --schema-dir             <path>  Lua schema files\n"
                      "                                   (default: /opt/xAPP/granada/schema)\n"
                      "  --db-backend   <mongo|sql>       Database kind          (default: mongo)\n"
                      "  --sql-uri                <uri>   postgresql:// address, with --db-backend sql\n"
                      "                                   (sql is experimental, local only)\n"
                      "  --sql-plan                       Print the SQL the schemas need and exit\n"
                      "  --sql-apply                      Run that SQL and exit\n"
                      "  --migrate-passwords              Hash plain-text account passwords and exit\n"
"  --help                           Show this help\n"),
             prog));
}

/// --sql-plan and --sql-apply: the SQL goes to stdout, everything else to stderr.
int prepare_sql(const std::string &uri, const ds::Schemas &schemas, bool apply) {
  const auto tables = sqldb::store_tables(schemas);
  if (!tables.ok()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), tables.error.c_str()));
    return 1;
  }
  const sqldb::PostgresDialect dialect;
  const auto result = apply ? sqldb::apply_database(uri, tables.value, dialect)
                            : sqldb::plan_database(uri, tables.value, dialect);
  if (!result.ok()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), result.error.c_str()));
    return 1;
  }
  const auto &plan = result.value;
  for (const auto &statement : plan.statements)
    std::cout << statement;
  if (!plan.refused.empty()) {
    std::cerr << "Refused; make these changes by hand, then run again"
              << (apply ? ". Nothing was applied:\n" : ":\n");
    for (const auto &line : plan.refused)
      std::cerr << "  " << line;
    return 2;
  }
  if (plan.statements.empty())
    std::cerr << "The database matches the schemas.\n";
  else if (apply)
    std::cerr << "Applied " << plan.statements.size() << " statement(s).\n";
  return 0;
}

/// Serves from PostgreSQL. It starts only if the tables match the schemas.
int serve_sql(const std::string &uri, const ds::Schemas &schemas, const std::string &ip, int port,
              int workers) {
  const auto tables = sqldb::store_tables(schemas);
  if (!tables.ok()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), tables.error.c_str()));
    return 1;
  }
  const sqldb::PostgresDialect dialect;
  const auto plan = sqldb::plan_database(uri, tables.value, dialect);
  if (!plan.ok()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), plan.error.c_str()));
    return 1;
  }
  if (!plan.value.statements.empty() || !plan.value.refused.empty()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("the database does not match the schemas: see "
                                  "--sql-plan, then --sql-apply\n")));
    return 1;
  }
  ACE_ERROR((LM_ERROR, ACE_TEXT("PostgreSQL support is experimental: not every "
                                "feature works on it yet\n")));
  WebServer inst(ip, port, workers,
                 std::make_unique<sqldb::SqlStore>(uri, schemas, dialect));
  inst.start();
  return 0;
}

} // namespace

int main(int argc, char *argv[]) {
  ACE_LOG_MSG->open(argv[0], ACE_LOG_MSG->STDERR | ACE_LOG_MSG->SYSLOG);
  ACE_LOG_MSG->priority_mask(LM_CRITICAL | LM_ERROR | LM_DEBUG,
                             ACE_Log_Msg::PROCESS);

  std::array<std::string, N> opt{};

  ACE_Get_Opt args(argc, argv, ACE_TEXT("s:p:w:u:c:d:n:i:o:a:e:k:q:l:f:b:x:yzrhm"), 1);
  args.long_option(ACE_TEXT("server-ip"),               's', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("server-port"),             'p', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("server-worker"),           'w', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-uri"),            'u', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-connection-pool"),'c', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-name"),           'd', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("email-from-name"),         'n', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("email-from-id"),           'i', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("email-from-password"),     'o', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("db-location"),             'l', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("schema-dir"),              'f', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("db-backend"),              'b', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("sql-uri"),                 'x', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("sql-plan"),                'y', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("sql-apply"),               'z', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("remote-db"),               'r', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("agent-port"),              'a', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-cert"),                'e', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-key"),                 'k', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-ca"),                  'q', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("migrate-passwords"),       'm', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("help"),                    'h', ACE_Get_Opt::NO_ARG);

  // Short-option char → enum key table
  static constexpr std::pair<char, Arg> kOptMap[] = {
    {'s', Arg::SERVER_IP},
    {'p', Arg::SERVER_PORT},
    {'w', Arg::SERVER_WORKER_NODE},
    {'u', Arg::DB_URI},
    {'c', Arg::DB_CONN_POOL},
    {'d', Arg::DB_NAME},
    {'n', Arg::EMAIL_FROM_NAME},
    {'i', Arg::EMAIL_FROM_ID},
    {'o', Arg::EMAIL_FROM_PASSWORD},
    {'a', Arg::AGENT_PORT},
    {'e', Arg::TLS_CERT},
    {'k', Arg::TLS_KEY},
    {'q', Arg::TLS_CA},
    {'l', Arg::DB_LOCATION},
    {'f', Arg::SCHEMA_DIR},
    {'b', Arg::DB_BACKEND},
    {'x', Arg::SQL_URI},
  };

  int c;
  while ((c = args()) != EOF) {
    if (c == 'h') { print_usage(argv[0]); return 0; }
    if (c == '?') { print_usage(argv[0]); return -1; }
    if (c == 'm') { opt[idx(Arg::MIGRATE_PASSWORDS)] = "1"; continue; }
    if (c == 'r') { opt[idx(Arg::REMOTE_DB)] = "1"; continue; }
    if (c == 'y') { opt[idx(Arg::SQL_PLAN)] = "1"; continue; }
    if (c == 'z') { opt[idx(Arg::SQL_APPLY)] = "1"; continue; }

    for (auto &[ch, key] : kOptMap) {
      if (c == ch) {
        opt[idx(key)] = args.opt_arg();
        ACE_DEBUG((LM_DEBUG, ACE_TEXT("%D [WebServer:%t] %M %N:%l opt -%c = %s\n"),
                   c, key == Arg::DB_URI || key == Arg::SQL_URI ||
                          key == Arg::EMAIL_FROM_PASSWORD
                          ? "***"
                          : opt[idx(key)].c_str()));
        break;
      }
    }
  }

  const int port      = opt_int(opt, Arg::SERVER_PORT,        8080);
  const int worker    = opt_int(opt, Arg::SERVER_WORKER_NODE, 10);
  DbOptionsInput dbIn;
  dbIn.location   = opt[idx(Arg::DB_LOCATION)];
  dbIn.remote_db  = !opt[idx(Arg::REMOTE_DB)].empty();
  dbIn.uri        = opt[idx(Arg::DB_URI)];
  dbIn.agent_port = opt[idx(Arg::AGENT_PORT)];
  dbIn.tls_cert   = opt[idx(Arg::TLS_CERT)];
  dbIn.tls_key    = opt[idx(Arg::TLS_KEY)];
  dbIn.tls_ca     = opt[idx(Arg::TLS_CA)];
  dbIn.backend    = opt[idx(Arg::DB_BACKEND)];
  dbIn.sql_uri    = opt[idx(Arg::SQL_URI)];
  dbIn.sql_plan   = !opt[idx(Arg::SQL_PLAN)].empty();
  dbIn.sql_apply  = !opt[idx(Arg::SQL_APPLY)].empty();
  const DbOptions dbOptions = resolve_db_options(dbIn);
  if (!dbOptions.error.empty()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%D [WebServer:%t] %M %N:%l %s\n"),
               dbOptions.error.c_str()));
    return -1;
  }
  const bool remoteDb = dbOptions.remote;
  const bool migrate  = !opt[idx(Arg::MIGRATE_PASSWORDS)].empty();

  const bool sqlBackend = dbIn.backend == "sql";
  if (sqlBackend && migrate) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--migrate-passwords is for MongoDB\n")));
    return -1;
  }
  if (sqlBackend) {
    const std::string &dir = opt[idx(Arg::SCHEMA_DIR)];
    const auto schemas = ds::load_schema_dir(dir.empty() ? "/opt/xAPP/granada/schema" : dir);
    if (!schemas.ok()) {
      ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), schemas.error.c_str()));
      return 1;
    }
    if (dbIn.sql_plan || dbIn.sql_apply)
      return prepare_sql(dbIn.sql_uri, schemas.value, dbIn.sql_apply);
    SMTP::Account::instance().from_name(opt[idx(Arg::EMAIL_FROM_NAME)]);
    SMTP::Account::instance().from_email(opt[idx(Arg::EMAIL_FROM_ID)]);
    SMTP::Account::instance().from_password(opt[idx(Arg::EMAIL_FROM_PASSWORD)]);
    return serve_sql(dbIn.sql_uri, schemas.value, opt[idx(Arg::SERVER_IP)], port, worker);
  }

  if (migrate) {
    if (remoteDb) {
      ACE_ERROR((LM_ERROR, ACE_TEXT("--migrate-passwords requires local MongoDB\n")));
      return -1;
    }
    const std::string &uri = opt[idx(Arg::DB_URI)];
    if (uri.empty()) {
      ACE_ERROR((LM_ERROR,
                 ACE_TEXT("--migrate-passwords requires --mongo-db-uri\n")));
      return -1;
    }
    MongodbClient db(uri);
    int migrated = migrate_account_passwords(db);
    ACE_DEBUG((LM_DEBUG, ACE_TEXT("Migration complete: %d account(s) updated\n"),
               migrated));
    return 0;
  }

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WebServer:%t] %M %N:%l "
                      "port:%d workers:%d remote-db:%d db-pool:%s db-name:%s\n"),
             port, worker, (int)remoteDb,
             opt[idx(Arg::DB_CONN_POOL)].c_str(),
             opt[idx(Arg::DB_NAME)].c_str()));

  SMTP::Account::instance().from_name(opt[idx(Arg::EMAIL_FROM_NAME)]);
  SMTP::Account::instance().from_email(opt[idx(Arg::EMAIL_FROM_ID)]);
  SMTP::Account::instance().from_password(opt[idx(Arg::EMAIL_FROM_PASSWORD)]);

  // The image ships the files at the default place. A build without them runs
  // unchecked; files that are there, or were asked for, must load.
  const std::string &given = opt[idx(Arg::SCHEMA_DIR)];
  auto schemas = ds::load_schema_dir(given.empty() ? "/opt/xAPP/granada/schema" : given);
  if (schemas.ok()) {
    ACE_DEBUG((LM_DEBUG,
               ACE_TEXT("%D [WebServer:%t] %M %N:%l %B schemas: writes that do "
                        "not fit are reported\n"),
               schemas.value.size()));
  } else if (given.empty() && schemas.status == ds::Status::NotFound) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%D [WebServer:%t] %M %N:%l %s: writes are "
                                  "not checked\n"), schemas.error.c_str()));
  } else {
    ACE_ERROR((LM_ERROR, ACE_TEXT("%D [WebServer:%t] %M %N:%l %s\n"),
               schemas.error.c_str()));
    return -1;
  }

  if (remoteDb) {
    const std::string &agentPort = opt[idx(Arg::AGENT_PORT)];
    const std::string &tlsCert   = opt[idx(Arg::TLS_CERT)];
    const std::string &tlsKey    = opt[idx(Arg::TLS_KEY)];
    const std::string &tlsCa     = opt[idx(Arg::TLS_CA)];

    // resolve_db_options() has made sure the three certificate paths are set.
    std::unique_ptr<WsDbServer> wsServer;
    if (!agentPort.empty()) {
      WsDbServer::TlsConfig tls;
      tls.port = static_cast<std::uint16_t>(std::stoi(agentPort));
      tls.cert = tlsCert;
      tls.key  = tlsKey;
      tls.ca   = tlsCa;
      wsServer = std::make_unique<WsDbServer>(std::move(tls));
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [WebServer:%t] %M %N:%l "
                          "mTLS agent acceptor on port %s\n"), agentPort.c_str()));
    } else {
      wsServer = std::make_unique<WsDbServer>(tlsCert, tlsKey, tlsCa);
      ACE_DEBUG((LM_DEBUG,
                 ACE_TEXT("%D [WebServer:%t] %M %N:%l "
                          "Heroku mode with inner TLS (cert=%s)\n"),
                 tlsCert.c_str()));
    }

    auto proxy = std::make_unique<WsMongodbProxy>(*wsServer);
    WebServer inst(opt[idx(Arg::SERVER_IP)], port, worker,
                   std::move(proxy), std::move(wsServer),
                   std::move(schemas.value));
    inst.start();
  } else {
    WebServer inst(opt[idx(Arg::SERVER_IP)], port, worker,
                   opt[idx(Arg::DB_URI)],
                   opt[idx(Arg::DB_CONN_POOL)],
                   opt[idx(Arg::DB_NAME)],
                   std::move(schemas.value));
    inst.start();
  }
  return 0;
}
