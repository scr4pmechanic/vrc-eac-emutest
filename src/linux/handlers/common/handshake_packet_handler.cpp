#include "handshake_packet_handler.h"

#include <plog/Log.h>

#include "common/protocol/packets/handshake_packet.h"

#include "../../servers/websocket_server.h"

void handshake_packet_handler::handle(std::shared_ptr<packet> packet) {
	const auto handshake = std::static_pointer_cast<handshake_packet>(packet);
	if (handshake == nullptr) {
		PLOGE.printf("Empty handshake packet");
		return;
	}

	PLOGI.printf("Handshake packet: timestamp=%lld", handshake->timestamp);
	websocket_server::send_packet(packet);
}