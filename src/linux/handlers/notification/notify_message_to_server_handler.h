#pragma once

#include <memory>

#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packet.h"

namespace anticheat_notification {
	void ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int api_version);
	void clear_message_to_server_bound();
}

class notify_message_to_server_handler {
public:
	static void handle(std::shared_ptr<packet> packet);
};