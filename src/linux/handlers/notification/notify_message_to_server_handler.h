#pragma once

#include <common/protocol/packet.h>

#include <memory>

#include "common/eos/eos_anticheat_types.h"

namespace anticheat_notification {
	EOS_DECLARE_FUNC(void) on_message_to_server(const EOS_AntiCheatClient_OnMessageToServerCallbackInfo* data);

	void ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int api_version);

	// Resolves the interface itself and binds. Used by the reconnect replay, whose
	// packets arrive after the cached handle has been cleared by the transport drop.
	void rebind(int api_version);

	void clear_message_to_server_bound();
}

class notify_message_to_server_handler {
public:
	// static: handler_registry stores the address directly in a plain function pointer.
	static void handle(std::shared_ptr<packet> packet);
};