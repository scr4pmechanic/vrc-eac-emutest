#include "handshake_packet_handler.h"

#include <cstdint>
#include <string>

#include <plog/Log.h>

#include "common/crypto/sha256.h"
#include "common/protocol/packets/handshake_packet.h"
#include "common/tls/self_signed_cert.h"

#include "../../bootstrapper.h"
#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"

namespace {
	// The process the live platform belongs to. A different id means a relaunch, which
	// cannot inherit the platform or the session; the same id means the socket merely
	// blinked and both are still good.
	uint64_t known_instance_id = 0;

	std::string expected_client_proof(const std::string& secret, const uint64_t nonce,
		const uint64_t instance_id) {
		return crypto::proof_hex(secret, crypto::proof_message(nonce, instance_id));
	}

	std::string make_server_proof(const std::string& secret, const uint64_t nonce,
		const uint64_t instance_id) {
		return crypto::proof_hex(secret, crypto::server_proof_message(nonce, instance_id));
	}
}

void handshake_packet_handler::handle(std::shared_ptr<packet> packet) {
	const auto handshake = std::static_pointer_cast<handshake_packet>(packet);

	// The new-process branch runs first and tears down, which also clears the secret.
	// Authenticating before it would issue a value that the teardown then wipes.
	if (handshake->instance_id != known_instance_id) {
		PLOGI.printf("Handshake from a new client process (instance=%llu), starting clean",
			static_cast<unsigned long long>(handshake->instance_id));

		// Safe when nothing was created; it only logs at debug then. The platform itself
		// is left alone: this process replayed EOS_Initialize and EOS_Platform_Create
		// already, and both skip while one exists, so releasing it would leave nothing to
		// rebuild it.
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

	// The secret lives in memory for the life of the session. The client has none on its
	// first connection, and loses it on a restart, so an absent one on either side means
	// this is the moment to mint a new one and hand it back. The reply's proof slot
	// carries the raw secret in that case, which the client can tell apart because it
	// knows whether it sent a proof.
	const auto secret = bootstrapper::current_secret();

	if (secret.empty() || handshake->client_proof.empty()) {
		bootstrapper::rotate_secret();
		handshake->server_proof = bootstrapper::current_secret();
		PLOGI.printf("Issued a session secret to the client");
	} else {
		const auto expected = expected_client_proof(secret, handshake->client_nonce, handshake->instance_id);
		if (!crypto::constant_time_equals(expected, handshake->client_proof)) {
			PLOGW.printf("Handshake proof mismatch, dropping the client");
			websocket_server::close_current();
			return;
		}

		handshake->server_proof = make_server_proof(secret, handshake->client_nonce, handshake->instance_id);
	}

	// Sent on every reply, so the client can tell the listener it started with from the one
	// it is talking to now.
	handshake->server_fingerprint = tls::fingerprint(bootstrapper::material);

	PLOGD.printf("Handshake packet: timestamp=%lld generation=%u alive=%u",
		handshake->timestamp, handshake->generation, handshake->session_alive);

	// Echo it back with the verdict and either the proof or the new secret.
	websocket_server::send_packet(packet);
}