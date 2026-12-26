cmake_minimum_required(VERSION 3.10)
project(yvontaapi C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Dependencies (Debian/Ubuntu packages):
#   libmariadb-dev libmicrohttpd-dev libcjson-dev
#   libcurl4-openssl-dev libssl-dev libargon2-dev
find_library(MARIADB_LIB NAMES mariadb mariadbclient REQUIRED)
find_library(MICROHTTPD_LIB NAMES microhttpd REQUIRED)
find_library(CJSON_LIB NAMES cjson REQUIRED)
find_library(CURL_LIB NAMES curl REQUIRED)
find_library(SSL_LIB NAMES ssl REQUIRED)
find_library(CRYPTO_LIB NAMES crypto REQUIRED)
find_library(ARGON2_LIB NAMES argon2 REQUIRED)
find_library(NGHTTP2_LIB NAMES nghttp2)

find_path(MARIADB_INCLUDE_DIR mysql.h
    PATHS /usr/include/mariadb /usr/local/include/mariadb /usr/include/mysql /usr/include)
find_path(CJSON_INCLUDE_DIR cjson/cJSON.h PATHS /usr/include /usr/local/include)

add_executable(yvontaapi
    src/main.c
    src/config.c
    src/log.c
    src/util.c
    src/database.c
    src/user.c
    src/token.c
    src/clone.c
    src/world.c
    src/map.c
    src/mollie.c
    src/credits.c
    src/jsonrpc.c
    src/httpserver.c
)

target_include_directories(yvontaapi PRIVATE src ${MARIADB_INCLUDE_DIR} ${CJSON_INCLUDE_DIR})
target_link_libraries(yvontaapi PRIVATE
    ${MARIADB_LIB} ${MICROHTTPD_LIB} ${CJSON_LIB} ${CURL_LIB}
    ${SSL_LIB} ${CRYPTO_LIB} ${ARGON2_LIB} pthread m z)
# nghttp2 only when found: a NOTFOUND variable on the link
# line is a hard CMake error on machines without the
# nghttp2 dev library (adaptation of Dirk's fix, 2026-12-26).
if(NGHTTP2_LIB)
  target_link_libraries(yvontaapi PRIVATE ${NGHTTP2_LIB})
endif()
target_compile_options(yvontaapi PRIVATE -g -Wall -Wextra)

install(TARGETS yvontaapi RUNTIME DESTINATION bin)
