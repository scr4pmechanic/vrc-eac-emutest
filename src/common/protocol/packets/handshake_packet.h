#pragma once

#include <common/protocol/packet.h>
#include <common/protocol/stream/read_stream.h>
#include <common/protocol/stream/write_stream.h>
#include <cstdint>
#include <ctime>
#include <string>

class handshake_packet : public packet {
public:
    time_t timestamp = 0;

    // Per process: tells a reconnect of the same process from a fresh launch.
    uint64_t instance_id = 0;

    // Per connection: a reply for an older connection is ignored.
    uint32_t generation = 0;

    // Reply-only. The session and platform survived the blip; only the transport needs
    // re-arming.
    uint8_t session_alive = 0;

    // Fresh per connection, so a captured handshake cannot be replayed.
    uint64_t client_nonce = 0;
    std::string client_proof;
    std::string server_proof;

    // Reply-only, hex SHA-256 of the served certificate. The certificate never touches the
    // disk, so this is the only way the client can learn it; a change means a different
    // peer.
    std::string server_fingerprint;

    void encode(write_stream& stream) override;
    void decode(read_stream& stream) override;

    const char* get_name() override;
    unsigned char get_id() override;
};