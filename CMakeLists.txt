cmake_minimum_required(VERSION 3.29)
project(EOSEmulator)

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
            add_compile_options("-fmacro-prefix-map=${unix}/=")
            add_compile_options("-ffile-prefix-map=${unix}/=")
        endif()
    endforeach()
endfunction()

eosemulator_trim_source_paths()

add_subdirectory(dependencies)

# Both targets link MinHook and both need these include roots, so they stay global
# rather than being repeated per target. Moving them to target_include_directories
# on one target alone left the other with no include path at all.
link_libraries(minhook)
include_directories(${plog_SOURCE_DIR}/include)
include_directories(includes)
include_directories(src)

# CONFIGURE_DEPENDS so adding a file re-runs the glob instead of needing a
# manual reconfigure. Keep only headers here so .cpp files are compiled once per target.
file(GLOB_RECURSE includes_deps CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/includes/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/includes/*.h"

        "${CMAKE_CURRENT_SOURCE_DIR}/src/common/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/common/*.h"
)

# Required, not optional. TLS is the only transport now, so a configure without
# OpenSSL is a hard error instead of a build that silently serves plaintext.
find_package(OpenSSL REQUIRED)

# Everything under src/common is shared by both targets. As a plain source list it was
# compiled twice, per target, from a list repeated in each CMakeLists - which is how the
# two halves drifted into different proof encodings. One object library, compiled once.
#
# Grouped by area: sys and text are leaf utilities, config reads the JSON both halves
# own, log is the sink stack, pipe is the plugin bridge, libhv wraps libhv's logger.
add_library(eosemulator_common OBJECT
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
set_target_properties(eosemulator_common PROPERTIES POSITION_INDEPENDENT_CODE ON)

# An object library is a target of its own, so nothing the DLLs get from their own
# target_link_libraries reaches it. hv_static carries libhv's include roots, and the
# common sources include hv/hlog.h, so it has to be linked here too or the compile of
# hv_log.cpp fails on a missing header. The explicit include roots repeat the directory
# scope above so this target cannot be broken by a later reordering.
target_include_directories(eosemulator_common PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/includes"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${plog_SOURCE_DIR}/include"
)
target_link_libraries(eosemulator_common PRIVATE hv_static)

# self_signed_cert.cpp needs the headers and the define. Unconditional, because the
# configure above already refused to run without OpenSSL.
target_compile_definitions(eosemulator_common PRIVATE WITH_OPENSSL=1)
target_link_libraries(eosemulator_common PRIVATE OpenSSL::SSL OpenSSL::Crypto)

# OpenSSL is a hard import on both targets: no delay-load, no runtime probe, no
# plaintext fallback. If the DLLs are missing at run time the module fails to load and
# says so, instead of raising on the first call half way through a keygen.
#
# The runtime DLLs are copied next to each target so a normal build ships them.
function(eosemulator_require_openssl target)
    if(NOT TARGET "${target}")
        return()
    endif()

    target_link_libraries(${target} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(${target} PRIVATE WITH_OPENSSL=1)

    # transport_probe.cpp is compiled into the shared object library, but the import
    # library has to be on the link line of the thing that ends up as a DLL. hv_static
    # already pulls it in transitively; this makes it explicit.
    target_link_libraries(${target} PRIVATE ws2_32)

    # IMPORTED_LOCATION for these targets is the import library, not the DLL, so the
    # type is what says whether there is anything to deploy at all.
    get_target_property(_ssl_type OpenSSL::SSL TYPE)
    get_target_property(_crypto_type OpenSSL::Crypto TYPE)
    if(NOT _ssl_type STREQUAL "SHARED_LIBRARY" AND NOT _crypto_type STREQUAL "SHARED_LIBRARY")
        message(STATUS "${target}: OpenSSL is static, nothing to deploy")
        return()
    endif()

    # TARGET_RUNTIME_DLLS resolves the real runtime files of every imported shared
    # target. COMMAND_EXPAND_LISTS is what makes that a list instead of one argument.
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_RUNTIME_DLLS:${target}>" "$<TARGET_FILE_DIR:${target}>"
        COMMAND_EXPAND_LISTS
        VERBATIM)

    message(STATUS "${target}: OpenSSL runtime DLLs will be copied next to the target")
endfunction()

add_subdirectory(src/win)
add_subdirectory(src/linux)

# After the targets exist. Both DLLs live in the game folder next to version.dll, so
# both need the same treatment.
eosemulator_require_openssl(EOSSDK-Win64-Shipping)
eosemulator_require_openssl(version)