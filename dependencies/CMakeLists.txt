include(FetchContent)

message(STATUS "Configuring third-party dependencies...")

# Ninja already schedules one cl.exe per source file, so /MP only adds oversubscription
# there. The Visual Studio generator is per-project serial unless it is set.
if(MSVC AND CMAKE_GENERATOR MATCHES "Visual Studio")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
endif()

add_subdirectory(plog)
add_subdirectory(minhook)
add_subdirectory(crashlog)

if(EOSEMULATOR_BUNDLE_OPENSSL)
    add_subdirectory(openssl)
endif()

# libhv must come after openssl so OpenSSL::SSL and OpenSSL::Crypto targets exist
add_subdirectory(libhv)