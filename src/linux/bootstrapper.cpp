#include "bootstrapper.h"

#include <chrono>

#include <MinHook.h>
#include <common/constants.h>
#include <plog/Formatters/TxtFormatter.h>
#include <plog/Log.h>
#include <shlwapi.h>

#include "api/api_handler_registry.h"
#include "common/eos/eos_anticheat_types.h"
#include "eos/eos.h"
#include "eos/eos_anticheat.h"
#include "eos/eos_platform.h"
#include "handlers/handler_registry.h"
#include "servers/http_server.h"
#include "servers/websocket_server.h"

int bootstrapper::Dummy_WinMain() {
	handler_registry::init();
	api_handler_registry::init();

	websocket_server::launch(tcp_port);
	http_server::run(http_port);

	bool was_connected = false;
	auto last_status = std::chrono::steady_clock::now();

	while (true) {
		const bool connected = websocket_server::has_connection();

		if (was_connected && !connected) {
			// Falling edge only. The transport is gone, so the session is dead and has
			// to be ended once here rather than on every iteration.
			if (!eos_platform::is_platform_created()) {
				// The first connection of a launch often drops before Create has been
				// dispatched. There is no session yet, so this is not a failure.
				PLOGW.printf("Client dropped before the platform was created, nothing to end");
			} else {
				auto anticheat_interface = eos_platform::get_anticheat_client_interface();

				if (anticheat_interface == NULL) {
					PLOGW.printf("Could not retrieve anticheat client interface");
				} else {
					EOS_AntiCheatClient_EndSessionOptions options{};
					options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
					auto result = eos_anticheat::end_session(anticheat_interface, options);

					if (result == EOS_Success) {
						PLOGI.printf("Abnormal client shutdown detected, AntiCheat session automatically ended");
					} else if (result != EOS_NotConfigured) {
						PLOGE.printf("Abnormal client shutdown detected, but failed to automatically end AntiCheat session (result=%d)", result);
					}
				}
			}
		}

		if (!was_connected && connected) {
			PLOGI.printf("Client reconnected. Resuming EOS loop");
		}
		was_connected = connected;

		// Pacing messages no longer log per packet, so a periodic summary keeps the
		// log useful without the per-tick noise.
		const auto now = std::chrono::steady_clock::now();
		if (now - last_status >= std::chrono::seconds(30)) {
			last_status = now;
			PLOGI.printf("Status: connected=%d eos=%d platform=%d",
				connected ? 1 : 0,
				eos::is_eos_initialized() ? 1 : 0,
				eos_platform::is_platform_created() ? 1 : 0);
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
}

void bootstrapper::hook_winmain() {
	MH_Initialize();

	HMODULE unityPlayerHandle = GetModuleHandleA("UnityPlayer.dll");
	void* unityMain = GetProcAddress(unityPlayerHandle, "UnityMain");
	PLOGD.printf("UnityPlayer.dll WinMain=%llx", unityMain);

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