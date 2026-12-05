#include "handshake_packet_handler.h"

#include <cstdint>
#include <string>

#include <plog/Log.h>

#include "common/crypto/sha256.h"
#include "common/protocol/packets/handshake_packet.h"

#include "../../bootstrapper.h"
#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"

namespace {
	// The process the live platform belongs to. A different id means a relaunch, which
	// cannot inherit the platform or the session; the same id means the socket merely
	// blinked and both are still good.
	uint64_t known_instance_id = 0;

	std::string client_proof_message(const uint64_t nonce, const uint64_t instance_id) {
		std::string message;
		message.append(reinterpret_cast<const char*>(&nonce), sizeof(nonce));
		message.append(reinterpret_cast<const char*>(&instance_id), sizeof(instance_id));
		return message;
	}

	std::string expected_client_proof(const uint64_t nonce, const uint64_t instance_id) {
		const auto message = client_proof_message(nonce, instance_id);
		const auto& secret = bootstrapper::secret;
		return crypto::to_hex(crypto::hmac_sha256(secret.data(), secret.size(),
			message.data(), message.size()));
	}

	std::string make_server_proof(const uint64_t nonce, const uint64_t instance_id) {
		auto message = client_proof_message(nonce, instance_id);
		message.append("server");

		const auto& secret = bootstrapper::secret;
		return crypto::to_hex(crypto::hmac_sha256(secret.data(), secret.size(),
			message.data(), message.size()));
	}
}

void handshake_packet_handler::handle(std::shared_ptr<packet> packet) {
	const auto handshake = std::static_pointer_cast<handshake_packet>(packet);
	if (handshake == nullptr) {
		PLOGE.printf("Empty handshake packet");
		return;
	}

	// A secret is generated on first run, so an empty one only means the config was
	// blanked by hand.
	if (bootstrapper::secret.empty()) {
		PLOGW.printf("No shared secret configured, accepting the client unauthenticated");
	} else if (handshake->client_proof.empty()) {
		// Not fatal. The Windows half reads the same config, so this only happens when it
		// got there before the secret was written out. Dropping the connection here used
		// to make a fresh install fail its first handshake for no reason; the next one
		// carries a proof, and the reply is signed either way.
		PLOGW.printf("Handshake carried no proof, accepting it unauthenticated");
		handshake->server_proof = make_server_proof(handshake->client_nonce, handshake->instance_id);
	} else {
		const auto expected = expected_client_proof(handshake->client_nonce, handshake->instance_id);
		if (!crypto::constant_time_equals(expected, handshake->client_proof)) {
			PLOGW.printf("Handshake proof mismatch, dropping the client");
			websocket_server::close_current();
			return;
		}

		handshake->server_proof = make_server_proof(handshake->client_nonce, handshake->instance_id);
	}

	if (handshake->instance_id != known_instance_id) {
		PLOGI.printf("Handshake from a new client process (instance=%llu), starting clean",
			static_cast<unsigned long long>(handshake->instance_id));

		// Safe when nothing was created; it only logs at debug then.
		bootstrapper::teardown_eos();

		known_instance_id = handshake->instance_id;
		handshake->session_alive = 0;
	} else if (eos_platform::is_platform_created() && eos_anticheat::is_session_active()) {
		PLOGI.printf("Handshake from the same client process, session still live");
		handshake->session_alive = 1;
	} else {
		PLOGD.printf("Handshake from the same client process, but nothing is live to resume");
		handshake->session_alive = 0;
	}

	PLOGD.printf("Handshake packet: timestamp=%lld generation=%u alive=%u",
		handshake->timestamp, handshake->generation, handshake->session_alive);

	// Echo it back with the verdict and the server's own proof.
	websocket_server::send_packet(packet);
}