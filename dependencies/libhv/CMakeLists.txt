message(STATUS "Fetching libhv...")

# TLS needs OpenSSL. Probe the standard Windows install locations first, so a stock
# ShiningLight or vcpkg install is picked up with no environment setup.
#
# ProgramFiles(x86) is deliberately absent: its parentheses terminate the $ENV{} name
# parse, and the 32-bit tree is never the right one for these targets anyway.
if(NOT OPENSSL_ROOT_DIR)
    foreach(_candidate
            "$ENV{ProgramFiles}/OpenSSL-Win64"
            "$ENV{ProgramW6432}/OpenSSL-Win64"
            "C:/Program Files/OpenSSL-Win64"
            "C:/OpenSSL-Win64"
            "C:/vcpkg/installed/x64-windows"
            "$ENV{VCPKG_ROOT}/installed/x64-windows")
        if(EXISTS "${_candidate}/include/openssl/ssl.h")
            set(OPENSSL_ROOT_DIR "${_candidate}")
            message(STATUS "Using OpenSSL at ${OPENSSL_ROOT_DIR}")
            break()
        endif()
    endforeach()
endif()

find_package(OpenSSL QUIET)

if(OpenSSL_FOUND)
    # Seeding the cache before the subproject is added is the only way to make libhv's
    # option() pick this up.
    set(WITH_OPENSSL ON CACHE BOOL "Build libhv with OpenSSL" FORCE)
else()
    set(WITH_OPENSSL OFF CACHE BOOL "Build libhv with OpenSSL" FORCE)
    message(WARNING
        "OpenSSL was not found, so libhv will build without TLS and the transport will "
        "run in plaintext.\n"
        "Install it and re-configure to enable TLS:\n"
        "  winget install --id ShiningLight.OpenSSL.Dev -e\n"
        "or set OPENSSL_ROOT_DIR to an OpenSSL 3.x install.")
endif()

FetchContent_Declare(
         libhv
         GIT_REPOSITORY "https://github.com/ithewei/libhv"
         GIT_TAG "origin/master"
 )
 FetchContent_MakeAvailable(libhv)