#include "client_packet_handler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <random>
#include <thread>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/crypto/sha256.h"
#include "common/protocol/packet_id.h"
#include "common/protocol/packets/handshake_packet.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"
#include "win/emulator_client.h"
#include "win/eos_impl/eos_anticheat_impl.h"
#include "win/eos_impl/eos_general_impl.h"
#include "win/eos_impl/eos_platform_impl.h"
#include "win/sock/packet_sender.h"

namespace {
	// How long to wait for the server's verdict before assuming the worst. It answers
	// from the same thread that handles the handshake, so this only covers a lost frame.
	constexpr auto HANDSHAKE_REPLY_TIMEOUT = std::chrono::milliseconds(1500);

	// One id per process. A relaunch gets a new one, which is how the server tells it
	// apart from a reconnect of the same process.
	uint64_t process_instance_id() {
		static const uint64_t id = [] {
			std::random_device device;
			uint64_t value = (static_cast<uint64_t>(device()) << 32) ^ device();
			value ^= static_cast<uint64_t>(
				std::chrono::steady_clock::now().time_since_epoch().count());
			return value == 0 ? 1 : value;
		}();
		return id;
	}

	// Fresh per connection, so a captured handshake cannot be replayed.
	uint64_t process_nonce() {
		static std::atomic<uint64_t> counter = 0;
		std::random_device device;
		const uint64_t value = (static_cast<uint64_t>(device()) << 32) ^ device() ^ ++counter;
		return value == 0 ? 1 : value;
	}

	// The proof message and its encoding live in common/crypto, so the two halves cannot
	// drift into different byte orders.
}

client_packet_handler::client_packet_handler(std::weak_ptr<packet_sender> sender) : sender(std::move(sender)) {
	registry.register_handler(HANDSHAKE_PACKET_ID, std::bind(&client_packet_handler::handle_handshake, this, std::placeholders::_1));
	registry.register_handler(NOTIFY_MESSAGE_TO_SERVER_PACKET_ID, std::bind(&client_packet_handler::handle_notify_msg_to_server, this, std::placeholders::_1));
}

void client_packet_handler::on_connected() {
	const auto generation = connection_generation.fetch_add(1) + 1;
	handshake_answered.store(false);

	PLOGD.printf("Sending handshake packet to the server (generation %u)", generation);
	auto packet = std::make_shared<handshake_packet>();
	packet->timestamp = std::time(nullptr);
	packet->instance_id = process_instance_id();
	packet->generation = generation;
	packet->client_nonce = process_nonce();

	// Prove possession of the secret once one has been issued. The first connection has
	// none, so the reply carries it instead. The TLS certificate already stops an
	// impostor, but this keeps the transport authenticated even over plaintext.
	if (const auto* instance = emulator_client::get_instance(); instance != nullptr) {
		const auto secret = instance->secret();
		if (!secret.empty()) {
			packet->client_proof = crypto::proof_hex(secret,
				crypto::proof_message(packet->client_nonce, packet->instance_id));
		}
	}

	send_packet(packet);

	replay_eos_initialize_if_needed();
	replay_platform_create_if_needed();

	// Nothing to restore before the game has ever asked for a session.
	if (!anticheat_session_ever_begun()) {
		return;
	}

	// The server decides whether the session survived the blip; this only covers its
	// answer being lost. Without it a dropped handshake reply would leave the transport
	// unarmed for the rest of the run.
	std::thread([generation]() {
		std::this_thread::sleep_for(HANDSHAKE_REPLY_TIMEOUT);
		if (connection_generation.load() != generation || handshake_answered.load()) {
			return;
		}
		PLOGW.printf("No handshake reply for generation %u, recreating the session blind", generation);
		recreate_anticheat_session();
	}).detach();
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

	const auto current_generation = connection_generation.load();
	if (handshake->generation != current_generation) {
		PLOGD.printf("Ignoring handshake reply for generation %u (current %u)",
			handshake->generation, current_generation);
		return;
	}

	handshake_answered.store(true);

	auto* instance = emulator_client::get_instance();
	if (instance == nullptr) {
		return;
	}

	const auto secret = instance->secret();
	if (secret.empty()) {
		// Nothing to verify against, so the reply carries the secret rather than a proof
		// over it. The server only does this when the client sent no proof, so the two
		// cases cannot be confused.
		if (handshake->server_proof.empty()) {
			PLOGE.printf("The server did not send a session secret");
		} else {
			instance->set_secret(handshake->server_proof);
			PLOGI.printf("Received the session secret from the server");
		}
	} else {
		const auto expected = crypto::proof_hex(secret,
			crypto::server_proof_message(handshake->client_nonce, handshake->instance_id));

		if (!crypto::constant_time_equals(expected, handshake->server_proof)) {
			// The server rotated, or this is not the server we talked to. Drop the stale
			// copy so the next reconnect asks for a fresh one instead of failing forever.
			PLOGE.printf("Server proof mismatch, the peer is not the expected server");
			instance->clear_secret();
		}
	}

	if (!anticheat_session_ever_begun()) {
		PLOGD.printf("Session successfully created: timestamp=%lld", handshake->timestamp);
		return;
	}

	if (handshake->session_alive != 0) {
		// The server held the platform and the session across the drop. Only the
		// transport binding was lost, so re-arm it and leave the challenge state alone -
		// an End/Begin here would restart the challenge for nothing.
		PLOGI.printf("AntiCheat session survived the reconnect, re-arming the transport");
		replay_notify_message_to_server_bindings();
		return;
	}

	PLOGW.printf("AntiCheat session did not survive the reconnect, recreating it");
	recreate_anticheat_session();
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

void client_packet_handler::remove_notify_message_to_server(EOS_NotificationId id) {
	std::lock_guard lock(notify_message_to_server_callbacks_mutex);

	// Keyed by id. Clearing the whole list here dropped every other registration, so the
	// game removing one notification silently ended all server-to-client routing.
	const auto removed = std::erase_if(
		notify_message_to_server_callbacks,
		[id](const notify_message_to_server_callback& current) { return current.id == id; });

	if (removed == 0) {
		PLOGD.printf("RemoveNotifyMessageToServer: no registration for id=%llu",
			static_cast<unsigned long long>(id));
	}
}