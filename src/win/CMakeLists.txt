add_library(EOSSDK-Win64-Shipping SHARED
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
    eos_impl/replayable_state.h
    eos_impl/registration_list.h

    handler/handlers/client_packet_handler.cpp
    handler/handlers/client_packet_handler.h
    handler/packet_handler.h

    sock/packet_sender.cpp
    sock/packet_sender.h
    sock/websocket_client.cpp
    sock/websocket_client.h

    # Compiled once for both targets; see the root CMakeLists.
    $<TARGET_OBJECTS:eosemulator_common>
)

set_target_properties(EOSSDK-Win64-Shipping PROPERTIES
    PREFIX ""
    FOLDER "Targets"
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" PREFIX "Source Files" FILES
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
    eos_impl/replayable_state.h
    eos_impl/registration_list.h
    handler/handlers/client_packet_handler.cpp
    handler/handlers/client_packet_handler.h
    handler/packet_handler.h
    sock/packet_sender.cpp
    sock/packet_sender.h
    sock/websocket_client.cpp
    sock/websocket_client.h
)