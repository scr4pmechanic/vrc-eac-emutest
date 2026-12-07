#include "websocket_server.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <common/constants.h>
#include <common/protocol/packet_codec.h>
#include <common/protocol/packets/notify_message_to_server_packet.h>
#include <common/tls/self_signed_cert.h>
#include <hv/WebSocketServer.h>
#include <hv/hssl.h>
#include <plog/Log.h>

#include "../bootstrapper.h"
#include "../eos/eos_anticheat.h"
#include "../handlers/handler_registry.h"
#include "hv/WebSocketChannel.h"

namespace {
	std::shared_ptr<hv::WebSocketServer> server;
	std::vector<WebSocketChannelPtr> channels;
	std::vector<std::shared_ptr<packet>> send_queued_packets;
	std::vector<std::shared_ptr<packet>> receive_queued_packets;

	std::mutex channels_mutex;
	std::mutex send_mutex;
	std::mutex receive_mutex;
	std::mutex connection_mutex;
	std::condition_variable connection_cv;

	std::atomic<bool> has_active_connection = false;
	std::atomic<bool> stopping = false;
	std::atomic<uint32_t> connection_generation_counter = 0;

	// What this listener is serving. WebSocketChannel carries no ssl member in this
	// revision, so the transport is taken from the bind decision. A listener is
	// exclusively one mode for its whole life, which makes it accurate per connection.
	std::atomic<bool> serving_tls = false;

	// VRChat raised the accepted anticheat heartbeat floor from ~167 ms (6 Hz) to
	// 250 ms (4 Hz). Messages arriving faster than the floor are read as an
	// out-of-cadence client and dropped with "unusual client behavior", so a lone
	// heartbeat is held until the window opens. No other packet class is delayed.
	constexpr auto ANTICHEAT_MIN_INTERVAL = std::chrono::milliseconds(250);

	// Safety net only. Bursts are flushed whole, so this should only ever catch a
	// pathological stall.
	constexpr size_t MAX_DEFERRED_ANTICHEAT = 64;

	// The chain legitimately goes quiet while the client computes a challenge, and
	// measured idle gaps run 30-48 s between heartbeats. 8 s fired on every cycle, so
	// the warning now only stands for a genuinely dead chain.
	constexpr auto ANTICHEAT_QUIET_WARN = std::chrono::seconds(60);

	// MelonLoader is still loading assemblies for ~40 s before the EOSSDK shim is even
	// mapped, so this has to clear that.
	constexpr auto FIRST_CONNECTION_WAIT = std::chrono::seconds(90);

	// A previous instance killed mid-session can leave the port in TIME_WAIT, and the
	// startup kill can still be releasing it. Retrying covers both.
	constexpr int LISTEN_RETRY_COUNT = 30;
	constexpr auto LISTEN_RETRY_DELAY = std::chrono::seconds(1);

	// libhv closes as soon as now - last_pong_time passes this, with no tolerance, and
	// the same value is the ping cadence. The client runs the matching interval. 15 s
	// was tight enough that one slow round trip over the tunnel killed a healthy
	// connection, and every one of those restarts the EAC challenge for nothing.
	constexpr int PING_INTERVAL_MS = 60000;

	// Every field is guarded by send_mutex. They were separate globals before, and
	// the liveness watch read them without the lock while the send path wrote them.
	struct pacing_state {
		std::chrono::steady_clock::time_point last_send{};
		std::chrono::steady_clock::time_point last_activity = std::chrono::steady_clock::now();
		bool has_sent = false;
		bool quiet = false;

		void reset() {
			has_sent = false;
			last_activity = std::chrono::steady_clock::now();
			quiet = false;
		}

		void note_activity() {
			last_activity = std::chrono::steady_clock::now();
		}
	};

	pacing_state pacing;

	bool is_anticheat(const std::shared_ptr<packet>& packet) {
		return std::dynamic_pointer_cast<notify_message_to_server_packet>(packet) != nullptr;
	}

	bool verbose_enabled() {
		const auto* logger = plog::get();
		return logger != nullptr && logger->getMaxSeverity() >= plog::verbose;
	}

	void on_open(const WebSocketChannelPtr& channel, const HttpRequestPtr&) {
		PLOGI.printf("Client connected over %s", serving_tls.load() ? "TLS" : "plaintext");

		{
			std::lock_guard lock(channels_mutex);
			channels.push_back(channel);
		}

		connection_generation_counter.fetch_add(1);
		has_active_connection = true;

		// The outage counts as quiet otherwise, and the first warning after a reconnect
		// would report the entire disconnected span.
		{
			std::lock_guard lock(send_mutex);
			pacing.reset();
		}

		connection_cv.notify_all();
	}

	void on_close(const WebSocketChannelPtr& channel) {
		// status is atomic, so it cannot be handed to the variadic logger directly.
		const int status = static_cast<int>(channel->status.load());

		std::lock_guard channels_lock(channels_mutex);
		channels.erase(std::remove(channels.begin(), channels.end(), channel), channels.end());

		if (!channels.empty()) {
			PLOGD.printf("Connection closed (status=%d), %zu still open", status, channels.size());
			return;
		}

		has_active_connection = false;

		{
			std::lock_guard lock(send_mutex);
			send_queued_packets.clear();
			pacing.reset();
		}
		{
			std::lock_guard lock(receive_mutex);
			receive_queued_packets.clear();
		}

		// One line for the event, not two.
		PLOGI.printf("Connection closed (status=%d), waiting for the next client", status);
	}

	void on_message(const WebSocketChannelPtr&, const std::string& message) {
		// An exception escaping here unwinds through hv's event loop. Decode in a guard
		// so a single malformed frame cannot take the connection with it.
		std::shared_ptr<packet> decoded;
		read_stream stream(message.data(), message.size());
		try {
			decoded = packet_codec::decode(stream);
		} catch (const std::exception& e) {
			PLOGE.printf("Packet decode threw: %s", e.what());
			return;
		}

		if (!decoded) {
			PLOGF.printf("Invalid packet retrieved");
			return;
		}

		std::lock_guard lock(receive_mutex);
		receive_queued_packets.push_back(decoded);
	}
}

void websocket_server::watch_anticheat_liveness() {
	if (!has_active_connection.load() || !eos_anticheat::is_session_active()) {
		std::lock_guard lock(send_mutex);
		pacing.quiet = false;
		return;
	}

	std::lock_guard lock(send_mutex);

	const auto quiet_for = std::chrono::steady_clock::now() - pacing.last_activity;

	if (quiet_for > ANTICHEAT_QUIET_WARN) {
		if (!pacing.quiet) {
			pacing.quiet = true;
			PLOGW.printf("No AntiCheat traffic for %lld ms while a session is live",
				static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(quiet_for).count()));
		}
		return;
	}

	if (pacing.quiet) {
		pacing.quiet = false;
		PLOGD.printf("AntiCheat traffic resumed");
	}
}

void websocket_server::note_session_boundary() {
	// Guarded by send_mutex because it mutates the pacing state that performSend owns.
	// Handlers run from performReceive, which never holds it.
	std::lock_guard lock(send_mutex);
	pacing.reset();
}

void websocket_server::close_current() {
	// Snapshot under the lock and close outside it. close() is called from the tick
	// thread, and libhv can deliver on_close for it synchronously, which takes
	// channels_mutex again. Holding it across the close self-deadlocked the tick thread,
	// which stops every send and ends in an anticheat timeout.
	std::vector<WebSocketChannelPtr> snapshot;
	{
		std::lock_guard lock(channels_mutex);
		snapshot = channels;
	}

	for (const auto& channel : snapshot) {
		channel->close();
	}
}

void websocket_server::shutdown() {
	// Set before stopping so the launch loop knows a returned run() was intentional and
	// does not log a retry for it.
	stopping = true;

	// Stop first: it shuts the listener down and joins its threads, which releases the
	// port. The join can block on a dead tunnel, which is why the console handler
	// terminates from a separate thread rather than waiting on this.
	if (server != nullptr) {
		server->stop();
	}

	{
		std::lock_guard lock(channels_mutex);
		channels.clear();
	}
	{
		std::lock_guard lock(send_mutex);
		send_queued_packets.clear();
		pacing.reset();
	}
	{
		std::lock_guard lock(receive_mutex);
		receive_queued_packets.clear();
	}

	has_active_connection = false;
	connection_cv.notify_all();
}

void websocket_server::run_server(int port) {
	// Blocks until the pair is ready. A second caller waits here instead of returning on
	// a latch that is set before the keygen has finished.
	bootstrapper::ensure_certificate();

	// tls on means TLS or nothing.
	bool tls = bootstrapper::tls_requested && !bootstrapper::material.cert_pem.empty();
	if (bootstrapper::tls_requested && !tls) {
		PLOGF.printf("tls is on but no certificate is available");
	}

	// Published after the decision and before the port is reachable, so the client never
	// reads a mode this listener is not actually serving.
	bootstrapper::publish_tls_state(bootstrapper::directory, tls);

	// One run() per attempt on a freshly built server. Reusing the object across run()
	// calls re-listens on closed descriptors - stop() deletes privdata and leaves
	// listenfd set - which is what crashed on the second and third call.
	for (int attempt = 0; attempt < 2 && !stopping.load(); ++attempt) {
		hv::WebSocketService service;

		// The EAC stream is bursty and goes quiet between challenges, and the client
		// talks to us over a tunnel. Without pings the idle close kills a healthy
		// connection mid-session; with a tight deadline a single late pong does the same.
		service.ping_interval = PING_INTERVAL_MS;
		service.onopen = on_open;
		service.onclose = on_close;
		service.onmessage = on_message;

		server = std::make_shared<hv::WebSocketServer>(&service);

		// setHost() with no argument binds 0.0.0.0, which put the anticheat channel on
		// the network even for a loopback install.
		const auto host = bootstrapper::bind_address;
		server->setHost(host.c_str());
		server->setThreadNum(4);

		// A fresh context per attempt: the listener owns it and frees it with itself, so
		// one shared across attempts would be freed twice.
		hssl_ctx_t context = nullptr;
		if (tls) {
			context = static_cast<hssl_ctx_t>(tls::server_context(bootstrapper::material));
			if (context == nullptr) {
				PLOGF.printf("TLS context failed, listening in plaintext");
				tls = false;
				bootstrapper::publish_tls_state(bootstrapper::directory, false);
			}
		}

		if (context != nullptr) {
			server->setSslCtx(context);
			server->https_port = port;
			serving_tls = true;
			PLOGI.printf("Listening with TLS on %s:%d", host.c_str(), port);
		} else {
			server->setPort(port);
			serving_tls = false;
			PLOGI.printf("Listening in plaintext on %s:%d", host.c_str(), port);
		}

		const int result = server->run();
		if (result == 0 || stopping.load() || host == "0.0.0.0") {
			return;
		}

		// A configured address can be absent at startup: a Tailscale or VPN interface is
		// not up until its service is, and the retry loop in launch() would otherwise
		// retry the same missing address and never listen on anything. Say so loudly,
		// because the SAN may not cover what clients dial.
		PLOGW.printf("Bind to %s failed (%d), retrying on every interface", host.c_str(), result);
		bootstrapper::bind_address = "0.0.0.0";
	}

	PLOGE.printf("Listener on %d could not bind", port);
}

void websocket_server::launch(int port) {
	PLOGI.printf("Starting server on %d", port);

	std::thread([port]() {
		for (int attempt = 0; attempt < LISTEN_RETRY_COUNT && !stopping.load(); ++attempt) {
			run_server(port);

			// A stopped server returns from run() too, so stopping ends the retries.
			if (stopping.load() || has_active_connection.load()) {
				return;
			}

			PLOGW.printf("Listen on %d did not come up, retrying in %llds",
				port, static_cast<long long>(LISTEN_RETRY_DELAY.count()));
			std::this_thread::sleep_for(LISTEN_RETRY_DELAY);
		}

		if (!stopping.load()) {
			PLOGE.printf("Giving up on port %d after %d attempts", port, LISTEN_RETRY_COUNT);
		}
	}).detach();

	PLOGI.printf("Waiting for a connection...");
	if (!wait_for_connection(FIRST_CONNECTION_WAIT)) {
		PLOGW.printf("No client after %llds, carrying on without one",
			static_cast<long long>(FIRST_CONNECTION_WAIT.count()));
	}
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

bool websocket_server::wait_for_connection(std::chrono::seconds timeout) {
	if (has_connection()) {
		return true;
	}

	std::unique_lock lock(connection_mutex);
	return connection_cv.wait_for(lock, timeout, []() {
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
		std::lock_guard lock(channels_mutex);
		channels_snapshot = channels;
	}

	std::lock_guard send_lock(send_mutex);

	// The queue drains every tick but is empty on most of them; skipping the walk keeps
	// idle cost flat.
	if (send_queued_packets.empty()) {
		return;
	}

	const auto now = std::chrono::steady_clock::now();
	std::vector<std::shared_ptr<packet>> deferred_packets;
	std::vector<std::shared_ptr<packet>> requeued_packets;
	bool transport_down = false;

	// Per-id counts for the single summary line at the end. One line per packet was
	// ~410 lines in a 12 minute session and said nothing the count does not.
	std::map<int, int> sent_counts;

	// Count first. EAC does not emit at 4 Hz: its handshake lands as one burst, and a
	// burst has to go out whole or the peer sees a hole in the sequence and the
	// challenge never validates. Only a lone trailing message is a heartbeat, and that
	// is the only thing the 250 ms floor is actually about.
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
		if (anticheat && !flush_burst && pacing.has_sent && now - pacing.last_send < ANTICHEAT_MIN_INTERVAL) {
			deferred_packets.push_back(packet);
			continue;
		}

		int delivered = 0;
		write_stream stream = packet_codec::encode(packet);
		auto buffer = stream.as_buffer();
		for (const auto& channel : channels_snapshot) {
			if (channel->send(static_cast<char*>(buffer.data), static_cast<int>(buffer.size), WS_OPCODE_BINARY) > 0) {
				++delivered;
			}
		}
		buffer.free();

		if (delivered == 0 && !channels_snapshot.empty()) {
			// The channel died between the snapshot and this send. Losing an anticheat
			// message here is a hole in the challenge sequence, so put it back.
			transport_down = true;
			requeued_packets.push_back(packet);
			continue;
		}

		++sent_counts[packet->get_id()];

		if (anticheat) {
			pacing.last_send = now;
			pacing.has_sent = true;
			pacing.note_activity();
		}
	}

	if (deferred_packets.size() > MAX_DEFERRED_ANTICHEAT) {
		const size_t dropped = deferred_packets.size() - MAX_DEFERRED_ANTICHEAT;
		PLOGW.printf("Anticheat backlog over cap, dropping %d stale packet(s)", static_cast<int>(dropped));
		deferred_packets.erase(deferred_packets.begin(), deferred_packets.begin() + dropped);
	}

	// Building the detail string on every tick was pure waste at the default level.
	if (!sent_counts.empty() && verbose_enabled()) {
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
	std::vector<std::shared_ptr<packet>> pending_packets;
	{
		std::lock_guard lock(receive_mutex);
		pending_packets.swap(receive_queued_packets);
	}

	for (const auto& packet : pending_packets) {
		if (is_anticheat(packet)) {
			std::lock_guard lock(send_mutex);
			pacing.note_activity();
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