#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "../handler/packet_handler.h"
#include "common/protocol/packet.h"
#include "hv/WebSocketClient.h"
#include "hv/wsdef.h"

class websocket_client {
	hv::WebSocketClient client;
	std::shared_ptr<packet_handler> handler;

	// Live sockets, not a bool: libhv can have a new connection open before the old one's
	// close is delivered, and a stale close must not mark the transport down.
	std::atomic<int> live_connections = 0;

	// Handlers call into the game and the real SDK, which blocks; run on libhv's IO thread
	// they stalled the pong reply. One ordered worker keeps the IO thread free.
	std::deque<std::shared_ptr<packet>> pending_handlers;
	std::mutex queue_mutex;
	std::condition_variable queue_cv;
	std::atomic<bool> worker_stopping = false;
	std::atomic<bool> worker_started = false;

	std::string tls_address;
	std::string plain_address;
	std::atomic<bool> tls = false;
	std::atomic<bool> stopped = false;

	// Whether a failed TLS attempt may reopen in plaintext. Only true when the probe could
	// not tell the two apart.
	bool allow_plaintext = false;

	void handle_receive(std::string const& msg);
	void worker_loop();
	void open_address(std::string const& url);
	void watch_tls_handshake();

	// Reopens on plaintext without touching the worker; stop() joins the IO loop.
	void retry_plain();

public:
	// use_tls picks the scheme. plaintext_ok only matters when use_tls is set and decides
	// whether a timeout falls back.
	void run(std::string const& server_address, int port, bool use_tls, bool plaintext_ok);
	void stop();

	void set_packet_handler(std::shared_ptr<packet_handler> handler);

	hv::WebSocketClient& getWebsocketClient();

	// The opcode is ws_opcode, not int: it is a scoped enum on libhv's side.
	int send(const char* data, int size, ws_opcode opcode = WS_OPCODE_BINARY) {
		return client.send(data, size, opcode);
	}

	// libhv has no std::string overload of send.
	int send(const std::string& message, ws_opcode opcode = WS_OPCODE_BINARY) {
		return client.send(message.data(), static_cast<int>(message.size()), opcode);
	}

	bool is_tls() const {
		return tls.load();
	}

	bool is_connected() const {
		return live_connections.load() > 0;
	}
};