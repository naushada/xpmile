#ifndef WEBSERVICE_HPP
#define WEBSERVICE_HPP

#include <set>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "validating_store.hpp"
#include "ace/Basic_Types.h"
#include "ace/Event_Handler.h"
#include "ace/Get_Opt.h"
#include "ace/INET_Addr.h"
#include "ace/OS_Memory.h"
#include "ace/Reactor.h"
#include "ace/SOCK_Acceptor.h"
#include "ace/SOCK_Stream.h"
#include "ace/SSL/SSL_SOCK.h"
#include "ace/SSL/SSL_SOCK_Connector.h"
#include "ace/SSL/SSL_SOCK_Stream.h"
#include "ace/Semaphore.h"
#include "ace/Signal.h"
#include "ace/Task.h"
#include "ace/Task_T.h"
#include "ace/Thread_Manager.h"
#include "ace/Timer_Queue_T.h"

#include "mongodbc.hpp"
#include "idp_client_registry.hpp"
#include "sso_http_client.hpp"
#include "sso_oidc.hpp"
#include "sso_registry.hpp"
#include "sso_session.hpp"
#include "wsdbproxy.hpp"

/* Forward declarations */
class WebServer;
class WsDbServer;

/// HTTP method category used for routing decisions.
enum class MicroServiceType : ACE_UINT16 {
  CREATE,
  UPDATE,
  READ,
  DELETE,
  UNKNOWN
};

/// Named buffer sizes for readable capacity constants.
enum class MemorySize : std::uint32_t {
  SIZE_1KB = 1024,
  SIZE_5KB = (5 * SIZE_1KB),
  SIZE_10KB = (10 * SIZE_1KB),
  SIZE_1MB = (SIZE_1KB * SIZE_1KB),
  SIZE_10MB = (10 * SIZE_1MB),
  SIZE_50MB = (50 * SIZE_1MB)
};

/// Index names for the command-line argument array.
enum class CommandArgumentName : std::uint32_t {
  SERVER_IP = 0,
  SERVER_PORT,
  SERVER_WORKER_NODE,
  DB_URI,
  DB_CONN_POOL,
  DB_NAME,
  EMAIL_FROM_NAME,
  EMAIL_FROM_ID,
  EMAIL_FROM_PASSWORD,
  REMOTE_DB,
  AGENT_PORT,
  TLS_CERT,
  TLS_KEY,
  TLS_CA,
  MIGRATE_PASSWORDS,
  DB_LOCATION,
  SCHEMA_DIR,
  DB_BACKEND,
  SQL_URI,
  SQL_PLAN,
  SQL_APPLY,
  MAX_CMD_ARG
};

/**
 * @brief Worker thread that dequeues and processes HTTP requests.
 *
 * Each @c MicroService instance runs in its own thread (via
 * @c ACE_Task<ACE_MT_SYNCH>) and owns a MongoDB client connection.
 * The owning @c WebServer dispatches incoming requests by round-robin
 * across the pool of @c MicroService workers.
 *
 * @par Request lifecycle
 * @code
 *   WebServer (accept) → enqueue(ACE_Message_Block) → MicroService::svc()
 *                         → process_request() → handle_GET/POST/PUT/DELETE
 *                         → send response bytes on the socket
 * @endcode
 */
namespace ds {
class IDataStore;
}

class MicroService : public ACE_Task<ACE_MT_SYNCH> {
public:
  int svc(void) override;
  int open(void *args = 0) override;
  int close(u_long flags = 0) override;

  ACE_INT32 handle_signal(int signum, siginfo_t *s, ucontext_t *u) override;

  /**
   * @brief Construct a worker thread.
   * @param thrMgr ACE thread manager that owns this task.
   * @param parent Back-pointer to the owning @c WebServer.
   */
  MicroService(ACE_Thread_Manager *thrMgr, WebServer &parent);

  /// Default constructor — for unit tests only; does not start a thread.
  MicroService();

  virtual ~MicroService();

  /// Return the ACE thread ID assigned to this worker.
  ACE_thread_t selfThreadId() { return (m_threadId); }

  /// Return @c true while the worker thread is in the running state.
  bool isTaskRunning() const {
    std::uint32_t st = ACE_Thread_Manager::ACE_THR_RUNNING;
    ACE_Thread_Manager::instance()->thr_state(m_threadId, st);
    return (ACE_Thread_Manager::ACE_THR_RUNNING == st);
  }

  /// Return a reference to the owning @c WebServer.
  WebServer &webServer() const { return (*m_parent); }

  /**
   * @brief Process a raw HTTP request string and send the response.
   * @param handle  Socket descriptor for the client connection.
   * @param req     Raw HTTP request string.
   * @param dbInst  MongoDB client to use for database operations.
   * @return 0 on success, -1 on error.
   */
  std::int32_t process_request(ACE_HANDLE handle, std::string &req,
                               IMongodbClient &dbInst);

  /** @name Per-request CORS context */
  ///@{
  /// Record the request's Origin header (called by process_request).
  void set_request_origin(const std::string &origin) {
    m_requestOrigin = origin;
  }
  /// Set the configured list of allowed cross-origin callers.
  void set_cors_allow_list(const std::vector<std::string> &origins) {
    m_corsAllowList = origins;
  }
  /**
   * @brief Resolve the Access-Control-Allow-Origin value for a request.
   *
   * Credentialed (cookie-bearing) requests require a specific echoed origin —
   * browsers reject the wildcard "*" alongside credentials. The dev origin
   * http://localhost:4200 is always allowed.
   *
   * @param request_origin  The request's Origin header (may be empty).
   * @param allow_list      Configured allowed origins.
   * @return The origin to echo, or "" when no CORS header must be emitted.
   */
  static std::string cors_allowed_origin(
      const std::string &request_origin,
      const std::vector<std::string> &allow_list);
  ///@}

  /** @name Per-request caller (set by process_request; tests set it directly) */
  ///@{
  void set_auth_context(const sso::AuthContext &ctx) { m_authContext = ctx; }
  void set_service_caller(bool service) { m_serviceCaller = service; }
  ///@}

  /**
   * @brief Resolve a request's session cookie to an AuthContext.
   *
   * Static and pure given the session manager, so it is unit-testable without
   * a running server. Returns an invalid AuthContext when the cookie is absent
   * or the session is unknown/expired.
   */
  static sso::AuthContext resolve_session(const std::string &cookie_header,
                                          sso::SessionManager &sm);

  /** @name HTTP method dispatchers */
  ///@{
  std::string handle_OPTIONS(std::string &in);
  std::string handle_GET(std::string &in, IMongodbClient &dbInst);
  std::string handle_shipment_GET(std::string &in, ds::IDataStore &store);
  std::string handle_account_GET(std::string &in, ds::IDataStore &store);
  std::string handle_inventory_GET(std::string &in, ds::IDataStore &store);
  std::string handle_email_GET(std::string &in, IMongodbClient &dbInst);
  std::string handle_document_GET(std::string &in, ds::IDataStore &store);
  std::string handle_config_GET(std::string &in, IMongodbClient &dbInst);
  std::string handle_POST(std::string &in, IMongodbClient &dbInst);
  std::string handle_shipment_POST(std::string &in, ds::IDataStore &store);
  std::string handle_account_POST(std::string &in, ds::IDataStore &store);
  std::string handle_account_login_POST(std::string &in, ds::IDataStore &store);
  std::string handle_inventory_POST(std::string &in, ds::IDataStore &store);
  std::string handle_email_POST(std::string &in, IMongodbClient &dbInst);
  std::string handle_document_POST(std::string &in, ds::IDataStore &store);
  std::string handle_config_POST(std::string &in, IMongodbClient &dbInst);
  std::string handle_PUT(std::string &in, IMongodbClient &dbInst);
  std::string handle_shipment_PUT(std::string &in, ds::IDataStore &store);
  std::string handle_inventory_PUT(std::string &in, ds::IDataStore &store);
  std::string handle_account_PUT(std::string &in, ds::IDataStore &store);
  std::string handle_DELETE(std::string &in, IMongodbClient &dbInst);

  /**
   * @brief Adapter for the @c /api/v1/sso/* endpoints.
   *
   * Parses the request, calls the transport-agnostic logic in
   * @c sso_endpoints.hpp, and renders the @c SsoHttpResult onto the wire.
   */
  std::string handle_sso(std::string &in, IMongodbClient &dbInst);

  /**
   * @brief Adapter for the in-house IdP endpoints
   *        — @c /.well-known/openid-configuration and @c /api/v1/idp/* .
   *
   * The marvel app and the IdP build from the same source tree (see
   * @c docker/Dockerfile.idp in Phase H); this adapter is always
   * compiled in but only meaningfully reachable on the dyno that has
   * the IdP routes mapped (the issuer comes from the @c IDP_ISSUER
   * env var — if unset the routes return 503).
   *
   * Endpoints fully wired in this slice:
   *   GET /.well-known/openid-configuration
   *   GET /api/v1/idp/jwks
   * Endpoints stubbed (return 501) pending the signer / verifier /
   * email-sender production impls — see
   * docs/design/inhouse-idp/inhouse-idp-design.md §11 and the inhouseidp
   * TDD plan phases B, J, K.
   */
  std::string handle_idp(std::string &in, IMongodbClient &dbInst);

  /// Unit tests have no server; they supply the store directly.
  void set_data_store(ds::IDataStore &store) { m_testStore = &store; }
  /// The server's store, or the test's; null when there is neither.
  ds::IDataStore *data_store();
  std::string database_error(); ///< 500
  /// The account's AWB prefix, or "AWB".
  std::string awb_prefix(const std::string &accountCode);
  ///@}

  /** @name HTTP response builders */
  ///@{
  /**
   * @brief Build a @c 200 OK response.
   * @param http_body    Response body (may be empty).
   * @param content_type MIME type for the @c Content-Type header.
   * @return Fully-formed HTTP response string.
   */
  std::string build_responseOK(std::string http_body,
                               std::string content_type = "application/json");
  std::string build_responseOK(std::string http_body,
                               std::string content_type,
                               const std::string &cache_control);

  /// Build a @c 201 Created response with no body.
  std::string build_responseCreated();

  /// Build a @c 302 Found redirect to @p location.
  std::string build_redirect(const std::string &location);

  /// Return @p response with a @c Set-Cookie header inserted into its header
  /// block. Returns @p response unchanged if it has no header terminator.
  static std::string attach_set_cookie(const std::string &response,
                                       const std::string &cookie);

  /**
   * @brief Map a file extension to its MIME content-type string.
   * @param _ext Lowercase extension without a leading dot, e.g. @c "js".
   * @return Corresponding MIME type, or @c "text/html" as a fallback.
   */
  std::string get_contentType(std::string _ext);
  std::string get_cache_control(std::string fileName, std::string ext);

  /**
   * @brief Build an HTTP error response.
   * @param httpBody Error body (may be empty JSON or plain text).
   * @param error    Status line suffix, e.g. @c "404 Not Found".
   * @return Fully-formed HTTP response string.
   */
  std::string build_responseERROR(std::string httpBody, std::string error);
  ///@}

private:
  bool m_continue;
  ACE_thread_t m_threadId;
  bool m_iAmDone;
  WebServer *m_parent;
  ds::IDataStore *m_testStore = nullptr;
  std::string m_requestOrigin;
  std::vector<std::string> m_corsAllowList;
  sso::AuthContext m_authContext;
  bool m_serviceCaller = false; ///< request carried a valid X-Api-Key

  /// May manage accounts: an Admin session, or the service key.
  bool is_admin() const;
  /// May read any account: an admin or an Employee.
  bool is_staff() const;
  std::string build_forbidden();
};

/**
 * @brief ACE event handler for a single accepted client connection.
 *
 * Registered with the reactor on accept.  Accumulates incoming bytes in
 * @c m_recvBuf until @c Http::message_length() reports a complete message,
 * then enqueues the request on the next @c MicroService worker.  The connection
 * is closed as soon as the peer disconnects or a socket error occurs.
 */
class WebConnection : public ACE_Event_Handler {
public:
  ACE_INT32 handle_input(ACE_HANDLE handle) override;
  ACE_INT32 handle_signal(int signum, siginfo_t *s = 0,
                          ucontext_t *u = 0) override;
  ACE_INT32 handle_close(ACE_HANDLE = ACE_INVALID_HANDLE,
                         ACE_Reactor_Mask = 0) override;
  ACE_HANDLE get_handle() const override;

  /**
   * @brief Construct a connection handler.
   * @param parent Owning @c WebServer instance.
   */
  WebConnection(WebServer &parent, ACE_SOCK_Stream strm, ACE_INET_Addr addr);
  virtual ~WebConnection();

  /// Return the underlying socket descriptor.
  ACE_HANDLE handle() const { return (m_handle); }

  /// Set the socket descriptor.
  void handle(ACE_HANDLE fd) { m_handle = fd; }

  /// Record the remote address of this connection.
  void connAddr(ACE_INET_Addr addr) { m_connAddr = addr; }

  /// Return a pointer to the owning @c WebServer.
  WebServer &parent() { return (m_parent); }

private:
  ACE_HANDLE m_handle;
  ACE_INET_Addr m_connAddr;
  ACE_SOCK_Stream m_stream;
  WebServer &m_parent;
  std::string m_recvBuf;
  bool m_handedOff {false};  // true after WebSocket upgrade — prevents close in handle_close
};

/**
 * @brief Top-level TCP server that accepts connections and owns worker threads.
 *
 * Listens on a configurable IP/port, accepts client connections via ACE
 * Reactor, and distributes work to a pool of @c MicroService workers using
 * round-robin selection.  A single shared @c MongodbClient connection pool
 * is created at startup and passed by reference to each worker.
 *
 * @par Startup sequence
 * @code
 *   WebServer srv(ip, port, workers, dbUri, dbPool, dbName);
 *   srv.start();   // blocks in the reactor event loop
 * @endcode
 */
class WebServer : public ACE_Event_Handler {
public:
  ACE_INT32 handle_timeout(const ACE_Time_Value &tv,
                           const void *act = 0) override;
  ACE_INT32 handle_input(ACE_HANDLE handle) override;
  ACE_INT32 handle_signal(int signum, siginfo_t *s = 0,
                          ucontext_t *u = 0) override;
  ACE_INT32 handle_close(ACE_HANDLE = ACE_INVALID_HANDLE,
                         ACE_Reactor_Mask = 0) override;
  ACE_HANDLE get_handle() const override;

  /**
   * @brief Construct the server in local-MongoDB mode.
   * @param _ip        Bind address (empty string → all interfaces).
   * @param _port      TCP port to listen on.
   * @param workerPool Number of @c MicroService worker threads.
   * @param dbUri      MongoDB connection URI.
   * @param dbConnPool MongoDB connection pool size (as a string).
   * @param dbName     MongoDB database name.
   */
  WebServer(std::string _ip, ACE_UINT16 _port, ACE_UINT32 workerPool,
            std::string dbUri, std::string dbConnPool, std::string dbName,
            ds::Schemas schemas = {});

  /**
   * @brief Construct the server in remote-DB (WebSocket proxy) mode.
   * @param _ip        Bind address.
   * @param _port      TCP listen port.
   * @param workerPool Worker thread count.
   * @param db         Pre-constructed IMongodbClient (e.g. WsMongodbProxy).
   * @param wsServer   Owning WsDbServer (may be null in local mode).
   */
  WebServer(std::string _ip, ACE_UINT16 _port, ACE_UINT32 workerPool,
            std::unique_ptr<IMongodbClient> db,
            std::unique_ptr<WsDbServer> wsServer = nullptr,
            ds::Schemas schemas = {});
  /**
   * @brief Construct the server over any data store, as with PostgreSQL.
   * @param store  Checks its own writes against the schemas.
   */
  WebServer(std::string _ip, ACE_UINT16 _port, ACE_UINT32 workerPool,
            std::unique_ptr<ds::IDataStore> store);
  virtual ~WebServer();

  /// Start the reactor event loop; returns when the server stops.
  bool start();
  /// Request a graceful shutdown.
  bool stop();

  /// Return the live connection pool (socket → handler map).
  std::map<ACE_HANDLE, std::unique_ptr<WebConnection>> &connectionPool() {
    return (m_connectionPool);
  }

  /// Return the worker thread pool.
  std::vector<std::unique_ptr<MicroService>> &workerPool() {
    return m_workerPool;
  }

  /**
   * @brief Return an iterator to the next worker in round-robin order.
   *
   * Wraps around to the beginning of the pool when the end is reached.
   */
  std::vector<std::unique_ptr<MicroService>>::const_iterator currentWorker() {
    if (m_currentWorker == std::end(m_workerPool)) {
      m_currentWorker = std::begin(m_workerPool);
      return m_currentWorker;
    }
    ++m_currentWorker;
    if (m_currentWorker == std::end(m_workerPool)) {
      m_currentWorker = std::begin(m_workerPool);
    }
    return m_currentWorker;
  }

  /// Return a raw pointer to the shared MongoDB client (never null after
  /// start()).
  IMongodbClient *mongodbcInst() { return (mMongodbc.get()); }

  /// Return the shared session manager (created in the constructor).
  sso::SessionManager &sessionManager() { return (*m_sessionManager); }
  /// The database-neutral view of the same database as the client.
  ds::IDataStore &dataStore() { return (*m_store); }

  /// A consistent snapshot of the live SSO configuration, by value — the
  /// hot-reload thread may swap the live config at any moment.
  sso::SsoConfig ssoConfig();

  /// The built identity provider for @p id, or null. Shared ownership keeps
  /// the provider alive for the caller even across a concurrent hot-reload.
  std::shared_ptr<sso::IIdentityProvider> ssoProvider(const std::string &id);

  /// Return the WsDbServer (null in local-MongoDB mode).
  WsDbServer *wsDbServer() { return m_wsDbServer.get(); }

  /// A consistent snapshot of the live IdP client registry, by value —
  /// the hot-reload poll thread may swap the underlying vector at any
  /// moment. The registry is small (one or two RPs in practice), so
  /// snapshot-by-copy is cheaper than holding a lock across the request.
  idp::IdpClientRegistry idpClientRegistry();

  /// Return the semaphore used to gate concurrent database access.
  ACE_Semaphore &semaphore() const { return (*m_semaphore.get()); }

private:
  /// Read the `sso_config` collection once, build the providers, then start
  /// the ~60s hot-reload poll. Called once from each constructor.
  void init_sso();

  /// Re-read the `sso_config` document; on a change, rebuild the providers.
  /// Runs at startup and on the hot-reload poll thread.
  void reload_sso();

  /// Read the `idp_clients` collection once, then start the ~60s
  /// hot-reload poll. Called once from each constructor — running on
  /// the marvel dyno is a no-op when the collection is empty.
  void init_idp();
  /// Re-read the `idp_clients` collection. Runs at startup and on the
  /// hot-reload poll thread.
  void reload_idp();

  ACE_SOCK_Stream m_stream;
  ACE_INET_Addr m_listen;
  ACE_SOCK_Acceptor m_server;
  bool m_stopMe;
  std::map<ACE_HANDLE, std::unique_ptr<WebConnection>> m_connectionPool;
  std::vector<std::unique_ptr<MicroService>> m_workerPool;
  std::vector<std::unique_ptr<MicroService>>::iterator m_currentWorker;
  std::unique_ptr<IMongodbClient> mMongodbc;
  sso::SystemClock                     m_clock;
  /// The database itself, and what m_store does when there are schemas.
  void use_store(std::unique_ptr<ds::IDataStore> database);
  void report_schema_violation(const std::string &why);

  ds::Schemas                          m_schemas;
  std::mutex                           m_reportMutex;
  std::set<std::string>                m_reported;
  std::unique_ptr<ds::IDataStore>      m_database; // what m_store may wrap
  std::unique_ptr<ds::IDataStore>      m_store; // before what refers to it
  std::unique_ptr<sso::SessionManager> m_sessionManager;
  // SSO members. m_ssoMutex guards m_ssoRegistry and m_ssoProviders, which the
  // hot-reload poll thread swaps. Declared after mMongodbc/m_clock, and
  // m_ssoHttp before m_ssoProviders, so the providers (which reference all
  // three) are destroyed first.
  std::mutex                       m_ssoMutex;
  std::unique_ptr<sso::HttpClient> m_ssoHttp;
  sso::ProviderRegistry            m_ssoRegistry;
  std::map<std::string, std::shared_ptr<sso::IIdentityProvider>> m_ssoProviders;
  std::thread                      m_ssoReloadThread;
  std::atomic<bool>                m_ssoReloadStop{false};
  std::unique_ptr<WsDbServer>     m_wsDbServer;
  std::unique_ptr<ACE_Semaphore>  m_semaphore;

  // IdP runtime — registry of OIDC RP clients we issue tokens to. Mirrors
  // the SSO hot-reload pattern above (~60s poll on a dedicated thread).
  // Empty on the marvel dyno; populated on the idp dyno via the Vaadin
  // IdpClientsView (Phase J).
  std::mutex             m_idpMutex;
  idp::IdpClientRegistry m_idpClientRegistry;
  std::thread            m_idpReloadThread;
  std::atomic<bool>      m_idpReloadStop{false};
};

#endif // WEBSERVICE_H
