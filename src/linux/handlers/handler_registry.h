#pragma once

#include <cstdint>
#include <unordered_map>

#include <plog/Log.h>

#include "anticheat/begin_session_handler.h"
#include "anticheat/end_session_handler.h"
#include "anticheat/receive_message_handler.h"
#include "common/handshake_packet_handler.h"
#include "common/initialize_eos_handler.h"
#include "common/protocol/packet.h"
#include "notification/notify_message_to_server_handler.h"
#include "platform/create_platform_handler.h"

class handler_registry {
public:
	using HandlerFuncPtr = void (*)(std::shared_ptr<packet>);

	static inline std::unordered_map<uint8_t, HandlerFuncPtr> handlers;

	static void init() {
		handlers.reserve(8);

		handlers[HANDSHAKE_PACKET_ID] = handshake_packet_handler::handle;
		handlers[CREATE_PLATFORM_PACKET_ID] = create_platform_handler::handle;
		handlers[INITIALIZE_EOS_PACKET_ID] = initialize_eos_handler::handle;
		handlers[BEGIN_SESSION_PACKET_ID] = begin_session_handler::handle;
		handlers[NOTIFY_MESSAGE_TO_SERVER_PACKET_ID] = notify_message_to_server_handler::handle;
		handlers[RECEIVE_MESSAGE_PACKET_ID] = receive_message_handler::handle;
		handlers[END_SESSION_PACKET_ID] = end_session_handler::handle;

		PLOGD.printf("Collected %zu handlers", handlers.size());
	}

	// Verbose rather than error: an unknown id is normal while the protocol is
	// ahead of the emulator, and the caller already has the id in the log line.
	static HandlerFuncPtr get_handler_by_id(const uint8_t packet_id) {
		const auto found = handlers.find(packet_id);
		if (found == handlers.end()) {
			PLOGV.printf("No handler for packet id %d", static_cast<int>(packet_id));
			return nullptr;
		}

		return found->second;
	}
};