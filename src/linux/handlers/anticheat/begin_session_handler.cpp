#include "begin_session_handler.h"

#include "common/protocol/packets/begin_session_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../notification/notify_message_to_server_handler.h"

namespace {
	EOS_AntiCheatClient_EndSessionOptions make_end_options() {
		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		return options;
	}
}

void begin_session_handler::handle(std::shared_ptr<packet> packet) {
	auto begin_session = std::static_pointer_cast<begin_session_packet>(packet);

	auto anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface == NULL) {
		PLOGF.printf("Could not retrieve anticheat client interface");
		return;
	}

	EOS_AntiCheatClient_BeginSessionOptions options{};
	options.ApiVersion = begin_session->api_version;
	options.LocalUserId = begin_session->user_id;
	options.Mode = begin_session->mode;

	// Every BeginSession on the wire is a fresh client session: either the first
	// connect or a replay after a transport drop, and the game's EAC client has
	// already thrown its session state away by the time it gets here. Reusing the
	// EAC-side session leaves the two halves on different challenge state, which
	// looks like success and then stalls after a single message. End first so both
	// sides start from the same point.
	//
	// Most paths already ended the session before getting here (world switch via
	// end_session_handler, abnormal shutdown via the bootstrapper), and an
	// EndSession with nothing running only returns NotConfigured, so check first
	// instead of calling it blind.
	if (eos_anticheat::is_session_active()) {
		const auto end_result = eos_anticheat::end_session(anticheat_interface, make_end_options());
		if (end_result != EOS_Success) {
			PLOGD.printf("Pre-begin EndSession returned %d", end_result);
		}
	}

	auto begin_result = eos_anticheat::begin_session(anticheat_interface, options);
	if (begin_result == EOS_Success) {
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
		PLOGI.printf("AntiCheat session successfully recreated");
	} else {
		PLOGE.printf("Failed to begin AntiCheat session after recovery (begin=%d, end=%d)", begin_result, end_result);
	}
}