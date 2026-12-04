#include "begin_session_handler.h"

#include <cstdint>

#include <plog/Log.h>

#include "common/protocol/packets/begin_session_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"
#include "../notification/notify_message_to_server_handler.h"

namespace {
	EOS_AntiCheatClient_EndSessionOptions make_end_options() {
		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		return options;
	}

	// Connection generation of the last BeginSession we handled. The first
	// BeginSession on a new connection is the client replaying the session that is
	// already running, not the game asking for a fresh one.
	uint32_t last_begin_generation = 0;
}

void begin_session_handler::handle(std::shared_ptr<packet> packet) {
	auto begin_session = std::static_pointer_cast<begin_session_packet>(packet);
	if (begin_session == nullptr) {
		PLOGE.printf("Empty begin-session packet");
		return;
	}

	// EOS_HAntiCheatClient is an integer handle; 0 is "no interface".
	const auto anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface == 0) {
		PLOGF.printf("Could not retrieve anticheat client interface");
		return;
	}

	EOS_AntiCheatClient_BeginSessionOptions options{};
	options.ApiVersion = begin_session->api_version;
	options.LocalUserId = begin_session->user_id;
	options.Mode = begin_session->mode;

	const auto generation = websocket_server::connection_generation();
	const bool first_on_connection = generation != last_begin_generation;
	last_begin_generation = generation;

	// The socket dropped but the game never tore its EAC client down, so the session
	// on this side is still the one it is talking to. Restarting it here would hand
	// the two halves different session keys and the challenge chain dies a few seconds
	// later, which EAC reports as an integrity timeout. Re-arm the outbound binding
	// and leave the session alone.
	if (first_on_connection && eos_anticheat::is_session_active()) {
		anticheat_notification::ensure_message_to_server_bound(anticheat_interface, EOS_ANTICHEATCLIENT_ADDNOTIFYMESSAGETOSERVER_API_LATEST);
		// The client is about to re-handshake on the new socket, so the idle interval
		// measured against the dead one is meaningless.
		websocket_server::note_session_boundary();
		PLOGI.printf("BeginSession replayed after reconnect, keeping the live AntiCheat session");
		return;
	}

	// Every other BeginSession on the wire is a fresh client session: the first
	// connect, or a world switch, where the game has already thrown its EAC client
	// state away by the time it gets here. Reusing the EAC-side session leaves the
	// two halves on different challenge state, which looks like success and then
	// stalls after a single message. End first so both sides start from the same
	// point.
	//
	// Most paths already ended the session before getting here (world switch via
	// end_session_handler), and an EndSession with nothing running only returns
	// NotConfigured, so check first instead of calling it blind.
	if (eos_anticheat::is_session_active()) {
		const auto end_result = eos_anticheat::end_session(anticheat_interface, make_end_options());
		if (end_result != EOS_Success) {
			PLOGD.printf("Pre-begin EndSession returned %d", end_result);
		}
	}

	auto begin_result = eos_anticheat::begin_session(anticheat_interface, options);
	if (begin_result == EOS_Success) {
		websocket_server::note_session_boundary();
		PLOGI.printf("AntiCheat session successfully began");
		return;
	}

	PLOGW.printf("BeginSession failed (%d). Trying EndSession -> BeginSession recovery", begin_result);
	const auto end_result = eos_anticheat::end_session(anticheat_interface, make_end_options());
	if (end_result != EOS_Success) {
		PLOGW.printf("Recovery EndSession returned %d", end_result);
	}

	begin_result = eos_anticheat::begin_session(anticheat_interface, options);
	if (begin_result == EOS_Success) {
		websocket_server::note_session_boundary();
		PLOGI.printf("AntiCheat session successfully recreated");
	} else {
		PLOGE.printf("Failed to begin AntiCheat session after recovery (begin=%d, end=%d)", begin_result, end_result);
	}
}