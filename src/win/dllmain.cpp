#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <plog/Log.h>

#include "common/constants.h"
#include "common/exception_handler.hpp"
#include "common/utils.h"
#include "emulator_client.h"
#include "json.hpp"
#include "logging.h"

namespace {
	void init() {
		exception_handler::init();

		// Chooses the destination from the host. With MelonLoader installed this must not
		// allocate a window, so nothing here may call AllocConsole on its own. The file is
		// left off in that case: the plugin is the destination, and Latest.log already
		// holds the session.
		win_logging::init("EOSSDK-Win64-Shipping");

		PLOGI.printf("EOSSDK loaded, logging installed");
	}
}

BOOL WINAPI DllMain(HINSTANCE, const DWORD fdwReason, LPVOID) {
	if (fdwReason == DLL_PROCESS_DETACH) {
		utils::shutdown_logging();
		return TRUE;
	}

	if (fdwReason != DLL_PROCESS_ATTACH || GetModuleHandleA(GAME_HANDLE_NAME) == nullptr) {
		return TRUE;
	}

	init();
	return TRUE;
}