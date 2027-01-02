cmake_minimum_required(VERSION 3.16.3)
project(microservice)

# xmlsec1 — SAML XML-DSig verification (Phase E). pkg-config supplies the exact
# include dirs, defines, and libs the library was built with.
find_package(PkgConfig REQUIRED)
pkg_check_modules(XMLSEC REQUIRED xmlsec1-openssl)
# Lua schema files (datastore/inc/schema.hpp).
pkg_check_modules(LUA REQUIRED lua5.3)
# PostgreSQL client, for --sql-plan / --sql-apply (sqldb/inc/postgres.hpp).
pkg_check_modules(LIBPQ REQUIRED libpq)

add_subdirectory(modules/module/mongodb)

option(BUILD_TESTS "Build test suite (requires GTest)" ON)
if(BUILD_TESTS)
  add_subdirectory(test)
endif()

include_directories(/usr/local/include/mongocxx/v_noabi)
include_directories(/usr/local/include/bsoncxx/v_noabi)
include_directories(modules/module/webservice/inc)
include_directories(modules/module/http/inc)
include_directories(modules/module/mongodb/inc)
include_directories(modules/module/datastore/inc)
include_directories(modules/module/sqldb/inc)
include_directories(modules/module/email/inc)
include_directories(modules/module/sso/inc)
include_directories(modules/module/inhouseidp/inc)
include_directories(modules/module/whatsapp/inc)
include_directories(modules/module/thirdparty)
include_directories(modules/module/wsdbproxy/inc)
include_directories(modules/module/wsdbagent/inc)
include_directories(modules/module/security/inc)
include_directories(/usr/local/ACE_TAO-7.0.0/include)
include_directories(/usr/include/libxml2)

link_directories(/usr/local/ACE_TAO-7.0.0/lib)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++2a -g -Wall -Wextra")

file(GLOB MODULE_WEBSERVICE_SOURCES "modules/module/webservice/src/*.cpp")
file(GLOB MODULE_HTTP_SOURCES       "modules/module/http/src/*.cpp")
file(GLOB MODULE_EMAIL_SOURCES      "modules/module/email/src/*.cpp")
file(GLOB MODULE_SSO_SOURCES     "modules/module/sso/src/*.cpp")
file(GLOB MODULE_INHOUSEIDP_SOURCES "modules/module/inhouseidp/src/*.cpp")
file(GLOB MODULE_WHATSAPP_SOURCES   "modules/module/whatsapp/src/*.cpp")
file(GLOB MODULE_WSDBPROXY_SOURCES  "modules/module/wsdbproxy/src/*.cpp")
file(GLOB MODULE_SECURITY_SOURCES  "modules/module/security/src/*.cpp")
file(GLOB MODULE_DATASTORE_SOURCES "modules/module/datastore/src/*.cpp")
file(GLOB MODULE_SQLDB_SOURCES     "modules/module/sqldb/src/*.cpp")

add_executable(uniservice
    ${MODULE_WEBSERVICE_SOURCES}
    ${MODULE_HTTP_SOURCES}
    ${MODULE_EMAIL_SOURCES}
    ${MODULE_SSO_SOURCES}
    ${MODULE_INHOUSEIDP_SOURCES}
    ${MODULE_WHATSAPP_SOURCES}
    ${MODULE_WSDBPROXY_SOURCES}
    ${MODULE_SECURITY_SOURCES}
    ${MODULE_DATASTORE_SOURCES}
    modules/module/datastore/src/schema/schema.cpp
    modules/module/datastore/src/schema/schema_dir.cpp
    ${MODULE_SQLDB_SOURCES}
)
target_link_libraries(uniservice pthread)
target_link_libraries(uniservice ACE)
target_link_libraries(uniservice ACE_SSL)
target_link_libraries(uniservice ssl crypto)
target_link_libraries(uniservice mongodbcxx)
target_link_libraries(uniservice z)
target_link_libraries(uniservice xml2)
target_include_directories(uniservice PRIVATE ${XMLSEC_INCLUDE_DIRS})
target_compile_options(uniservice PRIVATE ${XMLSEC_CFLAGS_OTHER})
target_link_libraries(uniservice ${XMLSEC_LIBRARIES})
target_include_directories(uniservice PRIVATE ${LUA_INCLUDE_DIRS})
target_link_libraries(uniservice ${LUA_LIBRARIES})
target_include_directories(uniservice PRIVATE ${LIBPQ_INCLUDE_DIRS})
target_link_libraries(uniservice ${LIBPQ_LIBRARIES})

file(GLOB MODULE_WSDBAGENT_SOURCES "modules/module/wsdbagent/src/*.cpp")

add_executable(wsdbagent
    ${MODULE_WSDBAGENT_SOURCES}
    modules/module/wsdbproxy/src/dbproto.cpp
    modules/module/wsdbproxy/src/wsframe.cpp
    modules/module/security/src/innertls.cpp
    ${MODULE_DATASTORE_SOURCES}
    modules/module/datastore/src/schema/schema.cpp
    modules/module/datastore/src/schema/schema_dir.cpp
    ${MODULE_SQLDB_SOURCES}
)
target_include_directories(wsdbagent PRIVATE ${LUA_INCLUDE_DIRS} ${LIBPQ_INCLUDE_DIRS})
target_link_libraries(wsdbagent ${LUA_LIBRARIES} ${LIBPQ_LIBRARIES})
target_link_libraries(wsdbagent pthread)
target_link_libraries(wsdbagent ACE)
target_link_libraries(wsdbagent ACE_SSL)
target_link_libraries(wsdbagent ssl crypto)
target_link_libraries(wsdbagent mongodbcxx)
target_link_libraries(wsdbagent z)

# ── xpmile-pull — in-house Docker Hub puller for the runc operator path ────
#
# Phase H of the runc-pull TDD plan. Deliberately tiny dependency surface:
# pthread + ssl + crypto + z only — no ACE, no mongo-cxx-driver, no xmlsec.
# That's the whole reason for this binary (replaces skopeo + umoci which
# bring their own Go runtime). Reuses the extended sso::HttpClient from
# Phase A for its ACE_SOCK + OpenSSL networking.
add_executable(xpmile-pull
    modules/module/runcpull/src/main.cpp
    modules/module/runcpull/src/registry_client.cpp
    modules/module/runcpull/src/manifest.cpp
    modules/module/runcpull/src/image_config.cpp
    modules/module/runcpull/src/digest.cpp
    modules/module/runcpull/src/layer_unpack.cpp
    modules/module/runcpull/src/bundle_writer.cpp
    modules/module/runcpull/src/pull_orchestrator.cpp
    modules/module/runcpull/src/cli.cpp
    modules/module/sso/src/sso_http_client.cpp
    modules/module/http/src/http_parser.cpp
)
target_include_directories(xpmile-pull PRIVATE
    modules/module/runcpull/inc
    modules/module/sso/inc
    modules/module/thirdparty
    modules/module/http/inc
)
target_link_libraries(xpmile-pull pthread ssl crypto z ACE)
