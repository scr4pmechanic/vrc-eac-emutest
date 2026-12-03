#pragma once

namespace win_logging {
	// True when the host process is MelonLoader-managed. Checks the loaded module
	// first, then the install directory next to the game executable.
	bool is_melon_loader();

	// Installs the log sinks for the current host. With MelonLoader present this
	// writes into MelonLoader\Logs and mirrors to its console; otherwise it allocates
	// its own window and writes beside the game. Safe to call once from DllMain.
	void init(const char* app_name);
}