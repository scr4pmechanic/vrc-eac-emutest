// libhv's hlog.h and plog/Log.h both define LOGD/LOGI/LOGW/LOGE/LOGF with different
// bodies. Only the PLOG* forms are used here, so the redefinition is harmless, but
// MSVC warns on each inclusion. Scoped to this file rather than the project.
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
	// libhv closes the moment now - last_pong_time exceeds this, with no tolerance, and
	// the interval is both the ping cadence and the deadline. At 15 s a single late pong
	// over the tunnel killed a healthy socket ("websocket no pong!" in libhv's log),
	// which then churned the whole anticheat session on every reconnect. The deadline
	// has to be loose enough to survive one slow round trip.
	constexpr int PING_INTERVAL_SECONDS = 60;

	// Handlers are drained by one thread and the anticheat chain is bursty but bounded.
	// Past this the incoming packet is dropped with a warning rather than growing the
	// queue for the rest of the run.
	constexpr size_t MAX_PENDING_HANDLERS = 8192;

	// A TLS listener answers well inside this once it is up, but it is not up immediately:
	// the server generates its RSA certificate before it binds, which costs a few hundred
	// milliseconds, and the first connect can land inside that window. At 3 s the probe
	// expired during startup and forced a pointless plaintext fallback on every launch.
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

	if (handler == nullptr) {
		PLOGE.printf("Handler is not available, dropping packet %d", packet->get_id());
		return;
	}

	if (!handler->get_handler_registry().try_get_handler(packet->get_id()).has_value()) {
		PLOGW.printf("No handler registered for packet id %d", packet->get_id());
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
			queue_cv.wait(lock, [this]() {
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

		const auto handler_func = handler->get_handler_registry().try_get_handler(packet->get_id());
		if (!handler_func.has_value()) {
			continue;
		}

		// A throw escaping into a C callback unwinds through libhv's event loop, so catch
		// here. This is off the IO thread now, but the loop still must not die.
		try {
			handler_func.value()(packet);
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

// The server publishes the mode it actually serves before it binds, so a mismatch here
// means the two halves started out of step rather than the listener lying. Retrying the
// other way costs one connect instead of a session that never comes up.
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

		// With plaintext disallowed there is nothing to fall back to, so say so instead
		// of quietly downgrading.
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

	// close(), not stop(). stop() stops and joins the EventLoopThread and clears its
	// hloop, and open() afterwards does not start it again: there is no "EventLoopThread
	// started" line for the retry, and the client is left holding a dead loop and a stale
	// channel. The next send walks the null channel and faults. close() only drops the
	// socket and leaves the loop running, so the reopen below has something to run on.
	tls = false;
	client.close();
	open_address(plain_address);
}

void websocket_client::run(std::string const& server_address, int port, const bool use_tls) {
	tls_address = std::format("wss://{}:{}/", server_address, port);
	plain_address = std::format("ws://{}:{}/", server_address, port);
	tls = use_tls;
	allow_plaintext = use_tls;

	// Started once. A fallback re-opens the socket, it does not start a second drainer.
	if (!worker_started.exchange(true)) {
		std::thread([this] { worker_loop(); }).detach();
	}

	// live_connections is raised before on_connected() so nothing queues into a dead
	// channel, and dropped only when the last socket is gone so the sender holds instead
	// of discarding. EOS_Initialize opens this socket and returns immediately; the game
	// calls EOS_Platform_Create microseconds later.
	//
	// The lambdas capture `this`, not `&`: the addresses are members and the callbacks
	// outlive the call.
	client.onopen = [this]() {
		live_connections.fetch_add(1);
		PLOGD.printf("Connection established");
		if (handler != nullptr) {
			handler->on_connected();
		}
	};
	client.onclose = [this]() {
		// Decrement only if something is actually up. A refused connect attempt delivers
		// a close without an open, and counting that was what marked the transport down
		// on every retry while a good socket was still live.
		int current = live_connections.load();
		while (current > 0 && !live_connections.compare_exchange_weak(current, current - 1)) {
		}

		if (current <= 0) {
			// One per retry while the server is down, so verbose.
			PLOGV.printf("Close for a socket that never opened");
			return;
		}

		// libhv reconnects on its own and the replacement can be open before the dying
		// socket reports its close. Treating every close as a drop left the sender
		// parked against a live connection and every anticheat message stuck in the
		// queue, which reads as an anticheat that never comes back.
		if (current - 1 > 0) {
			PLOGD.printf("Stale connection closed, %d still open", current - 1);
			return;
		}

		// Flag only. The server decides whether the session actually survived; the
		// handshake reply drives the recreate, so a blip it rode out costs nothing.
		anticheat_session_lost_on_disconnect();
		PLOGD.printf("Connection closed");
	};
	client.onmessage = [this](const std::string& msg) {
		handle_receive(msg);
	};

	// 3 s was a long time to sit with the anticheat transport down on a localhost
	// socket. Keep the retry tight; the grace window on the far side absorbs the churn.
	reconn_setting_t reconn;
	reconn_setting_init(&reconn);
	reconn.delay_policy = 0;
	reconn.min_delay = 250;
	client.setReconnect(&reconn);

	// Keeps the tunnel from going idle-stale. The server runs the same interval, and
	// both auto-pong, so this is only a deadline on the peer's reply.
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