#pragma once

#include <hv/hssl.h>

#include <memory>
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

	// Shared secret and the generated certificate. Both are produced by the server half
	// and read from the shared config, so nothing here is user-supplied.
	std::string shared_secret;
	std::string ca_file;
	hssl_ctx_opt_t ssl_options{};

	websocket_client client;
	std::shared_ptr<packet_sender> sender;

public:
	emulator_client(std::string address, int http_port, std::string secret, std::string ca_file);

	void connect(int tcp_port);

	void send_packet(std::shared_ptr<packet> packet);

	const std::string& secret() const {
		return shared_secret;
	}

	// Whether a certificate was available to try. Fixed at construction.
	bool tls_available() const {
		return !ca_file.empty();
	}

	// Whether the transport is on TLS right now. Follows the client, because a failed
	// handshake falls back to plaintext and the HTTP endpoint has to follow it there.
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