#pragma once

#include <common/protocol/packet.h>

#include <cstdint>
#include <future>

class websocket_server {
	static void run_server(int port);

public:
	static void launch(int port);

	static void send_packet(const std::shared_ptr<packet>& packet);

	static bool has_connection();

	// Bumped on every accepted connection. Handlers use it to tell a client replay
	// after a transport drop from the game genuinely asking for a new session.
	static uint32_t connection_generation();

	static void wait_for_connection();

	static void tick();

private:
	static void performSend();

	static void performReceive();

	static void watch_anticheat_liveness();
};