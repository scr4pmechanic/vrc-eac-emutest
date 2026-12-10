#include "client_packet_handler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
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
	constexpr auto HANDSHAKE_REPLY_TIMEOUT = std::chrono::milliseconds(1500);

	uint64_t random_u64() {
		std::random_device device;
		return (static_cast<uint64_t>(device()) << 32) ^ device();
	}

	// One id per process, so a relaunch is distinguishable from a reconnect.
	const uint64_t process_instance_id = [] {
		const auto value = random_u64()
			^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
		return value == 0 ? 1 : value;
	}();

	// Fresh per connection, so a captured handshake cannot be replayed.
	uint64_t process_nonce() {
		static std::atomic<uint64_t> counter = 0;
		const auto value = random_u64() ^ ++counter;
		return value == 0 ? 1 : value;
	}
}

client_packet_handler::client_packet_handler(std::weak_ptr<packet_sender> sender) : sender(std::move(sender)) {
}

void client_packet_handler::handle(std::shared_ptr<packet> packet) {
	const auto id = packet->get_id();
	if (id == HANDSHAKE_PACKET_ID) {
		handle_handshake(std::move(packet));
	} else if (id == NOTIFY_MESSAGE_TO_SERVER_PACKET_ID) {
		handle_notify_msg_to_server(std::move(packet));
	} else {
		PLOGW.printf("No handler for packet id %d", static_cast<int>(id));
	}
}

void client_packet_handler::on_connected() {
	const auto generation = connection_generation.fetch_add(1) + 1;
	handshake_answered.store(false);

	PLOGD.printf("Sending handshake packet to the server (generation %u)", generation);
	auto packet = std::make_shared<handshake_packet>();
	packet->timestamp = std::time(nullptr);
	packet->instance_id = process_instance_id;
	packet->generation = generation;
	packet->client_nonce = process_nonce();

	// The first connection has no secret; the reply carries one instead.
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

	if (!anticheat_session_ever_begun()) {
		return;
	}

	// Covers the reply being lost; the server decides whether the session survived.
	std::thread([generation] {
		std::this_thread::sleep_for(HANDSHAKE_REPLY_TIMEOUT);
		if (connection_generation.load() != generation || handshake_answered.load()) {
			return;
		}
		PLOGW.printf("No handshake reply for generation %u, recreating the session blind", generation);
		recreate_anticheat_session();
	}).detach();
}

void client_packet_handler::add_notify_message_to_server(notify_message_to_server_callback callback) {
	std::lock_guard lock(callbacks_mutex);

	// Keyed on the function, not client_data: the game re-registers per world switch with
	// a fresh client_data, and keying on that fires every entry.
	const auto existing = std::find_if(callbacks.begin(), callbacks.end(),
		[&callback](const notify_message_to_server_callback& current) {
			return current.notification_fn == callback.notification_fn;
		});

	if (existing != callbacks.end()) {
		*existing = std::move(callback);
		return;
	}

	callbacks.push_back(std::move(callback));
}

void client_packet_handler::replay_notify_message_to_server_bindings() {
	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		return;
	}

	std::vector<notify_message_to_server_callback> snapshot;
	{
		std::lock_guard lock(callbacks_mutex);
		snapshot = callbacks;
	}

	for (const auto& callback : snapshot) {
		auto packet = std::make_shared<notify_message_to_server_packet>();
		packet->require_bind = true;
		packet->options.ApiVersion = callback.options.ApiVersion;
		client->send_packet(packet);
	}

	PLOGD.printf("Replayed %d AntiCheat notify binding(s)", static_cast<int>(snapshot.size()));
}

void client_packet_handler::handle_handshake(std::shared_ptr<packet> packet) {
	const auto handshake = std::static_pointer_cast<handshake_packet>(packet);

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

	// The certificate is regenerated per process and never written down, so this is the
	// only description of the peer the client gets. It is stable for the life of the
	// server, so a change mid-run is a different peer, not a rotation.
	const auto known = instance->fingerprint();
	if (handshake->server_fingerprint.empty()) {
		PLOGW.printf("The server sent no certificate fingerprint");
	} else if (known.empty()) {
		instance->set_fingerprint(handshake->server_fingerprint);
		PLOGD.printf("Server certificate sha256=%s", handshake->server_fingerprint.c_str());
	} else if (known != handshake->server_fingerprint) {
		PLOGE.printf("Server certificate changed mid-run: was=%s now=%s",
			known.c_str(), handshake->server_fingerprint.c_str());
		// Adopt the new value, or every later reconnect compares against the stale one
		// and errors again.
		instance->set_fingerprint(handshake->server_fingerprint);
		instance->clear_secret();
	}

	const auto secret = instance->secret();
	if (secret.empty()) {
		// The reply carries the secret only when the client sent no proof, so the two
		// cases cannot be confused.
		if (handshake->server_proof.empty()) {
			PLOGE.printf("The server did not send a session secret");
		} else {
			instance->set_secret(handshake->server_proof);
			PLOGI.printf("Received the session secret from the server");
		}
	} else if (!crypto::constant_time_equals(
		crypto::proof_hex(secret, crypto::server_proof_message(handshake->client_nonce, handshake->instance_id)),
		handshake->server_proof)) {
		PLOGE.printf("Server proof mismatch, the peer is not the expected server");
		instance->clear_secret();
	}

	if (!anticheat_session_ever_begun()) {
		PLOGD.printf("Session successfully created: timestamp=%lld", handshake->timestamp);
		return;
	}

	if (handshake->session_alive != 0) {
		// The server held the platform and session across the drop; only the transport
		// binding was lost.
		PLOGI.printf("AntiCheat session survived the reconnect, re-arming the transport");
		replay_notify_message_to_server_bindings();
		return;
	}

	PLOGW.printf("AntiCheat session did not survive the reconnect, recreating it");
	recreate_anticheat_session();
}

void client_packet_handler::handle_notify_msg_to_server(std::shared_ptr<packet> packet) {
	auto notify_message = std::static_pointer_cast<notify_message_to_server_packet>(packet);
	if (notify_message->base64_message_data == nullptr) {
		PLOGE.printf("Empty notify-message packet");
		return;
	}

	if (notify_message->message_data_size < 0) {
		PLOGE.printf("Notify-message packet declares a negative size: %d", notify_message->message_data_size);
		return;
	}

	auto decoded = base64::decode_into<std::vector<char>>(notify_message->base64_message_data.c_str());
	if (decoded.size() != static_cast<size_t>(notify_message->message_data_size)) {
		PLOGE.printf("Decoded message size does not match message data size: %zu != %d",
			decoded.size(), notify_message->message_data_size);
		return;
	}

	std::vector<notify_message_to_server_callback> snapshot;
	{
		std::lock_guard lock(callbacks_mutex);
		snapshot = callbacks;
	}

	for (auto& callback : snapshot) {
		EOS_AntiCheatClient_OnMessageToServerCallbackInfo info{};
		info.ClientData = callback.client_data;
		info.MessageData = decoded.data();
		info.MessageDataSizeBytes = notify_message->message_data_size;
		callback.notification_fn(&info);
	}
}

void client_packet_handler::send_packet(std::shared_ptr<packet> packet) {
	if (std::shared_ptr<packet_sender> ptr = sender.lock()) {
		ptr->send_packet(std::move(packet));
	}
}

void client_packet_handler::remove_notify_message_to_server(const EOS_NotificationId id) {
	std::lock_guard lock(callbacks_mutex);

	const auto removed = std::erase_if(callbacks,
		[id](const notify_message_to_server_callback& current) { return current.id == id; });

	if (removed == 0) {
		PLOGD.printf("RemoveNotifyMessageToServer: no registration for id=%llu",
			static_cast<unsigned long long>(id));
	}
}