#include "client_packet_handler.h"

#include <algorithm>
#include <cstddef>
#include <memory>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/protocol/packet_id.h"
#include "common/protocol/packets/handshake_packet.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"
#include "win/emulator_client.h"
#include "win/eos_impl/eos_anticheat_impl.h"
#include "win/eos_impl/eos_general_impl.h"
#include "win/eos_impl/eos_platform_impl.h"
#include "win/sock/packet_sender.h"

client_packet_handler::client_packet_handler(std::weak_ptr<packet_sender> sender) : sender(std::move(sender)) {
	registry.register_handler(HANDSHAKE_PACKET_ID, std::bind(&client_packet_handler::handle_handshake, this, std::placeholders::_1));
	registry.register_handler(NOTIFY_MESSAGE_TO_SERVER_PACKET_ID, std::bind(&client_packet_handler::handle_notify_msg_to_server, this, std::placeholders::_1));
}

void client_packet_handler::on_connected() {
	PLOGI.printf("Sending handshake packet to the server");
	auto packet = std::make_shared<handshake_packet>();
	packet->timestamp = std::time(nullptr);
	send_packet(packet);
	replay_eos_initialize_if_needed();
	replay_platform_create_if_needed();
	recreate_anticheat_session_if_needed();
}

handler_registry& client_packet_handler::get_handler_registry() {
	return registry;
}

void client_packet_handler::add_notify_message_to_server(notify_message_to_server_callback callback) {
	std::lock_guard lock(notify_message_to_server_callbacks_mutex);

	// The game re-registers this on every world switch with a fresh client_data, so
	// keying on client_data lets the list grow once per world and every entry fires the
	// same handler. Key on the function and overwrite instead, so the list stays at one
	// entry per callback regardless of how many worlds are visited.
	const auto existing = std::find_if(
		notify_message_to_server_callbacks.begin(),
		notify_message_to_server_callbacks.end(),
		[&callback](const notify_message_to_server_callback& current) {
			return current.notification_fn == callback.notification_fn;
		});

	if (existing != notify_message_to_server_callbacks.end()) {
		*existing = std::move(callback);
		return;
	}

	notify_message_to_server_callbacks.push_back(std::move(callback));
}

void client_packet_handler::replay_notify_message_to_server_bindings() {
	std::vector<notify_message_to_server_callback> callbacks;
	{
		std::lock_guard lock(notify_message_to_server_callbacks_mutex);
		callbacks = notify_message_to_server_callbacks;
	}

	if (callbacks.empty()) {
		return;
	}

	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		return;
	}

	for (const auto& callback : callbacks) {
		auto packet = std::make_shared<notify_message_to_server_packet>();
		packet->require_bind = true;
		packet->options.ApiVersion = callback.options.ApiVersion;
		client->send_packet(packet);
	}

	PLOGD.printf("Replayed %d AntiCheat notify binding(s)", static_cast<int>(callbacks.size()));
}

void client_packet_handler::handle_handshake(std::shared_ptr<packet> packet) {
	const auto handshake = std::static_pointer_cast<handshake_packet>(packet);
	if (handshake == nullptr) {
		return;
	}
	PLOGD.printf("Session successfully created: timestamp=%lld", handshake->timestamp);
}

void client_packet_handler::handle_notify_msg_to_server(std::shared_ptr<packet> packet) {
	auto notify_message_to_server = std::static_pointer_cast<notify_message_to_server_packet>(packet);
	if (notify_message_to_server == nullptr || notify_message_to_server->base64_message_data == nullptr) {
		PLOGE.printf("Empty notify-message packet");
		return;
	}

	auto decoded = base64::decode_into<std::vector<char>>(notify_message_to_server->base64_message_data.c_str());
	if (decoded.size() != static_cast<size_t>(notify_message_to_server->message_data_size)) {
		PLOGE.printf("Decoded message size does not match message data size: %zu != %d",
			decoded.size(), notify_message_to_server->message_data_size);
		return;
	}

	std::vector<notify_message_to_server_callback> callbacks;
	{
		std::lock_guard lock(notify_message_to_server_callbacks_mutex);
		callbacks = notify_message_to_server_callbacks;
	}

	for (auto& callback : callbacks) {
		EOS_AntiCheatClient_OnMessageToServerCallbackInfo info{};
		info.ClientData = callback.client_data;
		info.MessageData = decoded.data();
		info.MessageDataSizeBytes = notify_message_to_server->message_data_size;
		callback.notification_fn(&info);
	}
}

void client_packet_handler::send_packet(std::shared_ptr<packet> packet) {
	if (std::shared_ptr<packet_sender> ptr = sender.lock()) {
		ptr->send_packet(std::move(packet));
	}
}

void client_packet_handler::remove_notify_message_to_server() {
	std::lock_guard lock(notify_message_to_server_callbacks_mutex);
	notify_message_to_server_callbacks.clear();
}