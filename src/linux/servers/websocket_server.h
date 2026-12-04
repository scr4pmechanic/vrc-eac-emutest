#pragma once

#include <common/protocol/packet.h>

#include <chrono>
#include <cstdint>
#include <future>

class websocket_server {
public:
	static void launch(int port);

	static void run_server(int port);

	// Stops the listener and drops every queued packet. Dummy_WinMain never returns, so
	// nothing else releases the port: without this the console close left the game
	// running with 7777 still bound and a relaunch failed until a restart.
	static void shutdown();

	static void send_packet(const std::shared_ptr<packet>& packet);

	static bool has_connection();

	// Bumped on every accepted connection. Handlers use it to tell a client replay
	// after a transport drop from the game genuinely asking for a new session.
	static uint32_t connection_generation();

	// Restarts the pacing floor and the liveness clock. Called on every session
	// boundary: the idle interval before a begin/end belongs to the previous
	// session, not the one starting now.
	static void note_session_boundary();

	// Bounded on purpose. The caller is the game's main thread and must not be parked
	// forever when the port is still held by a previous instance. False on timeout.
	static bool wait_for_connection(std::chrono::seconds timeout);

	static void tick();

	static void performSend();

	static void performReceive();

	static void watch_anticheat_liveness();

	// Drops every live channel. Used by the handshake handler to reject a client that
	// could not prove possession of the shared secret.
	static void close_current();
};