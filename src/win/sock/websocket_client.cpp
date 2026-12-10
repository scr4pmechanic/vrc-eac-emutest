#include "common/libhv/hv_plog.h"

#include "websocket_client.h"

#include <chrono>
#include <exception>
#include <format>
#include <string>

#include <plog/Log.h>

#include "../eos_impl/eos_anticheat_impl.h"
#include "common/protocol/packet_codec.h"

namespace {
	// Milliseconds. Also the pong deadline with no tolerance, so this is tolerance as
	// much as cadence: the tunnel's connect timeouts run 2.2 s and one slow pong costs
	// the session.
	constexpr int PING_INTERVAL_MS = 10000;

	// The default 10 s is burned by a dead peer before the redial is even scheduled.
	constexpr int CONNECT_TIMEOUT_MS = 2000;

	constexpr size_t MAX_PENDING_HANDLERS = 8192;

	// close() is asynchronous; this bounds the wait for it before reopening.
	constexpr auto CLOSE_SETTLE_TIMEOUT = std::chrono::milliseconds(500);
	constexpr auto CLOSE_SETTLE_STEP = std::chrono::milliseconds(10);

	// The server generates its certificate before it binds, so the first connect can land
	// inside that window.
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
	// following open() does not restart it.
	tls = false;
	client.close();

	// The reopen used to land on the next line, while close() was still tearing the
	// channel down. This runs on the watcher thread, so waiting is free.
	const auto deadline = std::chrono::steady_clock::now() + CLOSE_SETTLE_TIMEOUT;
	while (live_connections.load() > 0 && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(CLOSE_SETTLE_STEP);
	}

	open_address(plain_address);
}

void websocket_client::run(std::string const& server_address, const int port, const bool use_tls, const bool plaintext_ok) {
	tls_address = std::format("wss://{}:{}/", server_address, port);
	plain_address = std::format("ws://{}:{}/", server_address, port);
	tls = use_tls;
	allow_plaintext = plaintext_ok;

	if (!worker_started.exchange(true)) {
		std::thread([this] { worker_loop(); }).detach();
	}

	client.onopen = [this] {
		live_connections.fetch_add(1);

		// A re-assert only; the timer belongs to the connection libhv already started.
		client.setPingInterval(PING_INTERVAL_MS);

		PLOGD.printf("Connection established");
		if (handler != nullptr) {
			handler->on_connected();
		}
	};
	client.onclose = [this] {
		// A refused connect delivers a close with no open, and counting that marked the
		// transport down on every retry.
		int live = live_connections.load();
		for (;;) {
			if (live <= 0) {
				PLOGV.printf("Close for a socket that never opened");
				return;
			}
			if (live_connections.compare_exchange_weak(live, live - 1)) {
				break;
			}
		}

		// libhv reconnects on its own and the replacement can be open before the dying
		// socket reports its close.
		if (live - 1 > 0) {
			PLOGD.printf("Stale connection closed, %d still open", live - 1);
			return;
		}

		anticheat_session_lost_on_disconnect();
		PLOGD.printf("Connection closed");
	};
	client.onmessage = [this](const std::string& msg) {
		handle_receive(msg);
	};

	reconn_setting_t reconn;
	reconn_setting_init(&reconn);
	reconn.delay_policy = 0;
	reconn.min_delay = 250;

	// 0 is a fixed delay at min_delay, so max_delay only bounds the backoff policies.
	reconn.max_delay = 2000;
	client.setReconnect(&reconn);

	// Before open(): the redial inherits it.
	client.setConnectTimeout(CONNECT_TIMEOUT_MS);

	client.setPingInterval(PING_INTERVAL_MS);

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

void websocket_client::set_packet_handler(std::shared_ptr<packet_handler> new_handler) {
	handler = std::move(new_handler);
}

hv::WebSocketClient& websocket_client::getWebsocketClient() {
	return client;
}