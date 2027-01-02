#include "wsdbagent.hpp"

#include "prepare.hpp"
#include "schema_dir.hpp"
#include "sql_store.hpp"

#include "ace/Get_Opt.h"
#include "ace/Log_Msg.h"
#include "ace/OS_NS_stdlib.h"

namespace {

void print_usage(const char *prog)
{
  ACE_ERROR((LM_ERROR,
             ACE_TEXT("Usage: %s [OPTIONS]\n\n"
                      "  --server-host  <host>   Heroku hostname (e.g. myapp.herokuapp.com)\n"
                      "  --server-port  <n>      Port (default: 443, TLS mandatory)\n"
                      ""
                      "  --tls-ca       <path>   CA certificate for verifying server cert (mTLS)\n"
                      "  --tls-cert     <path>   Client certificate (mTLS)\n"
                      "  --tls-key      <path>   Client private key (mTLS)\n"
                      "  --tls-hostname <name>   Expected server CN (default: --server-host)\n"
                      "  --mongo-db-uri <uri>    MongoDB connection URI\n"
                      "  --mongo-db-connection-pool <n>  Pool size (default: 10)\n"
                      "  --mongo-db-name <name>  Database name\n"
                      "  --db-backend   <name>   mongo (default) or sql, which is experimental\n"
                      "  --sql-uri      <uri>    postgresql:// address, with --db-backend sql\n"
                      "  --schema-dir   <path>   Lua schema files\n"
                      "                          (default: /opt/wsdbagent/schema)\n"
                      "  --sql-plan              Print the SQL the schemas need and exit\n"
                      "  --sql-apply             Apply it and exit\n"
                      "  --backoff      <secs>   Reconnect wait in seconds (default: 5)\n"
                      "  --help                  Show this help\n"),
             prog));
}

} // namespace

int main(int argc, char *argv[])
{
  ACE_LOG_MSG->open(argv[0], ACE_LOG_MSG->STDERR | ACE_LOG_MSG->SYSLOG);
  ACE_LOG_MSG->priority_mask(LM_CRITICAL | LM_ERROR | LM_DEBUG,
                              ACE_Log_Msg::PROCESS);

  std::string server_host;
  int         server_port  = 0;
  std::string db_uri;
  std::string db_pool      = "10";
  std::string db_name;
  int         backoff      = 5;
  std::string tls_ca;
  std::string tls_cert;
  std::string tls_key;
  std::string tls_hostname;
  std::string backend = "mongo";
  std::string sql_uri;
  std::string schema_dir = "/opt/wsdbagent/schema";
  bool sql_plan = false, sql_apply = false;

  ACE_Get_Opt args(argc, argv, ACE_TEXT("H:p:U:C:D:b:A:E:K:N:nh"), 1);
  args.long_option(ACE_TEXT("server-host"),              'H', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("server-port"),              'p', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-uri"),             'U', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-connection-pool"), 'C', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("mongo-db-name"),            'D', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("backoff"),                  'b', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-ca"),                   'A', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-cert"),                 'E', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-key"),                  'K', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("tls-hostname"),             'N', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("no-ssl"),                   'n', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("help"),                     'h', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("db-backend"),               'B', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("sql-uri"),                  'Q', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("schema-dir"),               'S', ACE_Get_Opt::ARG_REQUIRED);
  args.long_option(ACE_TEXT("sql-plan"),                 'P', ACE_Get_Opt::NO_ARG);
  args.long_option(ACE_TEXT("sql-apply"),                'Y', ACE_Get_Opt::NO_ARG);

  int c;
  while ((c = args()) != EOF) {
    switch (c) {
    case 'H': server_host = args.opt_arg(); break;
    case 'p': server_port = std::stoi(args.opt_arg()); break;
    case 'U': db_uri      = args.opt_arg(); break;
    case 'C': db_pool     = args.opt_arg(); break;
    case 'D': db_name     = args.opt_arg(); break;
    case 'b': backoff     = std::stoi(args.opt_arg()); break;
    case 'A': tls_ca      = args.opt_arg(); break;
    case 'E': tls_cert    = args.opt_arg(); break;
    case 'K': tls_key     = args.opt_arg(); break;
    case 'N': tls_hostname = args.opt_arg(); break;
    case 'B': backend      = args.opt_arg(); break;
    case 'Q': sql_uri      = args.opt_arg(); break;
    case 'S': schema_dir   = args.opt_arg(); break;
    case 'P': sql_plan     = true; break;
    case 'Y': sql_apply    = true; break;
    case 'n':
      ACE_ERROR((LM_ERROR, ACE_TEXT("--no-ssl is no longer supported. "
                                    "SSL/TLS is mandatory.\n")));
      return -1;
    case 'h': print_usage(argv[0]); return 0;
    case '?': print_usage(argv[0]); return -1;
    default: break;
    }
  }

  const bool sql = backend == "sql";
  if (!sql && backend != "mongo") {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--db-backend must be mongo or sql\n")));
    return -1;
  }
  // One database: nothing meant for the other one may be given.
  if (sql && (sql_uri.empty() || !db_uri.empty() || !db_name.empty())) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--db-backend sql takes --sql-uri and no --mongo-db-* address\n")));
    return -1;
  }
  if (!sql && (!sql_uri.empty() || sql_plan || sql_apply)) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("the --sql-* options need --db-backend sql\n")));
    return -1;
  }
  ds::Schemas schemas;
  if (sql) {
    auto loaded = ds::load_schema_dir(schema_dir);
    if (!loaded.ok()) {
      ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), loaded.error.c_str()));
      return -1;
    }
    schemas = std::move(loaded.value);
    if (sql_plan || sql_apply)
      return sqldb::plan_command(sql_uri, schemas, sql_apply);
    if (const auto problem = sqldb::start_problem(sql_uri, schemas); !problem.empty()) {
      ACE_ERROR((LM_ERROR, ACE_TEXT("%s\n"), problem.c_str()));
      return -1;
    }
  }

  if (server_host.empty()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--server-host is required\n")));
    print_usage(argv[0]);
    return -1;
  }
  if (!sql && db_uri.empty()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--mongo-db-uri is required\n")));
    print_usage(argv[0]);
    return -1;
  }
  if (!sql && db_name.empty()) {
    ACE_ERROR((LM_ERROR, ACE_TEXT("--mongo-db-name is required\n")));
    print_usage(argv[0]);
    return -1;
  }

  if (server_port == 0) server_port = 443;

  ACE_DEBUG((LM_DEBUG,
             ACE_TEXT("%D [WsDbAgent] host=%s port=%d ssl=1 db=%s\n"),
             server_host.c_str(), server_port, db_name.c_str()));

  WsDbAgent agent(server_host,
                  static_cast<std::uint16_t>(server_port),
                  true,  // SSL is mandatory
                  db_uri, db_pool, db_name,
                  tls_ca, tls_cert, tls_key,
                  tls_hostname);
  const sqldb::PostgresDialect dialect;
  if (sql)
    agent.use_store(std::make_unique<sqldb::SqlStore>(sql_uri, schemas, dialect));
  agent.run(backoff);
  return 0;
}
