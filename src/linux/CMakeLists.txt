cmake_minimum_required(VERSION 3.29)
project(version)

# The dependency step already resolved this; the cache carries OPENSSL_ROOT_DIR across.
find_package(OpenSSL QUIET)

add_library(version SHARED
        ${includes_deps}
        dllmain.cpp
        bootstrapper.cpp
        bootstrapper.h
        exports.def
        forwarding/exports.cpp
        forwarding/forwarder.cpp
        forwarding/forwarder.h
        servers/websocket_server.cpp
        servers/websocket_server.h
        servers/http_server.cpp
        servers/http_server.h
        eos/eos_logger.h
        eos/eos_platform.h
        eos/eos_platform.cpp
        eos/eos_utils.h
        eos/eos.cpp
        eos/eos.h
        eos/eos_connect.cpp
        eos/eos_connect.h
        eos/eos_anticheat.cpp
        eos/eos_anticheat.h
        handlers/handler_registry.h
        handlers/platform/create_platform_handler.cpp
        handlers/platform/create_platform_handler.h
        handlers/common/initialize_eos_handler.cpp
        handlers/common/initialize_eos_handler.h
        handlers/common/handshake_packet_handler.cpp
        handlers/common/handshake_packet_handler.h
        handlers/anticheat/begin_session_handler.cpp
        handlers/anticheat/begin_session_handler.h
        handlers/notification/notify_message_to_server_handler.cpp
        handlers/notification/notify_message_to_server_handler.h
        handlers/anticheat/receive_message_handler.cpp
        handlers/anticheat/receive_message_handler.h
        handlers/anticheat/end_session_handler.cpp
        handlers/anticheat/end_session_handler.h
        api/api_handler_registry.h
        api/id2string_handler.cpp
        api/id2string_handler.h
        api/login_handler.cpp
        api/login_handler.h
        api/login_status_handler.cpp
        api/login_status_handler.h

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
target_link_libraries(version PRIVATE hv_static crashlog)

if(OpenSSL_FOUND)
    # self_signed_cert.cpp compiles its OpenSSL half only when this is defined. libhv
    # exports the define to its own targets, not to consumers, so it is repeated here.
    target_compile_definitions(version PRIVATE WITH_OPENSSL=1)
    target_link_libraries(version PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()