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

find_package(OpenSSL QUIET)

# Everything under src/common is shared by both targets. As a plain source list it was
# compiled twice, per target, from a list repeated in each CMakeLists - which is how the
# two halves drifted into different proof encodings. One object library, compiled once.
add_library(eosemulator_common OBJECT
        src/common/utils.cpp
        src/common/utils.h
        src/common/log_bridge.cpp
        src/common/log_bridge.h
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
# utils.cpp fails on a missing header. The explicit include roots repeat the directory
# scope above so this target cannot be broken by a later reordering.
target_include_directories(eosemulator_common PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/includes"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${plog_SOURCE_DIR}/include"
)
target_link_libraries(eosemulator_common PRIVATE hv_static)

# self_signed_cert.cpp compiles its OpenSSL half only when this is defined, and it needs
# the headers to do so. The final targets repeat the define through the hardening
# function; this is the compile side of it for the shared objects.
#
# The condition matches dependencies/libhv's own switch, so the object files never
# enable TLS against a libhv that was built without it.
if(OpenSSL_FOUND)
    target_compile_definitions(eosemulator_common PRIVATE WITH_OPENSSL=1)
    target_link_libraries(eosemulator_common PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

# OpenSSL must not be a load-time dependency.
#
# version.dll is loaded by the game before anything else runs, by path, with nothing
# on the search order but the game folder. A hard import on libssl/libcrypto that is
# not sitting next to it makes that load fail and the emulator never starts at all -
# no console, no log, nothing - because the half that would have reported it is the
# half that failed.
#
# Two things prevent that:
#
#  * the runtime DLLs are copied next to each target, so a normal build ships them
#  * delay-load, so if they still go missing the imports resolve only when a TLS
#    symbol is actually reached and the transport degrades to plaintext instead
#
# Callers additionally probe tls::openssl_available() before touching any OpenSSL
# symbol, because a delay-loaded import that is missing raises rather than returns.
function(eosemulator_harden_openssl target)
    if(NOT TARGET "${target}" OR NOT OpenSSL_FOUND)
        return()
    endif()

    target_link_libraries(${target} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(${target} PRIVATE WITH_OPENSSL=1)

    # IMPORTED_LOCATION for these targets is the import library, not the DLL, so the
    # type is what says whether there is anything to deploy at all.
    get_target_property(_ssl_type OpenSSL::SSL TYPE)
    get_target_property(_crypto_type OpenSSL::Crypto TYPE)
    if(NOT _ssl_type STREQUAL "SHARED_LIBRARY" AND NOT _crypto_type STREQUAL "SHARED_LIBRARY")
        message(STATUS "${target}: OpenSSL is static, nothing to deploy")
        return()
    endif()

    if(MSVC)
        # The delay-load helper stubs. Without this the linker wants the DLLs at load,
        # and /DELAYLOAD is an MSVC (and lld-link) option only.
        target_link_libraries(${target} PRIVATE delayimp)

        # Fixed names: the import table carries whichever pair this OpenSSL shipped, and
        # LNK4199 (delay-load ignored, no imports) is a harmless warning for the rest.
        foreach(_name
                libssl-4-x64.dll libcrypto-4-x64.dll
                libssl-3-x64.dll libcrypto-3-x64.dll
                libssl-1_1-x64.dll libcrypto-1_1-x64.dll
                libssl-4.dll libcrypto-4.dll
                libssl-3.dll libcrypto-3.dll
                libssl-1_1.dll libcrypto-1_1.dll)
            target_link_options(${target} PRIVATE "/DELAYLOAD:${_name}")
        endforeach()
    elseif(MINGW)
        # mingw-w64 has no /DELAYLOAD. The copied runtime DLLs are the mitigation, and
        # openssl_available() keeps a missing pair a plaintext fallback rather than a
        # load failure, so nothing here needs a link option.
        message(STATUS "${target}: mingw build, OpenSSL is a hard import")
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
eosemulator_harden_openssl(EOSSDK-Win64-Shipping)
eosemulator_harden_openssl(version)