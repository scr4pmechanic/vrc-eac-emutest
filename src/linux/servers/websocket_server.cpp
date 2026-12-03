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
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../eos/eos_anticheat.h"
#include "../handlers/handler_registry.h"
#include "hv/WebSocketChannel.h"

std::shared_ptr<hv::WebSocketServer> server;
std::vector<WebSocketChannelPtr> channels;
std::mutex channels_mutex, send_mutex, receive_mutex;
std::condition_variable connection_cv;
std::mutex connection_mutex;
std::atomic<bool> has_active_connection = false;
std::atomic<uint32_t> connection_generation_counter = 0;
std::vector<std::shared_ptr<packet> > send_queued_packets, receive_queued_packets;

namespace {
	// VRChat raised the accepted anticheat heartbeat floor from ~167 ms (6 Hz) to
	// 250 ms (4 Hz). Messages arriving faster than the floor are read as an
	// out-of-cadence client and dropped with "unusual client behavior", so a lone
	// heartbeat is held until the window opens. No other packet class is delayed.
	constexpr auto ANTICHEAT_MIN_INTERVAL = std::chrono::milliseconds(250);

	// Safety net only. Bursts are flushed whole, so this should only ever catch a
	// pathological stall.
	constexpr size_t MAX_DEFERRED_ANTICHEAT = 64;

	// The chain legitimately goes quiet for ~5 s while the client computes a
	// challenge, so a 5 s threshold fires on every handshake. 8 s clears the cadence
	// and still catches a genuinely dead chain.
	constexpr auto ANTICHEAT_QUIET_WARN = std::chrono::seconds(8);

	std::chrono::steady_clock::time_point last_anticheat_send;
	std::chrono::steady_clock::time_point last_anticheat_activity;
	bool has_sent_anticheat = false;
	bool anticheat_quiet = false;

	bool is_anticheat(const std::shared_ptr<packet>& packet) {
		return std::dynamic_pointer_cast<notify_message_to_server_packet>(packet) != nullptr;
	}

	void reset_pacing_state() {
		has_sent_anticheat = false;
		last_anticheat_activity = std::chrono::steady_clock::now();
		anticheat_quiet = false;
	}

	void note_anticheat_activity() {
		last_anticheat_activity = std::chrono::steady_clock::now();
	}
}

// Defined as a member (not a free function in the anonymous namespace): tick()
// resolves the unqualified call to the class scope, so a free function here would
// leave the member declared and never defined.
void websocket_server::watch_anticheat_liveness() {
	if (!has_active_connection.load() || !eos_anticheat::is_session_active()) {
		anticheat_quiet = false;
		return;
	}

	const auto now = std::chrono::steady_clock::now();
	const auto quiet_for = now - last_anticheat_activity;

	if (quiet_for > ANTICHEAT_QUIET_WARN) {
		if (!anticheat_quiet) {
			anticheat_quiet = true;
			PLOGW.printf("No AntiCheat traffic for %lld ms while a session is live",
				static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(quiet_for).count()));
		}
	} else if (anticheat_quiet) {
		anticheat_quiet = false;
		PLOGD.printf("AntiCheat traffic resumed");
	}
}

void websocket_server::note_session_boundary() {
	// Guarded by send_mutex because it mutates the pacing state that performSend
	// owns. Handlers run from performReceive, which never holds it.
	std::lock_guard send_lock(send_mutex);
	reset_pacing_state();
}

void websocket_server::run_server(int port) {
	hv::WebSocketService service;

	// The EAC stream is bursty and goes quiet between challenges, and the client
	// talks to us over a tunnel. Without pings the idle close kills a healthy
	// connection mid-session; each of those restarts the EAC challenge for nothing.
	service.ping_interval = 15000;

	service.onopen = [&](const WebSocketChannelPtr& channel, const HttpRequestPtr& req) {
		// No line here: the bootstrapper owns the connection message.
		{
			std::lock_guard lock(channels_mutex);
			channels.push_back(channel);
		}

		connection_generation_counter.fetch_add(1);
		has_active_connection = true;
		connection_cv.notify_all();
	};
	service.onclose = [&](const WebSocketChannelPtr& channel) {
		// status is atomic, so it cannot be handed to the variadic logger directly.
		const int status = static_cast<int>(channel->status.load());

		std::lock_guard channels_lock(channels_mutex);
		channels.erase(std::remove_if(channels.begin(), channels.end(), [&](const WebSocketChannelPtr& current) {
			return current == channel;
		}), channels.end());
		if (!channels.empty()) {
			PLOGD.printf("Connection closed (status=%d), %zu still open", status, channels.size());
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
		// One line for the event, not two.
		PLOGI.printf("Connection closed (status=%d), waiting for the next client", status);
	};
	service.onmessage = [](const WebSocketChannelPtr& channel, const std::string& msg) {
		// An exception escaping here unwinds through hv's event loop. Decode in a
		// guard so a single malformed frame cannot take the connection with it.
		std::shared_ptr<packet> packet;
		try {
			read_stream stream(msg.data(), msg.size());
			packet = packet_codec::decode(stream);
			stream.close();
		} catch (const std::exception& e) {
			PLOGE.printf("Packet decode threw: %s", e.what());
			return;
		}

		if (!packet) {
			PLOGF.printf("Invalid packet retrieved");
			return;
		}

		std::lock_guard lock(receive_mutex);
		receive_queued_packets.push_back(packet);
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

uint32_t websocket_server::connection_generation() {
	return connection_generation_counter.load();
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
	watch_anticheat_liveness();
}

void websocket_server::performSend() {
	std::vector<WebSocketChannelPtr> channels_snapshot;
	{
		std::lock_guard channels_lock(channels_mutex);
		channels_snapshot = channels;
	}

	std::lock_guard send_lock(send_mutex);

	// The queue drains every tick but is empty on most of them; skipping the walk
	// keeps idle cost flat.
	if (send_queued_packets.empty()) {
		return;
	}

	const auto now = std::chrono::steady_clock::now();
	std::vector<std::shared_ptr<packet> > deferred_packets;
	std::vector<std::shared_ptr<packet> > requeued_packets;
	bool transport_down = false;

	// Per-id counts for the single summary line at the end. One line per packet was
	// ~410 lines in a 12 minute session and said nothing the count does not.
	std::map<int, int> sent_counts;

	// Count first. EAC does not emit at 4 Hz: its handshake lands as one burst, and
	// a burst has to go out whole or the peer sees a hole in the sequence and the
	// challenge never validates. Only a lone trailing message is a heartbeat, and
	// that is the only thing the 250 ms floor is actually about.
	size_t pending_anticheat = 0;
	for (const auto& queued : send_queued_packets) {
		if (is_anticheat(queued)) {
			++pending_anticheat;
		}
	}
	const bool flush_burst = pending_anticheat > 1;

	for (auto& packet : send_queued_packets) {
		// Nothing behind a failed send can go out either, so park the rest untouched
		// instead of burning them against a dead channel.
		if (transport_down) {
			requeued_packets.push_back(packet);
			continue;
		}

		const bool anticheat = is_anticheat(packet);
		if (anticheat && !flush_burst && has_sent_anticheat && now - last_anticheat_send < ANTICHEAT_MIN_INTERVAL) {
			deferred_packets.push_back(packet);
			continue;
		}

		int delivered = 0;
		write_stream stream = packet_codec::encode(packet);
		auto buf = stream.as_buffer();
		for (auto channel : channels_snapshot) {
			if (channel->send(static_cast<char*>(buf.data), static_cast<int>(buf.size), WS_OPCODE_BINARY) > 0) {
				++delivered;
			}
		}
		buf.free();

		if (delivered == 0 && !channels_snapshot.empty()) {
			// The channel died between the snapshot and this send. Losing an anticheat
			// message here is a hole in the challenge sequence, so put it back.
			transport_down = true;
			requeued_packets.push_back(packet);
			continue;
		}

		++sent_counts[packet->get_id()];

		if (anticheat) {
			last_anticheat_send = now;
			has_sent_anticheat = true;
			note_anticheat_activity();
		}
	}

	if (deferred_packets.size() > MAX_DEFERRED_ANTICHEAT) {
		const size_t dropped = deferred_packets.size() - MAX_DEFERRED_ANTICHEAT;
		PLOGW.printf("Anticheat backlog over cap, dropping %d stale packet(s)", static_cast<int>(dropped));
		deferred_packets.erase(
			deferred_packets.begin(),
			deferred_packets.begin() + dropped);
	}

	if (!sent_counts.empty()) {
		std::string detail;
		for (const auto& [id, count] : sent_counts) {
			detail += std::format(" id{}x{}", id, count);
		}
		if (!deferred_packets.empty()) {
			detail += std::format(" ({} deferred)", deferred_packets.size());
		}
		if (!requeued_packets.empty()) {
			detail += std::format(" ({} requeued)", requeued_packets.size());
		}
		PLOGV.printf("Sent%s", detail.c_str());
	}

	// Held and unsent packets keep their order and go out on the tick that opens the
	// next window. send_packet() cannot mutate the queue while send_mutex is held, so
	// clearing here and refilling is safe.
	send_queued_packets.clear();
	send_queued_packets.insert(send_queued_packets.end(), requeued_packets.begin(), requeued_packets.end());
	send_queued_packets.insert(send_queued_packets.end(), deferred_packets.begin(), deferred_packets.end());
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
		if (is_anticheat(packet)) {
			note_anticheat_activity();
		}

		const auto handler = handler_registry::get_handler_by_id(packet->get_id());
		if (!handler) {
			continue;
		}

		// This runs on the bootstrapper tick thread, which also drives EOS_Platform_Tick.
		// An exception escaping here unwinds out of tick() and stops the whole loop,
		// which stops every outbound send and ends in an anticheat timeout.
		try {
			handler(packet);
		} catch (const std::exception& e) {
			PLOGE.printf("Handler for packet id=%d threw: %s", packet->get_id(), e.what());
		} catch (...) {
			PLOGE.printf("Handler for packet id=%d threw an unknown exception", packet->get_id());
		}
	}
}