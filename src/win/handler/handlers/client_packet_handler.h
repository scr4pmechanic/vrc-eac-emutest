#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "../handler_registry.h"
#include "../packet_handler.h"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packet.h"
#include "win/sock/packet_sender.h"

struct notify_message_to_server_callback {
	EOS_NotificationId id = 0;
	EOS_AntiCheatClient_AddNotifyMessageToServerOptions options;
	void* client_data;
	EOS_AntiCheatClient_OnMessageToServerCallback notification_fn;
};

class client_packet_handler : public packet_handler {
	std::weak_ptr<packet_sender> sender;
	handler_registry registry;

	static inline std::mutex notify_message_to_server_callbacks_mutex;
	static inline std::vector<notify_message_to_server_callback> notify_message_to_server_callbacks;

	// Bumped per connection. A handshake reply carries the generation it answers, so a
	// late reply for a dead connection cannot act on the live one.
	static inline std::atomic<uint32_t> connection_generation = 0;
	static inline std::atomic<bool> handshake_answered = false;

public:
	client_packet_handler(std::weak_ptr<packet_sender> sender);

	void on_connected() override;

	handler_registry& get_handler_registry() override;

	static void add_notify_message_to_server(notify_message_to_server_callback callback);

	static void replay_notify_message_to_server_bindings();

	static void remove_notify_message_to_server(EOS_NotificationId id);

private:
	void handle_handshake(std::shared_ptr<packet> packet);

	void handle_notify_msg_to_server(std::shared_ptr<packet> packet);

	void send_packet(std::shared_ptr<packet> packet);
};