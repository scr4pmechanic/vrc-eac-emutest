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

		// Chooses MelonLoader's sinks when it is the host, and allocates our own console
		// only when it is not. This replaces utils::create_console(), which both allocated
		// the window and called plog::init and would overwrite the appenders chosen here.
		win_logging::init("EOSSDK-Win64-Shipping");

		PLOGI.printf("Console Initialized");
	}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD fdwReason, LPVOID) {
	if (fdwReason == DLL_PROCESS_ATTACH && GetModuleHandleA(GAME_HANDLE_NAME) != nullptr) {
		init();
	}
	return TRUE;
}