cmake_minimum_required(VERSION 3.29)
project(EOSEmulator LANGUAGES C CXX)

# `cmake --build build --config Release` is ignored by single-config generators (Ninja,
# Makefiles): the type comes from CMAKE_BUILD_TYPE, which defaults to empty. Empty means no
# /O flag at all, so every $<CONFIG:Release> block below is inert and the artefacts are
# debug builds. Default to Release when nothing was chosen so the usual command does what
# it reads as; an explicit -DCMAKE_BUILD_TYPE still wins.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    message(STATUS "No build type was set on a single-config generator; using Release")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT throughout. The bundled OpenSSL is built with OPENSSL_MSVC_STATIC_RT, so a
# dynamic CRT on our targets would be a mismatch even when it happens to link.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# FetchContent re-runs a git update step on every configure for git-based dependencies,
# and that step needs the checkout's .git to resolve HEAD. Disabling it is what allows the
# .git directories to be deleted after the first populate (see below). Trade-off: changing
# a pinned tag needs the dependency's source directory removed so it re-clones.
set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "" FORCE)

# Keep absolute build paths out of the binaries.
#
# Several sources (libhv's logging macros among them) put __FILE__ into string
# literals, and fetched dependencies are compiled from an absolute path, so the
# raw build location ends up in the artefacts. Trim every root that can appear so
# the strings become relative.
function(eosemulator_trim_source_paths)
    set(prefixes "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
    get_cmake_property(cache_vars CACHE_VARIABLES)
    foreach(var IN LISTS cache_vars)
        if(var MATCHES "^FETCHCONTENT_SOURCE_DIR_")
            list(APPEND prefixes "${${var}}")
        endif()
    endforeach()

    list(REMOVE_DUPLICATES prefixes)

    foreach(prefix IN LISTS prefixes)
        if(NOT prefix)
            continue()
        endif()
        string(REPLACE "\\" "/" unix "${prefix}")
        string(REPLACE "/" "\\" win "${prefix}")
        if(MSVC)
            # /d1trimfile matches against the path as the toolchain resolved it.
            # This MSVC-on-Linux wrapper runs under Wine, so __FILE__ carries a
            # drive prefix ("z:") and either separator style; a few call sites
            # also prepend a separator. Trim every shape.
            foreach(form
                    "${unix}/" "${unix}\\" "z:${unix}/" "z:${win}\\"
                    "\\${unix}/" "\\${win}\\")
                add_compile_options("/d1trimfile:${form}")
            endforeach()
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_compile_options(
                "-fmacro-prefix-map=${unix}/="
                "-ffile-prefix-map=${unix}/="
            )
        endif()
    endforeach()
endfunction()

eosemulator_trim_source_paths()

# Static by default: the DLLs then carry OpenSSL inside them and an install is two files
# with no runtime dependencies. Set OFF to link a static OpenSSL you built yourself and
# point OPENSSL_ROOT_DIR at it.
option(EOSEMULATOR_BUNDLE_OPENSSL "Build the trimmed static OpenSSL in dependencies/openssl" ON)
option(EOSEMULATOR_QUIET_OPENSSL  "Suppress OpenSSL's verbose build output unless it fails" ON)

set(_eos_openssl_install "${CMAKE_BINARY_DIR}/openssl-install")

if(EOSEMULATOR_BUNDLE_OPENSSL)
    # Pre-seed the lookup so it prefers the bundled tree over a system OpenSSL-Win64
    # install. FindOpenSSL invalidates these whenever OPENSSL_ROOT_DIR changes, so this is
    # only a preference; the repair after add_subdirectory(dependencies) is what actually
    # guarantees the bundled copy is used.
    set(OPENSSL_INCLUDE_DIR  "${_eos_openssl_install}/include"        CACHE PATH     "" FORCE)
    set(OPENSSL_SSL_LIBRARY  "${_eos_openssl_install}/lib/libssl.lib"    CACHE FILEPATH "" FORCE)
    set(OPENSSL_CRYPTO_LIBRARY "${_eos_openssl_install}/lib/libcrypto.lib" CACHE FILEPATH "" FORCE)
    set(OPENSSL_ROOT_DIR     "${_eos_openssl_install}"                CACHE PATH     "" FORCE)
    set(OPENSSL_USE_STATIC_LIBS ON CACHE BOOL "Link OpenSSL statically" FORCE)
    set(OPENSSL_MSVC_STATIC_RT ON CACHE BOOL "Use the static CRT with OpenSSL" FORCE)
else()
    find_package(OpenSSL REQUIRED)
endif()

# ---------------------------------------------------------------------------
# Release tuning
# ---------------------------------------------------------------------------

# Off by default: a release build keeps no PDB and no per-object debug stream. Turn on
# when you need to symbolicate a crash dump and can afford the disk.
option(EOSEMULATOR_DEBUG_INFO "Keep debug symbols in release builds" OFF)

# Off: the sources use anonymous namespaces in several translation units, and a unity
# build folds those into one and collides the internal names.
option(EOSEMULATOR_UNITY_BUILD "Merge translation units to cut compile time" OFF)

# /W4 is on for our own code (see eosemulator_base); /WX is a switch because the first
# build after turning it on usually has something to fix.
option(EOSEMULATOR_WERROR "Treat warnings in our own sources as errors" OFF)

if(MSVC)
    # /GL is the lever that actually shrinks the DLLs: whole-program optimisation lets the
    # linker drop every unreferenced function and fold identical ones across plog, libhv
    # and OpenSSL, not just within our own objects. /Gy and /Gw give it per-function and
    # per-data granularity to work with. /Ob3 is deliberately absent: it inlines harder
    # than /O2's /Ob2 and makes the code bigger.
    add_compile_options(
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/Oi>
        $<$<CONFIG:Release>:/Gy>
        $<$<CONFIG:Release>:/Gw>
        $<$<CONFIG:Release>:/GL>
        $<$<CONFIG:Release>:/GS->
        # Drops unreferenced COMDATs at compile time instead of leaving them for the
        # linker, so the .obj and the IL stream are both smaller.
        $<$<CONFIG:Release>:/Zc:inline>
    )

    if(EOSEMULATOR_DEBUG_INFO)
        add_compile_options($<$<CONFIG:Release>:/Zi>)
        add_link_options($<$<CONFIG:Release>:/DEBUG>)
    else()
        # No /Z7 either: the debug stream is the bulk of every .obj, and /GL stores the IL
        # next to it, so leaving it out is most of the intermediate size and link time.
        add_link_options($<$<CONFIG:Release>:/DEBUG:NONE>)
    endif()

    add_link_options(
        $<$<CONFIG:Release>:/LTCG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
        $<$<CONFIG:Release>:/INCREMENTAL:NO>
    )
endif()

# Ensure third-party builds (especially OpenSSL on MSVC) do not fail if /WX is injected
# via environment variables or toolchain files, and suppress OpenSSL warning spam if
# requested. The subsystem switches live in dependencies/openssl, not here.
if(MSVC AND EOSEMULATOR_QUIET_OPENSSL)
    set(EOSEMULATOR_OPENSSL_EXTRA_CFLAGS "/W0 /WX-" CACHE INTERNAL "")
endif()

add_subdirectory(dependencies)

# libhv calls find_package(OpenSSL) at configure time, before the bundled archives exist.
# When that resolves nothing it falls back to bare `ssl`/`crypto` names — which MSVC cannot
# find on the link line — and adds no include directory, so ssl/openssl.c fails on
# <openssl/ssl.h>. Force the real dependency onto hv_static so the outcome no longer
# depends on what find_package decided.
#
# libhv links hv_static with the plain signature, so this has to be plain too; the plain
# form is PUBLIC semantics for a static library, which is what the interface needs.
if(EOSEMULATOR_BUNDLE_OPENSSL AND TARGET hv_static)
    get_target_property(_hv_links hv_static INTERFACE_LINK_LIBRARIES)
    if(_hv_links)
        list(REMOVE_ITEM _hv_links ssl crypto)
        set_target_properties(hv_static PROPERTIES INTERFACE_LINK_LIBRARIES "${_hv_links}")
    endif()
    target_link_libraries(hv_static eosemulator_openssl)
endif()

# FetchContent leaves a full git checkout in every dependency. The history is never read
# after configure, and with FETCHCONTENT_UPDATES_DISCONNECTED above nothing tries to run
# git in these trees again. The download archives are only needed once.
file(GLOB _eos_dep_git LIST_DIRECTORIES true "${CMAKE_BINARY_DIR}/_deps/*-src/.git")
foreach(_git IN LISTS _eos_dep_git)
    if(IS_DIRECTORY "${_git}")
        file(REMOVE_RECURSE "${_git}")
    endif()
endforeach()

foreach(_archive IN ITEMS perl-portable.zip jom.zip)
    if(EXISTS "${CMAKE_BINARY_DIR}/${_archive}")
        file(REMOVE "${CMAKE_BINARY_DIR}/${_archive}")
    endif()
endforeach()

# Every FetchContent/ExternalProject populate leaves its own throwaway glue tree behind:
# a "-subbuild" directory (the sub-CMake-project that drove the populate/clone step) next
# to every entry under _deps, plus openssl_build's own "<name>-prefix" scaffolding
# (src/tmp/stamp bookkeeping ExternalProject_Add creates by default). None of it is read
# again after configure, so it is pure build-directory clutter.
file(GLOB _eos_dep_subbuild LIST_DIRECTORIES true "${CMAKE_BINARY_DIR}/_deps/*-subbuild")
foreach(_subbuild IN LISTS _eos_dep_subbuild)
    if(IS_DIRECTORY "${_subbuild}")
        file(REMOVE_RECURSE "${_subbuild}")
    endif()
endforeach()

if(IS_DIRECTORY "${CMAKE_BINARY_DIR}/openssl_build-prefix")
    file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/openssl_build-prefix")
endif()

# Removes what the build only needs until it has run. Not wired into ALL: the OpenSSL
# source tree has to survive for an incremental rebuild, so this is a deliberate call.
add_custom_target(prune
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/openssl-src"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/perl-portable"
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${CMAKE_BINARY_DIR}/jom"
    COMMENT "Pruned OpenSSL source, portable Perl and jom; reconfigure re-fetches them"
    VERBATIM)

# Shared interface target for common include paths and base libraries so we avoid
# global include_directories() / link_libraries() side effects.
add_library(eosemulator_base INTERFACE)

# Our own headers first: <common/...> resolves through the first entry and stays a
# non-external include, so warnings in our own code still surface under /W4.
target_include_directories(eosemulator_base INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/includes"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# Third-party headers as SYSTEM: CMake emits /external:I for these on MSVC, which combined
# with /external:anglebrackets below keeps /W4 about our code instead of libhv's.
target_include_directories(eosemulator_base SYSTEM INTERFACE
    "${plog_SOURCE_DIR}/include"
    "${CMAKE_BINARY_DIR}/_deps/libhv-src/include"
)

if(MSVC)
    target_compile_options(eosemulator_base INTERFACE
        /W4
        /external:anglebrackets
        /external:W0
        $<$<BOOL:${EOSEMULATOR_WERROR}>:/WX>
    )
endif()

target_link_libraries(eosemulator_base INTERFACE
    minhook
    hv_static
)

# CONFIGURE_DEPENDS so adding a file re-runs the glob instead of needing a
# manual reconfigure. Keep only headers here so .cpp files are compiled once per target.
file(GLOB_RECURSE EOSEMULATOR_COMMON_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/includes/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/includes/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/common/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/common/*.h"
)

# Everything under src/common is shared by both targets. One object library, compiled once.
add_library(eosemulator_common OBJECT
    ${EOSEMULATOR_COMMON_HEADERS}

    src/common/sys/paths.cpp
    src/common/sys/paths.h
    src/common/sys/process.cpp
    src/common/sys/process.h
    src/common/sys/text.cpp
    src/common/sys/text.h

    src/common/config/json_config.cpp
    src/common/config/json_config.h

    src/common/log/log.cpp
    src/common/log/log.h
    src/common/log/format.cpp
    src/common/log/format.h
    src/common/log/state.cpp
    src/common/log/state.h
    src/common/log/console_sink.cpp
    src/common/log/console_sink.h
    src/common/log/file_sink.cpp
    src/common/log/file_sink.h
    src/common/log/router.cpp
    src/common/log/router.h

    src/common/libhv/hv_log.cpp
    src/common/libhv/hv_log.h
    src/common/libhv/hv_plog.h
    src/common/pipe/log_bridge.cpp
    src/common/pipe/log_bridge.h
    src/common/net/transport_probe.cpp
    src/common/net/transport_probe.h

    src/common/crypto/sha256.cpp
    src/common/crypto/sha256.h
    src/common/tls/self_signed_cert.cpp
    src/common/tls/self_signed_cert.h

    src/common/protocol/packet_codec.cpp
    src/common/protocol/packet_codec.h
    src/common/protocol/packet_factory.cpp
    src/common/protocol/packet_factory.h
    src/common/protocol/packets/begin_session_packet.cpp
    src/common/protocol/packets/begin_session_packet.h
    src/common/protocol/packets/create_platform_packet.cpp
    src/common/protocol/packets/create_platform_packet.h
    src/common/protocol/packets/end_session_packet.cpp
    src/common/protocol/packets/end_session_packet.h
    src/common/protocol/packets/handshake_packet.cpp
    src/common/protocol/packets/handshake_packet.h
    src/common/protocol/packets/initialize_eos_packet.cpp
    src/common/protocol/packets/initialize_eos_packet.h
    src/common/protocol/packets/notify_message_to_server_packet.cpp
    src/common/protocol/packets/notify_message_to_server_packet.h
    src/common/protocol/packets/receive_message_packet.cpp
    src/common/protocol/packets/receive_message_packet.h

    src/common/api/requests/user_id_request.h
    src/common/api/requests/id2string_request.h
    src/common/api/requests/login_request.cpp
    src/common/api/requests/login_request.h
    src/common/api/requests/login_status_request.h
    src/common/api/response/id2string_response.cpp
    src/common/api/response/id2string_response.h
    src/common/api/response/login_response.cpp
    src/common/api/response/login_response.h
    src/common/api/response/login_status_response.cpp
    src/common/api/response/login_status_response.h
)

set_target_properties(eosemulator_common PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    FOLDER "Core"
    UNITY_BUILD ${EOSEMULATOR_UNITY_BUILD}
)

target_link_libraries(eosemulator_common PRIVATE
    eosemulator_base
    hv_static
)

target_compile_definitions(eosemulator_common PRIVATE WITH_OPENSSL=1)
if(EOSEMULATOR_BUNDLE_OPENSSL)
    target_link_libraries(eosemulator_common PRIVATE eosemulator_openssl)
else()
    target_link_libraries(eosemulator_common PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

# OpenSSL is a hard import on both targets: no delay-load, no runtime probe, no
# plaintext fallback. If it is missing at link time the build stops instead of producing
# a DLL that raises on the first keygen.
function(eosemulator_configure_dll target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "eosemulator_configure_dll: target '${target}' does not exist")
    endif()

    # The link flags are already global (add_link_options above); only the target-specific
    # bits live here so the two do not drift apart.
    target_link_libraries(${target} PRIVATE
        eosemulator_base
        hv_static
        crashlog
    )

    if(WIN32)
        target_link_libraries(${target} PRIVATE ws2_32)
    endif()

    target_compile_definitions(${target} PRIVATE WITH_OPENSSL=1)
    set_target_properties(${target} PROPERTIES
        UNITY_BUILD ${EOSEMULATOR_UNITY_BUILD}
    )

    if(EOSEMULATOR_BUNDLE_OPENSSL)
        target_link_libraries(${target} PRIVATE eosemulator_openssl)
        message(STATUS "${target}: Linking bundled static OpenSSL")
    else()
        target_link_libraries(${target} PRIVATE OpenSSL::SSL OpenSSL::Crypto)

        get_target_property(_ssl_type OpenSSL::SSL TYPE)
        get_target_property(_crypto_type OpenSSL::Crypto TYPE)
        if(_ssl_type STREQUAL "SHARED_LIBRARY" OR _crypto_type STREQUAL "SHARED_LIBRARY")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_RUNTIME_DLLS:${target}>" "$<TARGET_FILE_DIR:${target}>"
                COMMAND_EXPAND_LISTS
                VERBATIM
            )
            message(STATUS "${target}: OpenSSL runtime DLLs will be copied next to the target")
        else()
            message(STATUS "${target}: External OpenSSL is static, nothing to deploy")
        endif()
    endif()
endfunction()

# Enable IDE folder grouping
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

add_subdirectory(src/win)
add_subdirectory(src/linux)

eosemulator_configure_dll(EOSSDK-Win64-Shipping)
eosemulator_configure_dll(version)