// libhv's hlog.h and plog/Log.h both define LOGD/LOGI/LOGW/LOGE/LOGF with different
// bodies. Only the PLOG* forms are used here, so the redefinition is harmless, but
// MSVC warns on each inclusion. Scoped to this file rather than the project.
#pragma warning(push)
#pragma warning(disable : 4005)

#include "websocket_client.h"

#include <format>
#include <string>

#include <plog/Log.h>

#include "../eos_impl/eos_anticheat_impl.h"
#include "common/protocol/packet_codec.h"

#pragma warning(pop)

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

	auto handler_func = handler->get_handler_registry().try_get_handler(packet->get_id());
	if (!handler_func.has_value()) {
		PLOGW.printf("No handler registered for packet id %d", packet->get_id());
		return;
	}

	handler_func.value()(packet);
}

void websocket_client::run(std::string const& server_address, int port) {
	const std::string ws_address = std::format("ws://{}:{}/", server_address, port);
	PLOGI.printf("Connecting to the server: %s", ws_address.c_str());

	// connected is raised before on_connected() so nothing queues into a dead channel,
	// and dropped the moment the transport goes away so the sender holds instead of
	// discarding. EOS_Initialize opens this socket and returns immediately; the game
	// calls EOS_Platform_Create microseconds later.
	//
	// The lambdas capture `this`, not `&`: ws_address is local to this call and the
	// callbacks outlive it.
	client.onopen = [this]() {
		connected.store(true);
		PLOGD.printf("Connection established");
		if (handler != nullptr) {
			handler->on_connected();
		}
	};
	client.onclose = [this]() {
		connected.store(false);
		// A live session is now orphaned on the Linux side. Queue the recreate so it
		// only happens for a real drop, not for a world switch.
		anticheat_session_lost_on_disconnect();
		PLOGD.printf("Connection closed");
	};
	client.onmessage = [this](const std::string& msg) {
		handle_receive(msg);
	};

	// 3 s was a long time to sit with the anticheat transport down on a localhost
	// socket. Keep the retry tight.
	reconn_setting_t reconn;
	reconn_setting_init(&reconn);
	reconn.delay_policy = 0;
	reconn.min_delay = 250;
	client.setReconnect(&reconn);

	// Keep the connection from going idle-stale. This libhv revision has no
	// setPingTimeout on WebSocketClient, so the interval alone is used.
	client.setPingInterval(15);

	client.open(ws_address.c_str());
}

void websocket_client::set_packet_handler(std::shared_ptr<packet_handler> handler) {
	this->handler = std::move(handler);
}

hv::WebSocketClient& websocket_client::getWebsocketClient() {
	return client;
}