#include "websocket_server.h"

#include <common/constants.h>
#include <common/protocol/packet_codec.h>
#include <common/protocol/packets/notify_message_to_server_packet.h>
#include <hv/WebSocketServer.h>
#include <plog/Log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../handlers/handler_registry.h"
#include "hv/WebSocketChannel.h"

std::shared_ptr<hv::WebSocketServer> server;
std::vector<WebSocketChannelPtr> channels;
std::mutex channels_mutex, send_mutex, receive_mutex;
std::condition_variable connection_cv;
std::mutex connection_mutex;
std::atomic<bool> has_active_connection = false;
std::vector<std::shared_ptr<packet> > send_queued_packets, receive_queued_packets;

namespace {
	// VRChat raised the accepted anticheat heartbeat floor from ~167 ms (6 Hz) to
	// 250 ms (4 Hz). Messages arriving faster than the floor are read as an
	// out-of-cadence client and dropped with "unusual client behavior", so
	// outbound anticheat messages are held until the window opens. No other
	// packet class is delayed.
	constexpr auto ANTICHEAT_MIN_INTERVAL = std::chrono::milliseconds(250);

	// Safety net only: keeps a duplicated stream from making load time climb without
	// bound. Stale heartbeats are worth less than prompt ones, so the oldest are
	// dropped once the backlog exceeds this.
	constexpr size_t MAX_DEFERRED_ANTICHEAT = 8;

	std::chrono::steady_clock::time_point last_anticheat_send;
	bool has_sent_anticheat = false;

	// Pacing is constant-state, so logging it per message buries everything else.
	// One line when a burst starts, one when it drains, and a count for the drops.
	bool in_defer_burst = false;
	size_t burst_deferred = 0;

	void reset_pacing_state() {
		has_sent_anticheat = false;
		in_defer_burst = false;
		burst_deferred = 0;
	}
}

void websocket_server::run_server(int port) {
	hv::WebSocketService service;
	service.onopen = [&](const WebSocketChannelPtr& channel, const HttpRequestPtr& req) {
		PLOGD.printf("A connection established");
		{
			std::lock_guard lock(channels_mutex);
			channels.push_back(channel);
		}

		has_active_connection = true;
		connection_cv.notify_all();
	};
	service.onclose = [&](const WebSocketChannelPtr& channel) {
		std::lock_guard channels_lock(channels_mutex);
		channels.erase(std::remove_if(channels.begin(), channels.end(), [&](const WebSocketChannelPtr& current) {
			return current == channel;
		}), channels.end());
		if (!channels.empty()) {
			return;
		}

		has_active_connection = false;
		{
			std::lock_guard send_lock(send_mutex);
			send_queued_packets.clear();
			reset_pacing_state();
		}
		{
			std::lock_guard receive_lock(receive_mutex);
			receive_queued_packets.clear();
		}
		PLOGW.printf("Connection closed. Waiting for the next client...");
	};
	service.onmessage = [](const WebSocketChannelPtr& channel, const std::string& msg) {
		std::lock_guard lock(receive_mutex);
		read_stream stream(msg.data(), msg.size());
		auto packet = packet_codec::decode(stream);
		if (packet) {
			receive_queued_packets.push_back(packet);
		} else {
			PLOGF.printf("Invalid packet retrieved");
		}
		stream.close();
	};

	server = std::make_shared<hv::WebSocketServer>(&service);
	server->setHost();
	server->setPort(port);
	server->setThreadNum(4);
	server->run();
}

void websocket_server::launch(int port) {
	PLOGI.printf("Starting server on %d", port);
	std::thread([port]() {
		run_server(port);
	}).detach();

	PLOGI.printf("Waiting for a connection...");
	wait_for_connection();
}

void websocket_server::send_packet(const std::shared_ptr<packet>& packet) {
	std::lock_guard lock(send_mutex);
	send_queued_packets.push_back(packet);
}

bool websocket_server::has_connection() {
	return has_active_connection.load();
}

void websocket_server::wait_for_connection() {
	if (has_connection()) {
		return;
	}

	std::unique_lock lock(connection_mutex);
	connection_cv.wait(lock, []() {
		return has_active_connection.load();
	});
}

void websocket_server::tick() {
	performReceive();
	performSend();
}

void websocket_server::performSend() {
	std::vector<WebSocketChannelPtr> channels_snapshot;
	{
		std::lock_guard channels_lock(channels_mutex);
		channels_snapshot = channels;
	}

	std::lock_guard send_lock(send_mutex);

	const auto now = std::chrono::steady_clock::now();
	std::vector<std::shared_ptr<packet> > deferred_packets;

	for (auto& packet : send_queued_packets) {
		if (std::dynamic_pointer_cast<notify_message_to_server_packet>(packet) != nullptr) {
			if (has_sent_anticheat && now - last_anticheat_send < ANTICHEAT_MIN_INTERVAL) {
				deferred_packets.push_back(packet);
				++burst_deferred;

				if (!in_defer_burst) {
					in_defer_burst = true;
					PLOGD.printf("Anticheat pacing: holding messages under the 250 ms floor");
				}
				continue;
			}

			last_anticheat_send = now;
			has_sent_anticheat = true;
		}

		write_stream stream = packet_codec::encode(packet);
		auto buf = stream.as_buffer();
		for (auto channel : channels_snapshot) {
			channel->send(static_cast<char*>(buf.data), buf.size, WS_OPCODE_BINARY);
		}
		buf.free();
	}

	if (deferred_packets.size() > MAX_DEFERRED_ANTICHEAT) {
		PLOGW.printf("Anticheat backlog over cap, dropping %d stale packet(s)",
			static_cast<int>(deferred_packets.size() - MAX_DEFERRED_ANTICHEAT));
		deferred_packets.erase(
			deferred_packets.begin(),
			deferred_packets.end() - MAX_DEFERRED_ANTICHEAT);
	}

	// Held packets keep their order and go out on the tick that opens the next window.
	// send_packet() cannot mutate the queue while send_mutex is held, so clearing here
	// and swapping the deferred list in is safe.
	send_queued_packets.clear();
	if (!deferred_packets.empty()) {
		send_queued_packets.swap(deferred_packets);
	} else if (in_defer_burst) {
		// Nothing left to hold, so the burst is over.
		in_defer_burst = false;
		PLOGD.printf("Anticheat pacing: burst drained after %d held message(s)", static_cast<int>(burst_deferred));
		burst_deferred = 0;
	}
}

void websocket_server::performReceive() {
	// Swap the batch out instead of holding receive_mutex across the handlers. A
	// handler that blocks would otherwise stall the websocket thread's onmessage.
	std::vector<std::shared_ptr<packet> > pending_packets;
	{
		std::lock_guard lock(receive_mutex);
		pending_packets.swap(receive_queued_packets);
	}

	for (const auto& packet : pending_packets) {
		if (const auto handler = handler_registry::get_handler_by_id(packet->get_id())) {
			handler(packet);
		}
	}
}