add_library(version SHARED
    dllmain.cpp
    bootstrapper.cpp
    bootstrapper.h
    dispatch_table.h
    version.rc
    exports.def

    forwarding/exports.cpp
    forwarding/forwarder.cpp
    forwarding/forwarder.h

    servers/websocket_server.cpp
    servers/websocket_server.h
    servers/http_server.cpp
    servers/http_server.h
    servers/bind_retry.h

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

    # Compiled once for both targets; see the root CMakeLists.
    $<TARGET_OBJECTS:eosemulator_common>
)

set_target_properties(version PROPERTIES
    PREFIX ""
    FOLDER "Targets"
)

# The resource is the one piece of identity the game can read without touching code:
# without it the proxy carries no CompanyName, no FileVersion and no original filename,
# while the system DLL it stands in for carries all three.
#
# /c65001 is an rc.exe switch. On the target it lands on cl, which does not know it and
# warns D9002 once per source; on the source it lands on rc, which is the tool that reads
# the file.
if(MSVC)
    set_source_files_properties(version.rc PROPERTIES COMPILE_OPTIONS "/c65001")
endif()

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" PREFIX "Source Files" FILES
    dllmain.cpp
    bootstrapper.cpp
    bootstrapper.h
    dispatch_table.h
    version.rc
    exports.def
    forwarding/exports.cpp
    forwarding/forwarder.cpp
    forwarding/forwarder.h
    servers/websocket_server.cpp
    servers/websocket_server.h
    servers/http_server.cpp
    servers/http_server.h
    servers/bind_retry.h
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
)