#pragma once

#include <common/protocol/packet.h>

#include <cstdint>
#include <future>

class websocket_server {
public:
	static void launch(int port);

	static void run_server(int port);

	static void send_packet(const std::shared_ptr<packet>& packet);

	static bool has_connection();

	// Bumped on every accepted connection. Handlers use it to tell a client replay
	// after a transport drop from the game genuinely asking for a new session.
	static uint32_t connection_generation();

	// Restarts the pacing floor and the liveness clock. Called on every session
	// boundary: the idle interval before a begin/end belongs to the previous
	// session, not the one starting now.
	static void note_session_boundary();

	static void wait_for_connection();

	static void tick();

	static void performSend();

	static void performReceive();

	static void watch_anticheat_liveness();
};