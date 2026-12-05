#pragma once

#include <hv/WebSocketClient.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "../handler/packet_handler.h"

class websocket_client {
	hv::WebSocketClient client;

	std::shared_ptr<packet_handler> handler;

	// Live sockets, not a bool. libhv can have a new connection open before the old
	// one's close event is delivered, and a stale close must not mark the transport
	// down while a working channel exists.
	//
	// Balanced with a CAS rather than a blind decrement: a close for a socket that never
	// opened (a refused reconnect attempt) would otherwise drive this negative, and the
	// clamp that followed fabricated a session loss on every retry of a dead server.
	std::atomic<int> live_connections = 0;

	// Handlers call into the game and, through it, the real EOS SDK, which blocks. Run
	// on libhv's IO thread they stalled the pong reply, and libhv killed the socket
	// under the exact stutter the session was trying to survive. One ordered worker
	// keeps the IO thread free; the queue preserves anticheat sequencing.
	std::deque<std::shared_ptr<packet>> pending_handlers;
	std::mutex queue_mutex;
	std::condition_variable queue_cv;
	std::atomic<bool> worker_stopping = false;
	bool worker_started = false;

	// The address pair, so a failed TLS attempt can be retried in plaintext.
	std::string tls_address;
	std::string plain_address;
	std::atomic<bool> tls = false;
	std::atomic<bool> stopped = false;

	void handle_receive(std::string const& msg);

	void worker_loop();

	void open_address(const std::string& url);

	void watch_tls_handshake();

public:
	void run(std::string const& server_address, int port, bool use_tls);

	void stop();

	void set_packet_handler(std::shared_ptr<packet_handler> handler);

	hv::WebSocketClient& getWebsocketClient();

	bool is_tls() const {
		return tls.load();
	}

	bool is_connected() const {
		return live_connections.load() > 0;
	}

	int send(const char* data, int size, ws_opcode opcode = WS_OPCODE_BINARY) {
		return client.send(data, size, opcode);
	}
};