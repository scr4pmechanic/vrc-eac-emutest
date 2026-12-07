#pragma once

#include <common/protocol/packet.h>

#include <chrono>
#include <cstdint>

class websocket_server {
public:
	static void launch(int port);
	static void run_server(int port);

	// Stops the listener and drops every queued packet. Dummy_WinMain never returns, so
	// nothing else releases the port.
	static void shutdown();

	static void send_packet(const std::shared_ptr<packet>& packet);

	static bool has_connection();

	// Bumped per accepted connection, so a handler can tell a client replay from a
	// genuine new session request.
	static uint32_t connection_generation();

	// Restarts the pacing floor and the liveness clock on every session boundary.
	static void note_session_boundary();

	// Bounded: the caller is the game's main thread and must not park forever.
	static bool wait_for_connection(std::chrono::seconds timeout);

	static void tick();
	static void performSend();
	static void performReceive();
	static void watch_anticheat_liveness();

	// Drops every live channel. Used to reject a client without the shared secret.
	static void close_current();
};