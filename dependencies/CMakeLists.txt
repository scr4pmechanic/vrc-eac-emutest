include(FetchContent)

message(STATUS "Configuring third-party dependencies...")

# Enable parallel builds for MSVC targets where applicable
if(MSVC)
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
