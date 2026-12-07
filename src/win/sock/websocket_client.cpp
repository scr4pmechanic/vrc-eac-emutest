// libhv's hlog.h and plog/Log.h both define LOGD/LOGI/... with different bodies. Only the
// PLOG* forms are used, so the redefinition is harmless but warned on.
#pragma warning(push)
#pragma warning(disable : 4005)

#include "websocket_client.h"

#include <chrono>
#include <exception>
#include <format>
#include <string>

#include <plog/Log.h>

#include "../eos_impl/eos_anticheat_impl.h"
#include "common/protocol/packet_codec.h"

#pragma warning(pop)

namespace {
	// libhv closes the moment now - last_pong_time exceeds this, with no tolerance, and it
	// is also the ping cadence. At 15 s one late pong over the tunnel killed a healthy
	// socket and churned the whole session.
	constexpr int PING_INTERVAL_SECONDS = 60;

	constexpr size_t MAX_PENDING_HANDLERS = 8192;

	// The server generates its certificate before it binds, so the first connect can land
	// inside that window. At 3 s the probe expired during startup and forced a pointless
	// plaintext fallback on every launch.
	constexpr auto TLS_PROBE_TIMEOUT = std::chrono::seconds(10);
	constexpr auto TLS_PROBE_STEP = std::chrono::milliseconds(50);
}

void websocket_client::handle_receive(std::string const& msg) {
	read_stream stream(msg.data(), msg.size());
	auto packet = packet_codec::decode(stream);
	stream.close();

	if (packet == nullptr) {
		PLOGE.printf("Packet decoding failed (%zu bytes)", msg.size());
		return;
	}

	{
		std::lock_guard lock(queue_mutex);
		if (pending_handlers.size() >= MAX_PENDING_HANDLERS) {
			PLOGW.printf("Handler queue full, dropping packet %d", packet->get_id());
			return;
		}
		pending_handlers.push_back(std::move(packet));
	}
	queue_cv.notify_one();
}

void websocket_client::worker_loop() {
	while (true) {
		std::shared_ptr<packet> packet;
		{
			std::unique_lock lock(queue_mutex);
			queue_cv.wait(lock, [this] {
				return worker_stopping.load() || !pending_handlers.empty();
			});

			if (pending_handlers.empty()) {
				if (worker_stopping.load()) {
					return;
				}
				continue;
			}

			packet = std::move(pending_handlers.front());
			pending_handlers.pop_front();
		}

		// A throw escaping into a C callback unwinds through libhv's event loop.
		try {
			handler->handle(packet);
		} catch (const std::exception& error) {
			PLOGE.printf("Handler for packet %d threw: %s", packet->get_id(), error.what());
		} catch (...) {
			PLOGE.printf("Handler for packet %d threw an unknown exception", packet->get_id());
		}
	}
}

void websocket_client::open_address(const std::string& url) {
	PLOGI.printf("Connecting to the server: %s", url.c_str());
	client.open(url.c_str());
}

// A mismatch here means the two halves started out of step rather than the listener
// lying, so retrying the other way costs one connect.
void websocket_client::watch_tls_handshake() {
	std::thread([this] {
		const auto deadline = std::chrono::steady_clock::now() + TLS_PROBE_TIMEOUT;
		while (std::chrono::steady_clock::now() < deadline) {
			if (live_connections.load() > 0 || stopped.load()) {
				return;
			}
			std::this_thread::sleep_for(TLS_PROBE_STEP);
		}

		if (live_connections.load() > 0 || stopped.load()) {
			return;
		}

		if (!allow_plaintext) {
			PLOGE.printf("No TLS connection after %lld ms and plaintext is disallowed",
				static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(TLS_PROBE_TIMEOUT).count()));
			return;
		}

		retry_plain();
	}).detach();
}

void websocket_client::retry_plain() {
	PLOGW.printf("No TLS connection after %lld ms, retrying in plaintext",
		static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(TLS_PROBE_TIMEOUT).count()));

	// close(), not stop(): stop() joins the EventLoopThread and clears its hloop, and a
	// following open() does not restart it, so the next send walks a null channel.
	tls = false;
	client.close();
	open_address(plain_address);
}

void websocket_client::run(std::string const& server_address, const int port, const bool use_tls) {
	tls_address = std::format("wss://{}:{}/", server_address, port);
	plain_address = std::format("ws://{}:{}/", server_address, port);
	tls = use_tls;
	allow_plaintext = use_tls;

	// Started once; a fallback reopens the socket rather than starting a second drainer.
	if (!worker_started.exchange(true)) {
		std::thread([this] { worker_loop(); }).detach();
	}

	// live_connections is raised before on_connected() so nothing queues into a dead
	// channel, and dropped only when the last socket is gone.
	client.onopen = [this] {
		live_connections.fetch_add(1);
		PLOGD.printf("Connection established");
		if (handler != nullptr) {
			handler->on_connected();
		}
	};
	client.onclose = [this] {
		// Decrement only if something is actually up: a refused connect delivers a close
		// without an open, and counting that marked the transport down on every retry.
		int current = live_connections.load();
		while (current > 0 && !live_connections.compare_exchange_weak(current, current - 1)) {
		}

		if (current <= 0) {
			PLOGV.printf("Close for a socket that never opened");
			return;
		}

		// libhv reconnects on its own and the replacement can be open before the dying
		// socket reports its close.
		if (current - 1 > 0) {
			PLOGD.printf("Stale connection closed, %d still open", current - 1);
			return;
		}

		// Flag only: the handshake reply drives the recreate.
		anticheat_session_lost_on_disconnect();
		PLOGD.printf("Connection closed");
	};
	client.onmessage = [this](const std::string& msg) {
		handle_receive(msg);
	};

	// Keep the retry tight; the grace window on the far side absorbs the churn.
	reconn_setting_t reconn;
	reconn_setting_init(&reconn);
	reconn.delay_policy = 0;
	reconn.min_delay = 250;
	client.setReconnect(&reconn);

	// Both sides auto-pong, so this is only a deadline on the peer's reply.
	client.setPingInterval(PING_INTERVAL_SECONDS);

	open_address(tls.load() ? tls_address : plain_address);

	if (tls.load()) {
		watch_tls_handshake();
	}
}

void websocket_client::stop() {
	stopped = true;
	worker_stopping = true;
	queue_cv.notify_all();
	client.stop();
}

void websocket_client::set_packet_handler(std::shared_ptr<packet_handler> handler) {
	this->handler = std::move(handler);
}

hv::WebSocketClient& websocket_client::getWebsocketClient() {
	return client;
}