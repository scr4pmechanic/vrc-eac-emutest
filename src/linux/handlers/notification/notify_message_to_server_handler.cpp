#include "notify_message_to_server_handler.h"

#include <mutex>
#include <string>
#include <vector>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../servers/websocket_server.h"

namespace anticheat_notification {
	namespace {
		// Guards everything below. Never held across an EOS call: the SDK can invoke
		// the message callback synchronously from inside one, and that callback takes
		// this same lock.
		std::mutex state_mutex;

		EOS_HAntiCheatClient current_handle = 0;
		EOS_NotificationId message_to_server_notification_id = 0;
		EOS_AntiCheatClient_AddNotifyMessageToServerOptions bind_options{};

		// Two bind packets are replayed per reconnect and begin_session also binds, so
		// this has to be idempotent here rather than at either call site. Otherwise each
		// reconnect stacks another subscription and every server message arrives N times.
		bool message_to_server_bound = false;

		// Single-flight so two threads cannot both pass the bound check and double bind.
		bool binding_in_progress = false;
	}

	EOS_DECLARE_FUNC(void) on_message_to_server(const EOS_AntiCheatClient_OnMessageToServerCallbackInfo* data) {
		if (data == nullptr || data->MessageData == nullptr) {
			PLOGW.printf("Empty message-to-server callback");
			return;
		}

		int api_version;
		{
			std::lock_guard lock(state_mutex);
			api_version = bind_options.ApiVersion;
		}

		const auto* bytes = static_cast<const char*>(data->MessageData);

		auto packet = std::make_shared<notify_message_to_server_packet>();
		packet->options.ApiVersion = api_version;
		packet->base64_message_data = nullable_string(
			base64::encode_into<std::string>(bytes, bytes + data->MessageDataSizeBytes));
		packet->message_data_size = static_cast<int>(data->MessageDataSizeBytes);
		websocket_server::send_packet(packet);
	}

	void ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int api_version) {
		EOS_HAntiCheatClient target = 0;
		{
			std::lock_guard lock(state_mutex);

			if (message_to_server_bound || binding_in_progress) {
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

			target = current_handle;
			bind_options.ApiVersion = api_version;
			binding_in_progress = true;
		}

		const auto notification_id = eos_anticheat::add_notify_message_to_server(
			target, bind_options, nullptr, &on_message_to_server);

		{
			std::lock_guard lock(state_mutex);
			binding_in_progress = false;

			if (notification_id == 0) {
				PLOGE.printf("Failed to bind AddNotifyMessageToServer");
				return;
			}

			message_to_server_notification_id = notification_id;
			message_to_server_bound = true;
		}

		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer bound");
	}

	void clear_message_to_server_bound() {
		EOS_HAntiCheatClient handle;
		EOS_NotificationId notification_id;
		{
			std::lock_guard lock(state_mutex);
			if (!message_to_server_bound) {
				return;
			}

			handle = current_handle;
			notification_id = message_to_server_notification_id;

			message_to_server_notification_id = 0;
			message_to_server_bound = false;
			// Drop the interface too. It is only meaningful while a session is live, and
			// holding it lets a late message target the session that just ended.
			current_handle = 0;
		}

		eos_anticheat::remove_notify_message_to_server(handle, notification_id);
		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer unbound");
	}
}

void notify_message_to_server_handler::handle(std::shared_ptr<packet> packet) {
	auto notify_message = std::static_pointer_cast<notify_message_to_server_packet>(packet);
	if (notify_message == nullptr) {
		PLOGE.printf("Null notify-message packet");
		return;
	}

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