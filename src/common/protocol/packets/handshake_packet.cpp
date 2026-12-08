#include "handshake_packet.h"

void handshake_packet::encode(write_stream &stream) {
    stream.write_as<time_t>(timestamp);
    stream.write_as<uint64_t>(instance_id);
    stream.write_as<uint32_t>(generation);
    stream.write_as<uint8_t>(session_alive);
    stream.write_as<uint64_t>(client_nonce);
    stream.write_string(nullable_string(client_proof));
    stream.write_string(nullable_string(server_proof));

    // Appended last so a frame from an older build still decodes to empty strings.
    stream.write_string(nullable_string(server_fingerprint));
}

void handshake_packet::decode(read_stream &stream) {
    timestamp = stream.read_as<time_t>();
    instance_id = stream.read_as<uint64_t>();
    generation = stream.read_as<uint32_t>();
    session_alive = stream.read_as<uint8_t>();
    client_nonce = stream.read_as<uint64_t>();

    // c_str() is null for a null field and assigning that to std::string is undefined,
    // so the nullable_string is held in a local and checked first. A frame from an older
    // build decodes to the same empty strings instead of reading through null.
    const auto client = stream.read_string();
    if (!client.is_null()) {
        client_proof = client.c_str();
    }

    const auto server = stream.read_string();
    if (!server.is_null()) {
        server_proof = server.c_str();
    }

    const auto fingerprint = stream.read_string();
    if (!fingerprint.is_null()) {
        server_fingerprint = fingerprint.c_str();
    }
}

std::string handshake_packet::get_name() {
    return "handshake";
}

unsigned char handshake_packet::get_id() {
    return HANDSHAKE_PACKET_ID;
}