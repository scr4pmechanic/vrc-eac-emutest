#include "notify_message_to_server_handler.h"

#include <plog/Log.h>

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"
#include "base64.hpp"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"

namespace {
	// Reached only from the tick thread, so plain state is enough.
	EOS_HAntiCheatClient bound_handle = 0;
	EOS_NotificationId bound_notification = 0;
}

void notify_message_to_server_callback(const EOS_AntiCheatClient_OnMessageToServerCallbackInfo* data) {
	std::vector<char> message_bytes;
	for (int i = 0; i < data->MessageDataSizeBytes; i++) {
		message_bytes.push_back(static_cast<const char*>(data->MessageData)[i]);
	}
	auto message_base64 = base64::encode_into<std::string>(message_bytes.begin(), message_bytes.end());

	auto packet = std::make_shared<notify_message_to_server_packet>();
	packet->require_bind = false;
	packet->base64_message_data = nullable_string(message_base64);
	packet->message_data_size = data->MessageDataSizeBytes;
	websocket_server::send_packet(packet);
}

void anticheat_notification::ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int32_t api_version) {
	// EndSession does not unregister notifications. Binding again without removing the
	// previous registration adds another copy of the same callback, so every anticheat
	// message gets forwarded once more per world switch and the outbound stream
	// multiplies. Unbind first so there is always exactly one.
	if (bound_notification != 0) {
		eos_anticheat::remove_notify_message_to_server(bound_handle, bound_notification);
		bound_notification = 0;
		bound_handle = 0;
	}

	EOS_AntiCheatClient_AddNotifyMessageToServerOptions options{};
	options.ApiVersion = api_version;

	bound_handle = handle;
	bound_notification = eos_anticheat::add_notify_message_to_server(
		handle, options, nullptr, &notify_message_to_server_callback);

	if (bound_notification == 0) {
		PLOGE.printf("Failed to bind AntiCheatClient_AddNotifyMessageToServer");
		return;
	}

	PLOGI.printf("AntiCheatClient_AddNotifyMessageToServer bound");
}

void anticheat_notification::clear_message_to_server_bound() {
	if (bound_notification == 0) {
		return;
	}

	eos_anticheat::remove_notify_message_to_server(bound_handle, bound_notification);
	bound_notification = 0;
	bound_handle = 0;
}

void notify_message_to_server_handler::handle(std::shared_ptr<packet> packet) {
	auto notify_message_to_server = std::static_pointer_cast<notify_message_to_server_packet>(packet);

	auto anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface == NULL) {
		PLOGF.printf("Could not retrieve anticheat client interface");
		return;
	}

	anticheat_notification::ensure_message_to_server_bound(anticheat_interface, notify_message_to_server->options.ApiVersion);
}