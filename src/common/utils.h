#pragma once

#include <plog/Severity.h>

#include <optional>
#include <string>

class utils {
public:
	static bool has_console();

	// Installs logging once per process. The destination is chosen from the host:
	//
	//  * allow_loader false          - own console window plus a file beside the
	//                                  executable, unconditionally
	//  * allow_loader true, no loader - the same
	//  * allow_loader true, loader    - no window at all; the log plugin, and a file
	//                                  beside the executable only if file_with_loader
	//
	// allow_loader is false for the Linux side, which runs with nothing but version.dll
	// and the launch script and has no loader to talk to. Windows passes true.
	//
	// file_with_loader is false on the Windows side: with a loader there the plugin is
	// the destination and a standalone file would only be clutter next to Latest.log.
	//
	// Safe to call from DllMain: it does no work on the calling thread beyond allocating
	// the console in the standalone case.
	static void init_logging(const char* app_name, bool allow_loader, bool file_with_loader);

	// Points libhv's logger at the plog sinks and turns off its own rotating file, so a
	// session produces one log instead of two interleaved ones with different clocks and
	// no shared ordering. Idempotent; call it again after anything that may have set
	// libhv's file logger back up.
	static void bind_libhv_logging();

	// Stops the bridge and closes the sinks. Called on DLL detach.
	static void shutdown_logging();

	// Retries the plugin connection now instead of on the backoff. Called from
	// EOS_Initialize and EOS_Platform_Create. No-op unless the bridge was started.
	static void bind_log_bridge();

	static void set_log_level(plog::Severity severity);

	static void sleep(unsigned int ms);

	// Acknowledges a fatal startup problem without hanging. With a console it waits for a
	// keypress; without one it waits `seconds` and then ends the process, so a windowless
	// launch does not sit on a dead config forever.
	static void wait_for_acknowledge(unsigned int seconds);

	// Directory holding the running executable, UTF-8, without a trailing separator.
	// Relative paths resolved against the process working directory break under Proton
	// and Steam, so anything the game has to find by name is opened through this.
	static std::string executable_directory();

	static std::optional<std::string> read_file(const std::string& path);

	static bool write_file(const std::string& path, const std::string& content);
};