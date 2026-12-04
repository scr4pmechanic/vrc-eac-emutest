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

        ../common/utils.cpp
        ../common/utils.h
        ../common/log_bridge.cpp
        ../common/log_bridge.h
        ../common/crypto/sha256.cpp
        ../common/crypto/sha256.h
        ../common/tls/self_signed_cert.cpp
        ../common/tls/self_signed_cert.h

        ../common/protocol/packet_codec.cpp
        ../common/protocol/packet_codec.h
        ../common/protocol/packet_factory.cpp
        ../common/protocol/packet_factory.h
        ../common/protocol/packets/begin_session_packet.cpp
        ../common/protocol/packets/begin_session_packet.h
        ../common/protocol/packets/create_platform_packet.cpp
        ../common/protocol/packets/create_platform_packet.h
        ../common/protocol/packets/end_session_packet.cpp
        ../common/protocol/packets/end_session_packet.h
        ../common/protocol/packets/handshake_packet.cpp
        ../common/protocol/packets/handshake_packet.h
        ../common/protocol/packets/initialize_eos_packet.cpp
        ../common/protocol/packets/initialize_eos_packet.h
        ../common/protocol/packets/notify_message_to_server_packet.cpp
        ../common/protocol/packets/notify_message_to_server_packet.h
        ../common/protocol/packets/receive_message_packet.cpp
        ../common/protocol/packets/receive_message_packet.h

        ../common/api/requests/id2string_request.cpp
        ../common/api/requests/id2string_request.h
        ../common/api/requests/login_request.cpp
        ../common/api/requests/login_request.h
        ../common/api/requests/login_status_request.cpp
        ../common/api/requests/login_status_request.h
        ../common/api/response/id2string_response.cpp
        ../common/api/response/id2string_response.h
        ../common/api/response/login_response.cpp
        ../common/api/response/login_response.h
        ../common/api/response/login_status_response.cpp
        ../common/api/response/login_status_response.h
)

# Every call below uses the keyword form; mixing plain and keyword on one target is a
# configure error.
target_link_libraries(EOSSDK-Win64-Shipping PRIVATE hv_static crashlog)

if(OpenSSL_FOUND)
    # self_signed_cert.cpp compiles its OpenSSL half only when this is defined. libhv
    # exports the define to its own targets, not to consumers, so it is repeated here.
    target_compile_definitions(EOSSDK-Win64-Shipping PRIVATE WITH_OPENSSL=1)
    target_link_libraries(EOSSDK-Win64-Shipping PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()