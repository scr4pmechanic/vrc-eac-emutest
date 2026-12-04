#pragma once

#include <plog/Severity.h>

#include <optional>
#include <string>

class utils {
public:
	static void create_console();

	// Installs logging once per process. With allow_melon_loader the MelonLoader API is
	// used when it is the host; without it the console and a file beside the executable
	// are used unconditionally. Safe to call from DllMain.
	static void init_logging(const char* app_name, bool allow_melon_loader);

	// Forces a MelonLogger bind attempt and flushes anything held. Called from
	// EOS_Initialize and EOS_Platform_Create, which are guaranteed to run after the
	// Il2Cpp domain is up, so the startup burst goes through the loader rather than a
	// private file. No-op when the loader is not the host.
	static void bind_melon_logger();

	static void set_log_level(plog::Severity severity);

	static void sleep(unsigned int ms);

	// Directory holding the running executable, UTF-8, without a trailing separator.
	// Relative paths resolved against the process working directory break under Proton
	// and Steam, so anything the game has to find by name is opened through this.
	static std::string executable_directory();

	static std::optional<std::string> read_file(const std::string& path);

	static bool write_file(const std::string& path, const std::string& content);
};