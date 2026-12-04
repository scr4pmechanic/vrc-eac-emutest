#include "handshake_packet.h"

void handshake_packet::encode(write_stream &stream) {
    stream.write_as<time_t>(timestamp);
    stream.write_as<uint64_t>(instance_id);
    stream.write_as<uint32_t>(generation);
    stream.write_as<uint8_t>(session_alive);
    stream.write_as<uint64_t>(client_nonce);
    stream.write_string(nullable_string(client_proof));
    stream.write_string(nullable_string(server_proof));
}

void handshake_packet::decode(read_stream &stream) {
    timestamp = stream.read_as<time_t>();
    instance_id = stream.read_as<uint64_t>();
    generation = stream.read_as<uint32_t>();
    session_alive = stream.read_as<uint8_t>();
    client_nonce = stream.read_as<uint64_t>();
    client_proof = stream.read_string().c_str();
    server_proof = stream.read_string().c_str();
}

std::string handshake_packet::get_name() {
    return "handshake";
}

unsigned char handshake_packet::get_id() {
    return HANDSHAKE_PACKET_ID;
}