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
	std::atomic<bool> worker_started = false;

	// The address pair, so a failed TLS attempt can be retried in plaintext.
	std::string tls_address;
	std::string plain_address;
	std::atomic<bool> tls = false;
	std::atomic<bool> stopped = false;

	// False when the install refuses plaintext, so a dead TLS path is reported rather
	// than silently downgraded. Mirrors the tls request.
	bool allow_plaintext = true;

	void handle_receive(std::string const& msg);

	void worker_loop();

	void open_address(std::string const& url);

	void watch_tls_handshake();

	// Reopens on plaintext without touching the worker. stop() joins the IO loop and
	// sets worker_stopping, which would leave nothing to dispatch incoming packets.
	void retry_plain();

public:
	// use_tls decides both the scheme and whether a fallback is still permitted.
	void run(std::string const& server_address, int port, bool use_tls);

	void stop();

	void set_packet_handler(std::shared_ptr<packet_handler> handler);

	hv::WebSocketClient& getWebsocketClient();

	// Forwarders so packet_sender does not reach through the wrapper. Binary is the
	// default because every anticheat packet goes out as one; libhv returns the byte
	// count, and a non-positive result is a dead channel.
	//
	// The opcode is ws_opcode, not int: it is a scoped enum on libhv's side and an int
	// will not implicitly convert.
	int send(const char* data, int size, ws_opcode opcode = WS_OPCODE_BINARY) {
		return client.send(data, size, opcode);
	}

	// libhv has no std::string overload of send, so this one unwraps to pointer and
	// length rather than forwarding the object.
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