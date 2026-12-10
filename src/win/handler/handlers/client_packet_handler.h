#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "../packet_handler.h"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packet.h"
#include "win/sock/packet_sender.h"

struct notify_message_to_server_callback {
	EOS_NotificationId id = 0;
	EOS_AntiCheatClient_AddNotifyMessageToServerOptions options{};
	void* client_data = nullptr;
	EOS_AntiCheatClient_OnMessageToServerCallback notification_fn = nullptr;
};

class client_packet_handler : public packet_handler {
	std::weak_ptr<packet_sender> sender;

	static inline std::mutex callbacks_mutex;
	static inline std::vector<notify_message_to_server_callback> callbacks;

	// Bumped per connection; a reply carries the generation it answers.
	static inline std::atomic<uint32_t> connection_generation = 0;
	static inline std::atomic<bool> handshake_answered = false;

public:
	client_packet_handler(std::weak_ptr<packet_sender> sender);

	void on_connected() override;

	// Two ids only, so a switch beats a map lookup.
	void handle(std::shared_ptr<packet> packet) override;

	static void add_notify_message_to_server(notify_message_to_server_callback callback);
	static void replay_notify_message_to_server_bindings();
	static void remove_notify_message_to_server(EOS_NotificationId id);

private:
	void handle_handshake(std::shared_ptr<packet> packet);
	void handle_notify_msg_to_server(std::shared_ptr<packet> packet);
	void send_packet(std::shared_ptr<packet> packet);

	// Copies `callbacks` under `callbacks_mutex` and releases it before the caller invokes
	// anything from the snapshot -- a registered callback can itself re-enter and register
	// or remove a binding, and holding the lock across that would self-deadlock.
	static std::vector<notify_message_to_server_callback> snapshot_callbacks();
};