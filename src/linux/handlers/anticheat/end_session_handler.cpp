#include "end_session_handler.h"

#include <plog/Log.h>

#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packets/end_session_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"

void end_session_handler::handle(std::shared_ptr<packet>) {
	const auto anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface == 0) {
		// Shutdown and an already-ended session both land here. Not an error, but the
		// boundary still has to be noted so the liveness clock stops.
		PLOGD.printf("EndSession with no anticheat interface, nothing to end");
		websocket_server::note_session_boundary();
		return;
	}

	EOS_AntiCheatClient_EndSessionOptions options{};
	options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;

	const auto result = eos_anticheat::end_session(anticheat_interface, options);
	if (result == EOS_Success) {
		PLOGI.printf("AntiCheat session successfully ended");
	} else if (result == EOS_NotConfigured) {
		// Nothing was running. Shutdown, world switch and an abnormal exit all land
		// here after the session already ended, and it is not an error.
		PLOGD.printf("EndSession skipped, no session is active");
	} else {
		PLOGE.printf("Failed to end AntiCheat session (result=%d)", result);
	}

	// Stop the liveness clock until the next begin, so the switch gap is not measured
	// against the session that just ended.
	websocket_server::note_session_boundary();
}