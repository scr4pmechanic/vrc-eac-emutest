#include "websocket_server.h"

#include "common/libhv/hv_plog.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <common/constants.h>
#include <common/protocol/packet_codec.h>
#include <common/protocol/packet_id.h>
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

	// WebSocketChannel carries no ssl member in this revision, so the transport comes from
	// the bind decision. A listener is one mode for its whole life.
	std::atomic<bool> serving_tls = false;

	// One client, bursty but bounded: two loops cover the IO and the burst without eight
	// threads' worth of hloop bookkeeping per listener.
	constexpr int LISTENER_THREADS = 2;

	// VRChat raised the accepted heartbeat floor from ~167 ms to 250 ms and drops anything
	// faster as "unusual client behavior", so a lone heartbeat is held.
	constexpr auto ANTICHEAT_MIN_INTERVAL = std::chrono::milliseconds(250);
	constexpr size_t MAX_DEFERRED_ANTICHEAT = 64;

	// Measured idle gaps run 30-48 s while the client computes a challenge.
	constexpr auto ANTICHEAT_QUIET_WARN = std::chrono::seconds(60);

	// MelonLoader loads assemblies for ~40 s before the EOSSDK shim is even mapped.
	constexpr auto FIRST_CONNECTION_WAIT = std::chrono::seconds(90);

	constexpr int LISTEN_RETRY_COUNT = 30;
	constexpr auto LISTEN_RETRY_DELAY = std::chrono::seconds(1);

	// libhv closes the moment now - last_pong_time passes this, with no tolerance, and it is
	// also the ping cadence. 15 s killed healthy connections over the tunnel; 30 s detects a
	// dead process in about half the time 60 s did without going near that range.
	//
	// The client pings on its own 10 s cadence, so its pongs refresh this clock long before
	// the deadline and this is now effectively a tolerance rather than a cadence. That also
	// keeps the reconnect grace larger than detection plus redial.
	constexpr int PING_INTERVAL_MS = 30000;

	// Guarded by send_mutex.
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

	// Who a channel belongs to, so the close line can name the peer instead of only a
	// channel id. Guarded by channels_mutex, keyed by channel id.
	std::vector<std::pair<uint32_t, std::string>> channel_peers;

	bool is_anticheat(const std::shared_ptr<packet>& packet) {
		return packet->get_id() == NOTIFY_MESSAGE_TO_SERVER_PACKET_ID;
	}

	bool verbose_enabled() {
		const auto* logger = plog::get();
		return logger != nullptr && logger->getMaxSeverity() >= plog::verbose;
	}

	// Remote address of the upgrade request. A loopback or NATed client is still worth
	// naming, since the whole point of the line is telling two machines apart.
	std::string describe_peer(const HttpRequestPtr& request) {
		if (!request) {
			return "unknown";
		}

		// client_addr is a hv::NetAddr; ip is a std::string and ipport() is non-const, so
		// the pair is assembled here rather than through the helper.
		const auto& address = request->client_addr;
		if (address.ip.empty()) {
			return "unknown";
		}

		return std::format("{}:{}", address.ip, address.port);
	}

	std::string take_peer(const uint32_t channel_id) {
		std::lock_guard lock(channels_mutex);
		const auto it = std::find_if(channel_peers.begin(), channel_peers.end(),
			[channel_id](const auto& entry) { return entry.first == channel_id; });

		if (it == channel_peers.end()) {
			return "unknown";
		}

		auto peer = it->second;
		channel_peers.erase(it);
		return peer;
	}

	void on_open(const WebSocketChannelPtr& channel, const HttpRequestPtr& request) {
		const auto peer = describe_peer(request);
		const std::string host = request ? request->headers["Host"] : std::string{};
		const auto generation = connection_generation_counter.fetch_add(1) + 1;
		const auto channel_id = channel->id();

		// A reconnect is accepted while the socket it replaces is still registered: libhv
		// delivers the replacement's open before the old one's close. Left alone, the
		// abandoned channel stayed for its whole 30 s pong deadline and every packet was
		// broadcast to a dead socket for that long, which also inflated the delivered count
		// performSend uses to decide a send worked. Retired here instead, so the overlap is
		// milliseconds rather than half a minute.
		std::vector<WebSocketChannelPtr> stale;
		{
			std::lock_guard lock(channels_mutex);
			stale.swap(channels);
			channel_peers.clear();
			channels.push_back(channel);
			channel_peers.emplace_back(channel_id, peer);
		}

		has_active_connection = true;

		// Outside the lock: close() can deliver on_close synchronously, which takes
		// channels_mutex again. That close finds this channel still registered and returns
		// early, so the transport is never marked down across a reconnect.
		for (const auto& retired : stale) {
			retired->close();
		}

		// User-Agent is dropped: it is the same fixed Unity/Chrome string on every launch,
		// so it only makes the line long. host still identifies which address was dialled.
		PLOGI.printf("Client connected: peer=%s channel=%u generation=%u transport=%s host='%s' retired=%zu",
			peer.c_str(), channel_id, generation, serving_tls.load() ? "tls" : "plaintext",
			host.c_str(), stale.size());

		// The account behind the socket is resolved on the login request, which lands on the
		// HTTP endpoint after this. This line only says which machine opened the socket.

		// The outage would otherwise count as quiet, and the first warning after a
		// reconnect would report the whole disconnected span.
		{
			std::lock_guard lock(send_mutex);
			pacing.reset();
		}

		connection_cv.notify_all();
	}

	void on_close(const WebSocketChannelPtr& channel) {
		// status is a plain enum member on this revision, not atomic.
		const int status = static_cast<int>(channel->status);
		const auto channel_id = channel->id();
		const auto peer = take_peer(channel_id);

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

		PLOGI.printf("Client disconnected: peer=%s channel=%u status=%d, waiting for the next client",
			peer.c_str(), channel_id, status);
	}

	void on_message(const WebSocketChannelPtr&, const std::string& message) {
		// An exception escaping here unwinds through hv's event loop.
		std::shared_ptr<packet> decoded;
		read_stream stream(message.data(), message.size());
		try {
			decoded = packet_codec::decode(stream);
		} catch (const std::exception& e) {
			PLOGE.printf("Packet decode threw: %s", e.what());
			return;
		}

		if (!decoded) {
			// One malformed frame is not fatal to the process, so error rather than fatal.
			PLOGE.printf("Invalid packet retrieved");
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
	// Mutates state performSend owns; handlers run from performReceive, which never holds
	// send_mutex.
	std::lock_guard lock(send_mutex);
	pacing.reset();
}

void websocket_server::close_current() {
	// Snapshot under the lock and close outside it: libhv can deliver on_close
	// synchronously, which takes channels_mutex again.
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
	// Set first so the launch loop knows a returned run() was intentional.
	stopping = true;

	if (server != nullptr) {
		server->stop();
	}

	{
		std::lock_guard lock(channels_mutex);
		channels.clear();
		channel_peers.clear();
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
	bootstrapper::ensure_certificate();

	bool tls = bootstrapper::tls_requested && !bootstrapper::material.cert_pem.empty();
	if (bootstrapper::tls_requested && !tls) {
		PLOGF.printf("tls is on but no certificate is available");
	}

	for (int attempt = 0; attempt < 2 && !stopping.load(); ++attempt) {
		hv::WebSocketService service;
		service.ping_interval = PING_INTERVAL_MS;
		service.onopen = on_open;
		service.onclose = on_close;
		service.onmessage = on_message;

		server = std::make_shared<hv::WebSocketServer>(&service);

		// setHost() with no argument binds 0.0.0.0, which puts a loopback install on the
		// network.
		const auto host = bootstrapper::bind_address;
		server->setHost(host.c_str());
		server->setThreadNum(LISTENER_THREADS);

		// A fresh context per attempt: the listener owns and frees it.
		hssl_ctx_t context = nullptr;
		if (tls) {
			context = static_cast<hssl_ctx_t>(tls::server_context(bootstrapper::material));
			if (context == nullptr) {
				PLOGF.printf("TLS context failed, listening in plaintext");
				tls = false;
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

		// A configured address can be absent at startup: a VPN interface is not up until
		// its service is.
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
	return connection_cv.wait_for(lock, timeout, [] {
		return has_active_connection.load();
	});
}

void websocket_server::tick() {
	performReceive();
	performSend();
	watch_anticheat_liveness();
}

void websocket_server::performSend() {
	// Checked before the snapshot so an idle tick does not copy the channel list. Cannot
	// nest send -> channels: on_close holds channels across send.
	{
		std::lock_guard lock(send_mutex);
		if (send_queued_packets.empty()) {
			return;
		}
	}

	std::vector<WebSocketChannelPtr> channels_snapshot;
	{
		std::lock_guard lock(channels_mutex);
		channels_snapshot = channels;
	}

	std::lock_guard send_lock(send_mutex);

	// Rechecked: on_close can have cleared it while the snapshot was taken.
	if (send_queued_packets.empty()) {
		return;
	}

	const auto now = std::chrono::steady_clock::now();
	std::vector<std::shared_ptr<packet>> deferred_packets;
	std::vector<std::shared_ptr<packet>> requeued_packets;
	bool transport_down = false;

	std::array<int, 256> sent_counts{};

	// EAC does not emit at 4 Hz: its handshake lands as one burst, and a burst has to go
	// out whole or the peer sees a hole in the sequence. Only a lone trailing message is a
	// heartbeat, which is what the floor is about.
	size_t pending_anticheat = 0;
	for (const auto& queued : send_queued_packets) {
		if (is_anticheat(queued)) {
			++pending_anticheat;
		}
	}
	const bool flush_burst = pending_anticheat > 1;

	for (const auto& queued : send_queued_packets) {
		if (transport_down) {
			requeued_packets.push_back(queued);
			continue;
		}

		const bool anticheat = is_anticheat(queued);
		if (anticheat && !flush_burst && pacing.has_sent && now - pacing.last_send < ANTICHEAT_MIN_INTERVAL) {
			deferred_packets.push_back(queued);
			continue;
		}

		int delivered = 0;
		write_stream stream = packet_codec::encode(queued);
		auto buffer = stream.as_buffer();
		for (const auto& channel : channels_snapshot) {
			if (channel->send(static_cast<char*>(buffer.data), static_cast<int>(buffer.size), WS_OPCODE_BINARY) > 0) {
				++delivered;
			}
		}
		buffer.free();

		if (delivered == 0 && !channels_snapshot.empty()) {
			// The channel died between the snapshot and this send; a lost anticheat message
			// is a hole in the challenge sequence.
			transport_down = true;
			requeued_packets.push_back(queued);
			continue;
		}

		++sent_counts[queued->get_id()];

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

	if (verbose_enabled()) {
		std::string detail;
		for (size_t id = 0; id < sent_counts.size(); ++id) {
			if (sent_counts[id] > 0) {
				detail += std::format(" id{}x{}", id, sent_counts[id]);
			}
		}
		if (!deferred_packets.empty()) {
			detail += std::format(" ({} deferred)", deferred_packets.size());
		}
		if (!requeued_packets.empty()) {
			detail += std::format(" ({} requeued)", requeued_packets.size());
		}
		PLOGV.printf("Sent%s", detail.c_str());
	}

	// Held packets keep their order and go out on the tick that opens the next window.
	send_queued_packets.clear();
	send_queued_packets.insert(send_queued_packets.end(), requeued_packets.begin(), requeued_packets.end());
	send_queued_packets.insert(send_queued_packets.end(), deferred_packets.begin(), deferred_packets.end());
}

void websocket_server::performReceive() {
	// Swap the batch out instead of holding receive_mutex across the handlers.
	std::vector<std::shared_ptr<packet>> pending_packets;
	{
		std::lock_guard lock(receive_mutex);
		pending_packets.swap(receive_queued_packets);
	}

	if (std::any_of(pending_packets.begin(), pending_packets.end(), is_anticheat)) {
		std::lock_guard lock(send_mutex);
		pacing.note_activity();
	}

	for (const auto& queued : pending_packets) {
		const auto handler = handler_registry::get_handler_by_id(queued->get_id());
		if (!handler) {
			continue;
		}

		// Runs on the tick thread, which also drives EOS_Platform_Tick; an escaping
		// exception stops the whole loop and ends in an anticheat timeout.
		try {
			handler(queued);
		} catch (const std::exception& e) {
			PLOGE.printf("Handler for packet id=%d threw: %s", queued->get_id(), e.what());
		} catch (...) {
			PLOGE.printf("Handler for packet id=%d threw an unknown exception", queued->get_id());
		}
	}
}