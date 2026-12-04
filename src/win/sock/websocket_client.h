#pragma once

#include <hv/WebSocketClient.h>

#include <atomic>
#include <memory>

#include "../handler/packet_handler.h"

class websocket_client {
	hv::WebSocketClient client;

	std::shared_ptr<packet_handler> handler;

	std::atomic<bool> connected = false;

	// Live sockets, not a bool. libhv can have a new connection open before the old
	// one's close event is delivered, and a stale close must not mark the transport
	// down while a working channel exists.
	std::atomic<int> live_connections = 0;

	void handle_receive(std::string const& msg);

public:
	void run(std::string const& server_address, int port);

	void set_packet_handler(std::shared_ptr<packet_handler> handler);

	hv::WebSocketClient& getWebsocketClient();

	bool is_connected() const {
		return connected.load();
	}

	int send(const char* data, int size, ws_opcode opcode = WS_OPCODE_BINARY) {
		return client.send(data, size, opcode);
	}
};