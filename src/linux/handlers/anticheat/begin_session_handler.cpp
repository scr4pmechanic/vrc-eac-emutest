#include "begin_session_handler.h"

#include <chrono>
#include <cstdint>

#include <plog/Log.h>

#include "common/protocol/packets/begin_session_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"
#include "../notification/notify_message_to_server_handler.h"

namespace {
	// Begin arrives over the websocket and the platform is built from the replay that
	// precedes it, so the two genuinely race. VRChat gives up on the request and tears the
	// session down if the begin never lands, so this is bounded rather than fatal.
	constexpr auto PLATFORM_WAIT = std::chrono::seconds(10);

	EOS_AntiCheatClient_EndSessionOptions make_end_options() {
		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		return options;
	}

	// Connection generation of the last BeginSession we handled. A begin that arrives on a
	// new generation is either the client replaying after a transport drop or the game
	// asking again while the previous session is still live on this side.
	uint32_t last_begin_generation = 0;
}

void begin_session_handler::handle(std::shared_ptr<packet> packet) {
	auto begin_session = std::static_pointer_cast<begin_session_packet>(packet);

	// EOS_HAntiCheatClient is an integer handle; 0 is "no interface".
	EOS_HAntiCheatClient anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface == 0) {
		PLOGW.printf("Anticheat client interface unavailable during BeginSession, waiting up to %llds for platform creation",
			static_cast<long long>(PLATFORM_WAIT.count()));

		if (!eos_platform::wait_for_platform_created(PLATFORM_WAIT)) {
			PLOGE.printf("Platform was still not created after waiting, BeginSession dropped");
			return;
		}

		anticheat_interface = eos_platform::get_anticheat_client_interface();
	}

	if (anticheat_interface == 0) {
		PLOGE.printf("Anticheat client interface is still unavailable after waiting");
		return;
	}

	EOS_AntiCheatClient_BeginSessionOptions options{};
	options.ApiVersion = begin_session->api_version;
	options.LocalUserId = begin_session->user_id;
	options.Mode = begin_session->mode;

	// The first point where the client names the account it is playing as.
	PLOGI.printf("BeginSession requested: local_user_id=%llu mode=%d generation=%u",
		static_cast<unsigned long long>(begin_session->user_id),
		static_cast<int>(begin_session->mode),
		websocket_server::connection_generation());

	const auto generation = websocket_server::connection_generation();
	const bool same_connection = generation == last_begin_generation;
	last_begin_generation = generation;

	// A transport drop bumps the generation and leaves the local session stale, so only a
	// begin on the same connection can ride an existing session. A world switch ends first
	// and arrives here with nothing active, falling through to a plain begin.
	if (same_connection && eos_anticheat::is_session_active()) {
		websocket_server::note_session_boundary();
		PLOGI.printf("BeginSession on a live session, keeping it");
		return;
	}

	// Stale after a reconnect: replace it, or the two halves end up on different challenge
	// state and the chain dies after a single message.
	if (eos_anticheat::is_session_active()) {
		PLOGI.printf("BeginSession after a reconnect, replacing the stale session");
		const auto end_result = eos_anticheat::end_session(anticheat_interface, make_end_options());
		if (end_result != EOS_Success) {
			PLOGD.printf("Pre-begin EndSession returned %d", end_result);
		}
	}

	// begin_session binds AddNotifyMessageToServer itself, before asking the SDK.
	auto begin_result = eos_anticheat::begin_session(anticheat_interface, options);
	if (begin_result == EOS_Success) {
		websocket_server::note_session_boundary();
		PLOGI.printf("AntiCheat session successfully began for local_user_id=%llu",
			static_cast<unsigned long long>(begin_session->user_id));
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