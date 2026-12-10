message(STATUS "Fetching libhv...")

# Pin to v1.3.2 to avoid breaking API changes on master (e.g., hv::ip2str removal,
# Channel::id type changes, and WebSocketChannel->id() method changes).
set(EOSEMULATOR_LIBHV_TAG "v1.3.2" CACHE STRING "libhv git tag to fetch")

# Trim libhv build to only what is needed (cuts compile time significantly)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_UNITTEST OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED   OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC   ON  CACHE BOOL "" FORCE)
set(WITH_PROTOCOL  OFF CACHE BOOL "" FORCE)
set(WITH_MQTT      OFF CACHE BOOL "" FORCE)
set(WITH_EVPP      ON  CACHE BOOL "" FORCE)
set(WITH_HTTP      ON  CACHE BOOL "" FORCE)
set(WITH_HTTP_SERVER ON CACHE BOOL "" FORCE)
# WebSocketClient lives in http/client, and its header is only installed when this is on.
set(WITH_HTTP_CLIENT ON CACHE BOOL "" FORCE)

if(EOSEMULATOR_BUNDLE_OPENSSL)
    set(WITH_OPENSSL ON CACHE BOOL "Build libhv with OpenSSL" FORCE)
else()
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        set(WITH_OPENSSL ON CACHE BOOL "Build libhv with OpenSSL" FORCE)
    else()
        set(WITH_OPENSSL OFF CACHE BOOL "Build libhv without TLS" FORCE)
        message(WARNING
            "OpenSSL was not found, so libhv will build without TLS and the transport "
            "will run in plaintext.\n"
            "Leave EOSEMULATOR_BUNDLE_OPENSSL on (the default) to build it from source.")
    endif()
endif()

FetchContent_Declare(
    libhv
    GIT_REPOSITORY "https://github.com/ithewei/libhv.git"
    GIT_TAG        "${EOSEMULATOR_LIBHV_TAG}"
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(libhv)

# ---------------------------------------------------------------------------
# Source patches
#
# Applied by string replacement rather than PATCH_COMMAND: the .git directory is
# deleted after the first populate (see the root CMakeLists), so a git-apply patch
# would fail on every reconfigure after the first. Replacements run after
# MakeAvailable but before anything compiles, and each is skipped when its marker
# is already present.
#
# Line endings are normalised to LF first, because a Windows checkout can hand
# either style to the search strings.
# ---------------------------------------------------------------------------
function(eosemulator_patch_libhv relative marker)
    set(path "${libhv_SOURCE_DIR}/${relative}")
    if(NOT EXISTS "${path}")
        message(WARNING "libhv patch target missing: ${path}")
        # Clear it in the caller's scope: left stale, the caller's own
        # "if(EOSEMULATOR_LIBHV_PATCHED AND NOT ... MATCHES ...)" check would run against
        # whatever the *previous* successful call loaded, silently patching the wrong
        # file's content and reporting a confusing "pattern not found" on an unrelated
        # file instead of the real "path does not exist" cause.
        set(EOSEMULATOR_LIBHV_PATCHED "" PARENT_SCOPE)
        return()
    endif()

    file(READ "${path}" _content)
    string(REPLACE "\r\n" "\n" _content "${_content}")

    if(_content MATCHES "${marker}")
        set(EOSEMULATOR_LIBHV_PATCHED "${_content}" PARENT_SCOPE)
        file(WRITE "${path}" "${_content}")
        return()
    endif()

    set(EOSEMULATOR_LIBHV_PATCHED "${_content}" PARENT_SCOPE)
endfunction()

# --- ssl/openssl.c: drop the four SSL_CTX loaders nothing calls -----------------
# The server sets SSL_VERIFY_NONE and installs its certificate from memory; the
# client accepts an ephemeral self-signed certificate. ca_file, ca_path, crt_file
# and key_file are therefore never populated, but the calls still keep X509_STORE
# loading, by_file.c, by_dir.c, the default-paths table and the PEM file readers
# reachable, so /OPT:REF cannot remove them.
eosemulator_patch_libhv("ssl/openssl.c" "EOS_NO_VERIFY_LOCATIONS")
if(EOSEMULATOR_LIBHV_PATCHED AND NOT EOSEMULATOR_LIBHV_PATCHED MATCHES "EOS_NO_VERIFY_LOCATIONS")
    set(_ssl "${EOSEMULATOR_LIBHV_PATCHED}")

    string(REPLACE
[==[
    if (param) {
        if (param->ca_file && *param->ca_file) {
            ca_file = param->ca_file;
        }
        if (param->ca_path && *param->ca_path) {
            ca_path = param->ca_path;
        }
        if (ca_file || ca_path) {
            if (!SSL_CTX_load_verify_locations(ctx, ca_file, ca_path)) {
                fprintf(stderr, "ssl ca_file/ca_path failed!\n");
                goto error;
            }
        }

        if (param->crt_file && *param->crt_file) {
            if (!SSL_CTX_use_certificate_file(ctx, param->crt_file, SSL_FILETYPE_PEM)) {
                fprintf(stderr, "ssl crt_file error!\n");
                goto error;
            }
        }

        if (param->key_file && *param->key_file) {
            if (!SSL_CTX_use_PrivateKey_file(ctx, param->key_file, SSL_FILETYPE_PEM)) {
                fprintf(stderr, "ssl key_file error!\n");
                goto error;
            }
            if (!SSL_CTX_check_private_key(ctx)) {
                fprintf(stderr, "ssl key_file check failed!\n");
                goto error;
            }
        }
]==]
[==[
    if (param) {
#ifdef EOS_NO_VERIFY_LOCATIONS
        (void)ca_file; (void)ca_path;
#else
        if (param->ca_file && *param->ca_file) {
            ca_file = param->ca_file;
        }
        if (param->ca_path && *param->ca_path) {
            ca_path = param->ca_path;
        }
        if (ca_file || ca_path) {
            if (!SSL_CTX_load_verify_locations(ctx, ca_file, ca_path)) {
                fprintf(stderr, "ssl ca_file/ca_path failed!\n");
                goto error;
            }
        }
#endif

#if defined(OPENSSL_NO_STDIO) || defined(EOS_NO_FILE_KEYS)
        (void)param;
#else
        if (param->crt_file && *param->crt_file) {
            if (!SSL_CTX_use_certificate_file(ctx, param->crt_file, SSL_FILETYPE_PEM)) {
                fprintf(stderr, "ssl crt_file error!\n");
                goto error;
            }
        }

        if (param->key_file && *param->key_file) {
            if (!SSL_CTX_use_PrivateKey_file(ctx, param->key_file, SSL_FILETYPE_PEM)) {
                fprintf(stderr, "ssl key_file error!\n");
                goto error;
            }
            if (!SSL_CTX_check_private_key(ctx)) {
                fprintf(stderr, "ssl key_file check failed!\n");
                goto error;
            }
        }
#endif
]==]
        _ssl "${_ssl}")

    string(REPLACE
[==[
    if (mode == SSL_VERIFY_PEER && !ca_file && !ca_path) {
        SSL_CTX_set_default_verify_paths(ctx);
    }
]==]
[==[
#ifndef EOS_NO_VERIFY_LOCATIONS
    if (mode == SSL_VERIFY_PEER && !ca_file && !ca_path) {
        SSL_CTX_set_default_verify_paths(ctx);
    }
#endif
]==]
        _ssl "${_ssl}")

    file(WRITE "${libhv_SOURCE_DIR}/ssl/openssl.c" "${_ssl}")
    message(STATUS "libhv: patched ssl/openssl.c (verify-location and file-key paths)")
endif()

# --- event/epoll.c: the epoll fd is a HANDLE on Windows -------------------------
# The Windows build selects EVENT_EPOLL, which is wepoll over IOCP. wepoll's
# epoll_create returns HANDLE and its epoll_ctl/epoll_wait take HANDLE, but the
# context stores an int. That is the C4047/C4022 pair on the create line and a
# real truncation. Type the field correctly and close it with CloseHandle.
eosemulator_patch_libhv("event/epoll.c" "epoll_handle_t")
if(EOSEMULATOR_LIBHV_PATCHED AND NOT EOSEMULATOR_LIBHV_PATCHED MATCHES "epoll_handle_t")
    set(_epoll "${EOSEMULATOR_LIBHV_PATCHED}")

    string(REPLACE
[==[
#ifdef OS_WIN
#include "wepoll/wepoll.h"
#else
#include <sys/epoll.h>
#define epoll_close(epfd) close(epfd)
#endif
]==]
[==[
#ifdef OS_WIN
#include "wepoll/wepoll.h"
#define epoll_close(epfd) CloseHandle(epfd)
#else
#include <sys/epoll.h>
#define epoll_close(epfd) close(epfd)
#endif
]==]
        _epoll "${_epoll}")

    string(REPLACE
[==[
typedef struct epoll_ctx_s {
    int                 epfd;
    struct events       events;
} epoll_ctx_t;
]==]
[==[
typedef struct epoll_ctx_s {
#ifdef OS_WIN
    HANDLE              epfd;   /* wepoll over IOCP: HANDLE, not int */
#else
    int                 epfd;
#endif
    struct events       events;
} epoll_ctx_t;
]==]
        _epoll "${_epoll}")

    file(WRITE "${libhv_SOURCE_DIR}/event/epoll.c" "${_epoll}")
    message(STATUS "libhv: patched event/epoll.c (epoll handle type)")
endif()

# --- event/nio.c: the abandoned first socket is not an error --------------------
# WebSocketClient::open() opens a socket, starts the TLS handshake, drops it and opens
# another; the server's accept on the first one therefore always fails with
# SSL_ERROR_SSL and libhv reports it on every single connection. It is expected, so it
# goes to debug. Matched on the message rather than the level, so a checkout already
# demoted to hlogw by the previous form of this patch is picked up as well. REGEX
# REPLACE so the match does not depend on the surrounding statement.
eosemulator_patch_libhv("event/nio.c" "hlogd\\(\"ssl handshake failed")
if(EOSEMULATOR_LIBHV_PATCHED AND NOT EOSEMULATOR_LIBHV_PATCHED MATCHES "hlogd\\(\"ssl handshake failed")
    string(REGEX REPLACE "hlog[ewi]\\(\"ssl handshake failed" "hlogd(\"ssl handshake failed"
        _nio "${EOSEMULATOR_LIBHV_PATCHED}")

    if(_nio MATCHES "hlogd\\(\"ssl handshake failed")
        file(WRITE "${libhv_SOURCE_DIR}/event/nio.c" "${_nio}")
        message(STATUS "libhv: patched event/nio.c (handshake failure severity)")
    else()
        message(WARNING "libhv: event/nio.c handshake message not found, severity unchanged")
    endif()
endif()

# --- event/nio.c: the connect timeout names nobody -----------------------------
# This patch target used to be http/client/TcpClient.h, which does not exist in v1.3.2 --
# the file (and the "[<local>] <=> [<remote>] connect timeout" wording it assumed) was
# never there to patch, so this silently no-op'd on every configure. The actual line lives
# in event/nio.c's __connect_timeout_cb as "connect timeout [%s] <=> [%s]" (message first,
# then the two addresses). The local half is empty for a dial that never bound, so a
# reconnect leaves a run of "[WARNING] connect timeout [] <=> [...]" with a hole where the
# peer belongs. The remote half is already in the bootstrapper's own reconnect logging, so
# this drops to debug too, same as the ssl-handshake-failure patch above it.
eosemulator_patch_libhv("event/nio.c" "hlogd\\(\"connect timeout")
if(EOSEMULATOR_LIBHV_PATCHED AND NOT EOSEMULATOR_LIBHV_PATCHED MATCHES "hlogd\\(\"connect timeout")
    string(REPLACE
        "hlogw(\"connect timeout [%s] <=> [%s]\""
        "hlogd(\"connect timeout [%s] <=> [%s]\""
        _nio_timeout "${EOSEMULATOR_LIBHV_PATCHED}")

    if(_nio_timeout MATCHES "hlogd\\(\"connect timeout")
        file(WRITE "${libhv_SOURCE_DIR}/event/nio.c" "${_nio_timeout}")
        message(STATUS "libhv: patched event/nio.c (connect timeout severity)")
    else()
        message(WARNING "libhv: nio.c connect timeout line not found, severity unchanged")
    endif()
endif()

# --- CMakeLists.txt: quiet the OpenSSL lookup ----------------------------------
# libhv calls find_package(OpenSSL) with no QUIET. At this point the bundled archives have
# not been built, so the lookup always reports a miss that the root CMakeLists repairs by
# hand three lines later — pure noise on every configure. Applied after MakeAvailable, so
# it takes effect from the next configure.
eosemulator_patch_libhv("CMakeLists.txt" "find_package(OpenSSL QUIET)")
if(EOSEMULATOR_LIBHV_PATCHED AND NOT EOSEMULATOR_LIBHV_PATCHED MATCHES "find_package\\(OpenSSL QUIET\\)")
    string(REPLACE "    find_package(OpenSSL)\n" "    find_package(OpenSSL QUIET)\n"
        _libhv_cmake "${EOSEMULATOR_LIBHV_PATCHED}")
    file(WRITE "${libhv_SOURCE_DIR}/CMakeLists.txt" "${_libhv_cmake}")
    message(STATUS "libhv: patched CMakeLists.txt (quiet OpenSSL lookup)")
endif()

# The checkout is only ever read for include/hv and the source directories the options
# above leave enabled. Everything else is dead weight in the build tree: the git history,
# the rendered docs and blog HTML, the example programs, the benchmark harnesses.
foreach(dead IN ITEMS .git docs html examples echo-servers unittest misc)
    if(EXISTS "${libhv_SOURCE_DIR}/${dead}")
        file(REMOVE_RECURSE "${libhv_SOURCE_DIR}/${dead}")
    endif()
endforeach()