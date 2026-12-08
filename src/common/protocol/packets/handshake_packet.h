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

    // Identifies the client process. A relaunch gets a new one, so the server can tell
    // a reconnect of the same process from a fresh launch and only tear down for the
    // latter.
    uint64_t instance_id = 0;

    // Per-connection counter. A reply for an older connection is ignored, so a slow
    // handshake answer cannot drive the session of the connection that replaced it.
    uint32_t generation = 0;

    // Reply-only. Set by the server: the session and platform survived the blip, so
    // only the transport binding needs re-arming.
    uint8_t session_alive = 0;

    // Fresh per connection, so a captured handshake cannot be replayed. The proofs are
    // hex HMAC-SHA256 over it, keyed with the shared secret.
    uint64_t client_nonce = 0;
    std::string client_proof;
    std::string server_proof;

    // Reply-only, hex SHA-256 of the certificate the listener is serving. The certificate
    // never touches the disk, so this is the only way the client can learn it. It is
    // stable for the life of the server process, so a change between reconnects means a
    // different peer rather than a rotation.
    std::string server_fingerprint;

    void encode(write_stream& stream) override;

    void decode(read_stream& stream) override;

    std::string get_name() override;

    unsigned char get_id() override;
};