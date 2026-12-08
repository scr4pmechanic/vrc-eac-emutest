cmake_minimum_required(VERSION 3.29)
project(EOSEmulator LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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
option(EOSEMULATOR_QUIET_OPENSSL  "Suppress OpenSSL's verbose C4267/C4244 build output unless it fails" ON)

if(EOSEMULATOR_BUNDLE_OPENSSL)
    set(OPENSSL_USE_STATIC_LIBS ON CACHE BOOL "Link OpenSSL statically" FORCE)
    set(OPENSSL_MSVC_STATIC_RT ON CACHE BOOL "Use the static CRT with OpenSSL" FORCE)
else()
    find_package(OpenSSL REQUIRED)
endif()

# Ensure third-party builds (especially OpenSSL on MSVC) do not fail if /WX is injected
# via environment variables or toolchain files, and suppress OpenSSL warning spam if requested.
if(MSVC AND EOSEMULATOR_QUIET_OPENSSL)
    set(EOSEMULATOR_OPENSSL_EXTRA_CFLAGS "/W0 /WX-" CACHE INTERNAL "")
endif()

add_subdirectory(dependencies)

# Shared interface target for common include paths and base libraries so we avoid
# global include_directories() / link_libraries() side effects.
add_library(eosemulator_base INTERFACE)
target_include_directories(eosemulator_base INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/includes"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${plog_SOURCE_DIR}/include"
    "${CMAKE_BINARY_DIR}/_deps/libhv-src/include"
)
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

    src/common/config/identity.cpp
    src/common/config/identity.h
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

    src/common/api/requests/id2string_request.cpp
    src/common/api/requests/id2string_request.h
    src/common/api/requests/login_request.cpp
    src/common/api/requests/login_request.h
    src/common/api/requests/login_status_request.cpp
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

    target_link_libraries(${target} PRIVATE
        eosemulator_base
        hv_static
        crashlog
    )

    if(WIN32)
        target_link_libraries(${target} PRIVATE ws2_32)
    endif()

    target_compile_definitions(${target} PRIVATE WITH_OPENSSL=1)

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