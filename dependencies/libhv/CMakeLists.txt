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

# The checkout is only ever read for include/hv and the source directories the options
# above leave enabled. Everything else is dead weight in the build tree: the git history,
# the rendered docs and blog HTML, the example programs, the benchmark harnesses.
foreach(dead IN ITEMS .git docs html examples echo-servers unittest misc)
    if(EXISTS "${libhv_SOURCE_DIR}/${dead}")
        file(REMOVE_RECURSE "${libhv_SOURCE_DIR}/${dead}")
    endif()
endforeach()