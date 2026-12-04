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

	// Connection generation of the last BeginSession we handled. A BeginSession that
	// opens a new generation is either the client replaying after a transport drop or
	// the game asking again while the previous session is still live on this side.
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

	if (first_on_connection) {
		PLOGI.printf("BeginSession on a fresh connection, restarting the AntiCheat session");
	}

	// Both cases fall through to the same end-then-begin. A world switch already ended
	// the session before getting here, so the guard is false and the begin runs straight
	// away. A reconnect leaves the session live, but the EAC backend dropped the socket
	// with it, so the local session is stale: keeping it leaves the two halves on
	// different challenge state and the chain dies after a single message. Replace it.
	//
	// An EndSession with nothing running only returns NotConfigured, so check first
	// instead of calling it blind.
	if (eos_anticheat::is_session_active()) {
		const auto end_result = eos_anticheat::end_session(anticheat_interface, make_end_options());
		if (end_result != EOS_Success) {
			PLOGD.printf("Pre-begin EndSession returned %d", end_result);
		}
	}

	// begin_session binds AddNotifyMessageToServer itself, before asking the SDK.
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