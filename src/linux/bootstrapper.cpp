#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <plog/Log.h>
#include <shlwapi.h>

#include <atomic>

#include "api/api_handler_registry.h"
#include "common/eos/eos_anticheat_types.h"
#include "eos/eos.h"
#include "eos/eos_anticheat.h"
#include "eos/eos_platform.h"
#include "handlers/handler_registry.h"
#include "handlers/notification/notify_message_to_server_handler.h"
#include "servers/http_server.h"
#include "servers/websocket_server.h"

namespace {
	// Dummy_WinMain never returns on its own, so a console close had no way to let the
	// game exit. Clearing this makes the loop fall out and WinMain return, which is the
	// only path that lets Proton tear the prefix down normally.
	std::atomic<bool> running = true;

	// Set once the loop is behind us. The shutdown thread waits on this instead of
	// guessing at a sleep, so it can tell a real unwind from a stuck loop.
	std::atomic<bool> stopped = false;
}

void bootstrapper::request_shutdown() {
	running = false;
}

bool bootstrapper::is_running() {
	return running.load();
}

bool bootstrapper::has_stopped() {
	return stopped.load();
}

int bootstrapper::Dummy_WinMain() {
	handler_registry::init();
	api_handler_registry::init();

	// HTTP first: launch() blocks in wait_for_connection(), so starting it afterwards
	// left the login endpoint down until the first websocket client showed up.
	http_server::run(http_port);
	websocket_server::launch(tcp_port);

	bool was_connected = false;
	bool last_nominal = true;

	while (running.load()) {
		const bool connected = websocket_server::has_connection();

		if (was_connected && !connected) {
			// Falling edge only. The game's EAC client keeps its session across a
			// transport drop, so the session must NOT be ended here: ending the SDK half
			// leaves the two halves on different session keys, the challenge chain dies a
			// few seconds later, and EAC reports an integrity timeout. Unbind so nothing
			// late targets the dead transport, and let begin_session_handler keep the
			// session when the client replays its BeginSession on reconnect.
			if (!eos_platform::is_platform_created()) {
				// The first connection of a launch often drops before Create has been
				// dispatched. There is nothing bound yet, so this is not a failure.
				PLOGD.printf("Client dropped before the platform was created, nothing to unbind");
			} else {
				anticheat_notification::clear_message_to_server_bound();
				// A tunnel drop, not a shutdown: the client is still running and replays
				// its BeginSession on reconnect. The websocket layer logged the close.
				PLOGD.printf("Transport dropped, AntiCheat session kept alive");
			}
		}

		if (!was_connected && connected) {
			PLOGI.printf("Client connected, resuming EOS loop");
		}
		was_connected = connected;

		// Only transitions are logged; the repeating sample was pure volume.
		const bool nominal = connected
			&& eos_platform::is_platform_created()
			&& eos_anticheat::is_session_active();
		if (nominal != last_nominal) {
			last_nominal = nominal;
			PLOGD.printf("Status: connected=%d platform=%d session=%d",
				connected ? 1 : 0,
				eos_platform::is_platform_created() ? 1 : 0,
				eos_anticheat::is_session_active() ? 1 : 0);
		}

		Sleep(1000 / 30);  // emulate 30 fps

		if (connected) {
			websocket_server::tick();
		}

		// Keep ticking the platform through the outage. Blocking in
		// wait_for_connection() starved EOS of ticks for the entire disconnect, so its
		// messaging stack timed out and came back in a storm of failed handshakes.
		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}
	}

	stopped = true;
	PLOGI.printf("Main loop stopped, returning from WinMain");
	return 0;
}

void bootstrapper::hook_winmain() {
	MH_Initialize();

	HMODULE unityPlayerHandle = GetModuleHandleA("UnityPlayer.dll");
	if (unityPlayerHandle == nullptr) {
		PLOGF.printf("Could not find UnityPlayer.dll");
		return;
	}

	void* unityMain = GetProcAddress(unityPlayerHandle, "UnityMain");
	if (unityMain == nullptr) {
		PLOGF.printf("Could not resolve UnityMain");
		return;
	}
	PLOGD.printf("UnityPlayer.dll WinMain=%llx", reinterpret_cast<unsigned long long>(unityMain));

	void* originalFunc;
	if (MH_CreateHook(unityMain, &Dummy_WinMain, &originalFunc) != MH_OK || MH_EnableHook(unityMain) != MH_OK) {
		PLOGF.printf("Failed to create hook of UnityMain");
		return;
	}
	PLOGI.printf("Created WinMain function hook");
	PLOGI.printf("Waiting for the main process...");
}

void bootstrapper::main(int tcp_port, int http_port) {
	bootstrapper::tcp_port = tcp_port;
	bootstrapper::http_port = http_port;

	if (LoadLibraryA(EOS_SDK_PATH) == nullptr) {
		PLOGF.printf("Failed to perform LoadLibraryA EOSSDK-Win64-Shipping.dll!");
		return;
	}
	PLOGD.printf("EOSSDK-Win64-Shipping.dll Loaded");

	hook_winmain();
}