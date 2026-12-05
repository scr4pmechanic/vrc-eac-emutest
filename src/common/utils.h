#pragma once

#include <optional>
#include <string>

#include <plog/Log.h>

class utils {
public:
	static bool has_console();

	// Installs logging once per process. The destination is chosen from the host:
	// a standalone host gets a console and its own file, a loader host gets neither
	// unless the caller asks for the file.
	static void init_logging(const char* app_name, bool allow_loader, bool file_with_loader);

	// Points libhv's logger at the plog sinks and turns off its own rotating file, so a
	// session produces one log instead of two interleaved ones with different clocks and
	// no shared ordering. Idempotent; call it again after anything that may have set
	// libhv's file logger back up.
	static void bind_libhv_logging();

	// Pushes the file sink to disk. Call before anything that ends the process without
	// running detach.
	static void flush_logging();

	// Stops the bridge and closes the sinks. Called on DLL detach.
	static void shutdown_logging();

	// Retries the plugin connection now instead of on the backoff. Called from
	// EOS_Initialize and EOS_Platform_Create. No-op unless the bridge was started.
	static void bind_log_bridge();

	static void set_log_level(plog::Severity severity);

	static void sleep(unsigned int ms);

	// Holds a fatal error on screen. A console blocks on a keypress, otherwise the wait
	// is timed. terminate ends the process when the wait is over; pass false to keep
	// running after it.
	static void wait_for_acknowledge(unsigned int seconds, bool terminate = true);

	static std::string executable_directory();

	static std::optional<std::string> read_file(const std::string& path);

	// Atomic: writes a sibling temporary file, flushes it, then renames over the target,
	// so a crash or a concurrent writer can never leave a truncated file behind.
	static bool write_file(const std::string& path, const std::string& content);
};