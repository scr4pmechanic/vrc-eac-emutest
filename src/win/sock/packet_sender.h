#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

#include "common/protocol/packet.h"
#include "hv/WebSocketClient.h"
#include "websocket_client.h"

class packet_sender {
	websocket_client& client;
	std::mutex send_mutex;
	std::condition_variable cv;
	std::vector<std::shared_ptr<packet>> queued_packet;

	size_t dropped_packets = 0;

	void run_loopback();

public:
	packet_sender(websocket_client& client);

	void start();

	void send_packet(std::shared_ptr<packet> packet);
};