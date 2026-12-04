#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <common/utils.h>
#include <plog/Log.h>
#include <shlwapi.h>

#include <atomic>
#include <string>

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
	// game exit. Clearing this makes the loop fall out, which is the only path that lets
	// the process end at all.
	std::atomic<bool> running = true;

	// Set once the loop is behind us, so the shutdown thread can tell a real unwind from
	// a stuck loop instead of guessing at a sleep.
	std::atomic<bool> stopped = false;

	// hook_winmain is declared void in the header, so the outcome is left here for main
	// to read rather than changing the signature. Set from member scope, where the
	// private Dummy_WinMain is reachable unqualified.
	bool hook_installed = false;

	// 30 fps. Integer division truncates 33.33 to 33, which is the frame the loop wants.
	constexpr DWORD FRAME_MS = 1000 / 30;

	// Held on a fatal startup error so the message can be read. Timed when there is no
	// console, which is every loader-hosted launch.
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;

	// Without a transport nothing can reach the EAC backend, so the session, the outbound
	// binding and the platform all go. Keeping them running left the SDK ticking against
	// a dead socket for the whole outage and handed the next client a session whose peer
	// had already gone, which is what produced the integrity failures after a relaunch.
	// The next client replays EOS_Initialize and EOS_Platform_Create, so it rebuilds.
	void teardown_eos() {
		if (!eos_platform::is_platform_created()) {
			// The first connection of a launch often drops before Create has been
			// dispatched. There is nothing bound or created yet, so this is not a failure.
			PLOGD.printf("Client dropped before the platform was created, nothing to tear down");
			return;
		}

		anticheat_notification::clear_message_to_server_bound();

		const auto anticheat_interface = eos_platform::get_anticheat_client_interface();
		if (anticheat_interface != 0 && eos_anticheat::is_session_active()) {
			EOS_AntiCheatClient_EndSessionOptions options{};
			options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
			const auto result = eos_anticheat::end_session(anticheat_interface, options);
			if (result != EOS_Success) {
				PLOGD.printf("Teardown EndSession returned %d", result);
			}
		}

		eos_platform::release_platform();
		PLOGI.printf("Client gone, AntiCheat session and platform released");
	}

	void log_status(const bool connected) {
		PLOGD.printf("Status: connected=%d platform=%d session=%d",
			connected ? 1 : 0,
			eos_platform::is_platform_created() ? 1 : 0,
			eos_anticheat::is_session_active() ? 1 : 0);
	}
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
			teardown_eos();
		} else if (!was_connected && connected) {
			PLOGI.printf("Client connected, resuming EOS loop");
		}
		was_connected = connected;

		// Only transitions are logged; the repeating sample was pure volume.
		const bool nominal = connected
			&& eos_platform::is_platform_created()
			&& eos_anticheat::is_session_active();
		if (nominal != last_nominal) {
			last_nominal = nominal;
			log_status(connected);
		}

		Sleep(FRAME_MS);  // emulate 30 fps

		if (connected) {
			websocket_server::tick();
		}

		// The platform only exists while a client does, so this is idle during an outage
		// instead of pumping a session nobody can talk to.
		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}
	}

	stopped = true;
	PLOGI.printf("Main loop stopped, exiting");

	// ExitProcess rather than returning: it runs the atexit handlers and the DLL detach,
	// and it does not depend on Unity unwinding from a WinMain it never called itself.
	ExitProcess(0);
	return 0;
}

void bootstrapper::hook_winmain() {
	hook_installed = false;

	const auto init_result = MH_Initialize();
	if (init_result != MH_OK) {
		PLOGF.printf("MH_Initialize failed: %d", static_cast<int>(init_result));
		return;
	}

	const HMODULE unity_player = GetModuleHandleA("UnityPlayer.dll");
	if (unity_player == nullptr) {
		PLOGF.printf("Could not find UnityPlayer.dll");
		return;
	}

	void* unity_main = GetProcAddress(unity_player, "UnityMain");
	if (unity_main == nullptr) {
		PLOGF.printf("Could not resolve UnityMain");
		return;
	}
	PLOGD.printf("UnityPlayer.dll WinMain=%llx", reinterpret_cast<unsigned long long>(unity_main));

	void* original = nullptr;
	if (MH_CreateHook(unity_main, &Dummy_WinMain, &original) != MH_OK || MH_EnableHook(unity_main) != MH_OK) {
		PLOGF.printf("Failed to create hook of UnityMain");
		return;
	}

	PLOGI.printf("Created WinMain function hook");
	PLOGI.printf("Waiting for the main process...");
	hook_installed = true;
}

void bootstrapper::main(int tcp_port, int http_port) {
	// The parameters shadow the statics, so this has to run before they are read.
	bootstrapper::tcp_port = tcp_port;
	bootstrapper::http_port = http_port;

	const auto directory = utils::executable_directory();
	if (directory.empty()) {
		PLOGF.printf("Could not resolve the executable directory, cannot load the SDK");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}

	// LoadLibraryA resolves a relative path against the working directory. Under Proton
	// and Steam that is frequently not the game folder, so the old bare literal silently
	// failed to load anything.
	const std::string sdk_path = directory + "\\" + EOS_SDK_RELATIVE_PATH;
	if (LoadLibraryA(sdk_path.c_str()) == nullptr) {
		PLOGF.printf("Failed to load %s (error %lu)", sdk_path.c_str(), GetLastError());
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}
	PLOGD.printf("EOSSDK-Win64-Shipping.dll loaded");

	hook_winmain();

	// Returning used to leave the game running with no emulator and no explanation.
	if (!hook_installed) {
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
	}
}