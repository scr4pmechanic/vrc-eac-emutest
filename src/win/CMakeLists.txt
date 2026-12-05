cmake_minimum_required(VERSION 3.29)
project(EOSSDK-Win64-Shipping)

# The dependency step already resolved this; the cache carries OPENSSL_ROOT_DIR across.
find_package(OpenSSL QUIET)

add_library(EOSSDK-Win64-Shipping SHARED
        ${includes_deps}
        dllmain.cpp
        logging.cpp
        logging.h
        emulator_client.cpp
        emulator_client.h
        emulator_initializer.cpp
        emulator_initializer.h
        exports.def

        eos_impl/eos_general_impl.cpp
        eos_impl/eos_notification_impl.cpp
        eos_impl/eos_platform_impl.cpp
        eos_impl/eos_session_impl.cpp
        eos_impl/eos_anticheat_impl.cpp

        handler/handlers/client_packet_handler.cpp
        handler/handlers/client_packet_handler.h
        handler/packet_handler.h
        handler/handler_registry.cpp
        handler/handler_registry.h

        sock/packet_sender.cpp
        sock/packet_sender.h
        sock/websocket_client.cpp
        sock/websocket_client.h

        # Compiled once for both targets; see the root CMakeLists.
        $<TARGET_OBJECTS:eosemulator_common>
)

# Every call below uses the keyword form; mixing plain and keyword on one target is a
# configure error.
target_link_libraries(EOSSDK-Win64-Shipping PRIVATE hv_static crashlog)

# The shared objects carry their own OpenSSL define; this is the link side, applied by
# the hardening function in the root CMakeLists.