#pragma once

#include <hv/hssl.h>

#include <memory>
#include <mutex>
#include <string>

#include "common/api/request.h"
#include "common/api/response.h"
#include "common/protocol/packet.h"
#include "sock/packet_sender.h"
#include "sock/websocket_client.h"

class emulator_client {
	static inline emulator_client* instance;

	std::string address;
	int http_port;

	// Issued by the server in the handshake reply, held in memory only.
	mutable std::mutex secret_mutex;
	std::string shared_secret;

	// Hex SHA-256 of the certificate the server presented, from the first handshake reply
	// of the process. Compared on every reconnect.
	mutable std::mutex fingerprint_mutex;
	std::string server_fingerprint;

	hssl_ctx_opt_t ssl_options{};

	bool tls_enabled = false;
	bool plaintext_allowed = false;

	websocket_client client;
	std::shared_ptr<packet_sender> sender;

public:
	// plaintext_allowed only matters when use_tls is set: it is the probe's verdict, not a
	// user preference. The chain itself is never verified -- the secret and certificate
	// fingerprint both arrive in the handshake reply and the fingerprint is pinned on first
	// use instead (see connect()), so there is no ca_file/verify_peer to take here.
	emulator_client(std::string address, int http_port, std::string secret,
		bool use_tls, bool allow_plaintext);

	void connect(int tcp_port);

	void send_packet(std::shared_ptr<packet> packet);

	// A copy, so a caller can hold it across a rotation without racing the handshake.
	std::string secret() const {
		std::lock_guard lock(secret_mutex);
		return shared_secret;
	}

	void set_secret(const std::string& value) {
		std::lock_guard lock(secret_mutex);
		shared_secret = value;
	}

	// Called on a proof mismatch, so the next reconnect asks for a fresh secret.
	void clear_secret() {
		std::lock_guard lock(secret_mutex);
		shared_secret.clear();
	}

	// Empty until the first handshake reply of the process.
	std::string fingerprint() const {
		std::lock_guard lock(fingerprint_mutex);
		return server_fingerprint;
	}

	void set_fingerprint(const std::string& value) {
		std::lock_guard lock(fingerprint_mutex);
		server_fingerprint = value;
	}

	// Whether TLS was asked for at all. Fixed at construction.
	bool tls_available() const {
		return tls_enabled;
	}

	// Whether the transport is on TLS right now; the HTTP endpoint follows it.
	bool use_tls() const {
		return client.is_tls();
	}

	template <typename RES>
	std::shared_ptr<RES> send_request(std::shared_ptr<request> const& request) {
		return std::static_pointer_cast<RES>(_request(request));
	}

	static emulator_client* get_instance();

private:
	std::shared_ptr<response> _request(std::shared_ptr<request> const& request);
};