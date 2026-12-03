#pragma once

namespace win_logging {
	// Installs the sinks for the current host. Thin wrapper over utils::init_logging.
	void init(const char* app_name);
}