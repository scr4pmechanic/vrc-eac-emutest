#include "packet_codec.h"

#include <cstdint>

#include "packet_factory.h"

write_stream packet_codec::encode(const std::shared_ptr<packet>& packet) {
	write_stream stream;
	if (packet == nullptr) {
		PLOGE.printf("Encoding a null packet");
		return stream;
	}

	stream.write_as<uint8_t>(static_cast<uint8_t>(packet->get_id()));
	packet->encode(stream);

	return stream;
}

std::shared_ptr<packet> packet_codec::decode(read_stream& stream) {
	if (!stream.ok() || stream.bytes_remaining() < 1) {
		PLOGE.printf("Packet frame is empty");
		return nullptr;
	}

	const auto packet_id = stream.read_as<uint8_t>();
	auto packet = packet_factory::create_packet(packet_id);
	if (packet == nullptr) {
		PLOGE.printf("An invalid packet detected: %d", static_cast<int>(packet_id));
		return nullptr;
	}

	packet->decode(stream);
	return packet;
}