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

	static void set_log_level(plog::Severity severity);

	static void sleep(unsigned int ms);

	static std::optional<std::string> read_file(const std::string& path);

	static void write_file(const std::string& path, const std::string& content);
};