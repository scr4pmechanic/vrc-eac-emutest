#pragma once

#include <atomic>
#include <optional>
#include <string>

namespace log_state {
	enum class mode {
		// No loader. Own window, own file.
		standalone,
		// Loader present, no plugin yet. The bridge buffers; the file is optional.
		loader_file,
		// Loader present and plugin connected. Plugin only.
		loader_plugin,
	};

	inline std::atomic<mode> current{ mode::standalone };
	inline std::atomic<bool> initialised{ false };
	inline bool file_enabled = true;
	inline std::string path;

	// The bootstrap module is dobby.dll in 0.7 and MelonLoader.dll before it, and it may
	// not be mapped yet, so the filesystem answers as well.
	bool loader_present();

	// EACEMU_LOG_MODE forces a mode, the only way to test the plugin branch without one.
	std::optional<mode> forced();
}