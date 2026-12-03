#include "notify_message_to_server_handler.h"

#include <plog/Log.h>

#include <string>
#include <vector>

#include "base64.hpp"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../servers/websocket_server.h"

namespace anticheat_notification {
	EOS_HAntiCheatClient current_handle = 0;
	EOS_NotificationId message_to_server_notification_id = 0;
	EOS_AntiCheatClient_AddNotifyMessageToServerOptions bind_options{};

	// Two bind packets are replayed per reconnect and begin_session also binds, so
	// this has to be idempotent here rather than at either call site. Otherwise each
	// reconnect stacks another subscription and every server message arrives N times.
	bool message_to_server_bound = false;

	EOS_DECLARE_FUNC(void) on_message_to_server(const EOS_AntiCheatClient_OnMessageToServerCallbackInfo* data) {
		const char* bytes = static_cast<const char*>(data->MessageData);

		auto packet = std::make_shared<notify_message_to_server_packet>();
		packet->options.ApiVersion = bind_options.ApiVersion;
		packet->base64_message_data = nullable_string(
			base64::encode_into<std::string>(bytes, bytes + data->MessageDataSizeBytes));
		packet->message_data_size = static_cast<int>(data->MessageDataSizeBytes);
		websocket_server::send_packet(packet);
	}

	void ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int api_version) {
		if (message_to_server_bound) {
			return;
		}

		if (handle != 0) {
			current_handle = handle;
		}
		// A replay can land before begin_session supplies an interface, and it always
		// does on reconnect. That is the normal order, not a problem, so this is verbose.
		if (current_handle == 0) {
			PLOGV.printf("Cannot bind AddNotifyMessageToServer yet, no interface");
			return;
		}

		bind_options.ApiVersion = api_version;

		message_to_server_notification_id = eos_anticheat::add_notify_message_to_server(
			current_handle, bind_options, nullptr, &on_message_to_server);
		if (message_to_server_notification_id == 0) {
			PLOGE.printf("Failed to bind AddNotifyMessageToServer");
			return;
		}

		message_to_server_bound = true;
		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer bound");
	}

	void clear_message_to_server_bound() {
		if (!message_to_server_bound) {
			return;
		}

		eos_anticheat::remove_notify_message_to_server(current_handle, message_to_server_notification_id);
		message_to_server_notification_id = 0;
		message_to_server_bound = false;
		// Drop the interface too. It is only meaningful while a session is live, and
		// holding it lets a late message target the session that just ended.
		current_handle = 0;
		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer unbound");
	}
}

void notify_message_to_server_handler::handle(std::shared_ptr<packet> packet) {
	auto notify_message = std::static_pointer_cast<notify_message_to_server_packet>(packet);
	if (notify_message->require_bind) {
		anticheat_notification::ensure_message_to_server_bound(
			anticheat_notification::current_handle, notify_message->options.ApiVersion);
		return;
	}

	if (anticheat_notification::current_handle == 0) {
		PLOGD.printf("Dropping server message, no AntiCheat session");
		return;
	}

	auto decoded = base64::decode_into<std::vector<char>>(notify_message->base64_message_data.c_str());
	EOS_AntiCheatClient_ReceiveMessageFromServerOptions options{};
	options.ApiVersion = notify_message->options.ApiVersion;
	options.Data = decoded.data();
	options.DataLengthBytes = decoded.size();
	eos_anticheat::receive_message_from_server(anticheat_notification::current_handle, options);
}