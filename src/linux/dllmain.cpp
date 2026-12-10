#ifndef NOMINMAX
#define NOMINMAX
#endif
// winsock.h and winsock2.h cannot both be in; openssl/ssl.h pulls winsock2.h.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <plog/Log.h>
#include <tlhelp32.h>

#include <optional>
#include <string>
#include <thread>

#include "bootstrapper.h"
#include "common/constants.h"
#include "common/sys/exception_handler.hpp"
#include "common/utils.h"
#include "forwarding/forwarder.h"
#include "json.hpp"
#include "servers/websocket_server.h"

namespace {
	// Windows allows about 5 s after CTRL_CLOSE_EVENT before it kills the process, so the
	// fallback has to land inside that window rather than at the boundary.
	constexpr DWORD SHUTDOWN_GRACE_MS = 50;
	constexpr int SHUTDOWN_GRACE_STEPS = 40;
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;

	// Bumped when a default changes; see prepare_identity.
	constexpr int CONFIG_VERSION = 2;

	// This side is the server, so it owns server.json; the win half owns client.json.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		return dir.empty() ? "server.json" : dir + "\\server.json";
	}

	// An install from before the split has one config.json. Seed server.json from it once.
	void migrate_legacy_config(const std::string& directory) {
		if (utils::read_file(config_path()).has_value()) {
			return;
		}

		const auto legacy = utils::read_file(directory + "\\config.json");
		if (!legacy.has_value()) {
			return;
		}

		nlohmann::json parsed;
		try {
			parsed = nlohmann::json::parse(legacy.value());
		} catch (const std::exception& error) {
			PLOGE.printf("config.json is not valid JSON, not migrating: %s", error.what());
			return;
		}
		if (!parsed.is_object()) {
			return;
		}

		nlohmann::json server;
		for (const char* key : { "tcp", "http", "logger", "logging", "ports" }) {
			if (parsed.contains(key)) {
				server[key] = parsed[key];
			}
		}

		// A legacy `ip` was the dial address, so it becomes the bind and the first SAN name.
		if (parsed.contains("ip") && parsed["ip"].is_string()) {
			const auto ip = parsed["ip"].get<std::string>();
			server["bind"] = ip;
			server["names"] = nlohmann::json::array({ ip });
		}

		// TLS is the default; an old require_tls forces it on. Stamped, so the migration is
		// not repeated and a later explicit false sticks.
		server["tls"] = utils::read_bool(parsed, "require_tls", true)
			|| utils::read_bool(parsed, "tls", true);
		server["config_version"] = CONFIG_VERSION;

		if (utils::write_file(config_path(), server.dump(4))) {
			PLOGI.printf("Migrated config.json to server.json");
		}
	}

	// A killed session can leave the old game alive with 7777 still bound, and the new
	// instance then waits for a window that never appears.
	void terminate_stale_instances() {
		const DWORD self = GetCurrentProcessId();
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE) {
			return;
		}

		PROCESSENTRY32W entry{};
		entry.dwSize = sizeof(entry);

		int killed = 0;
		if (Process32FirstW(snapshot, &entry)) {
			do {
				if (entry.th32ProcessID == self || _wcsicmp(entry.szExeFile, L"VRChat.exe") != 0) {
					continue;
				}

				const HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
				if (process == nullptr) {
					continue;
				}

				PLOGW.printf("Terminating stale instance (pid %lu)", static_cast<unsigned long>(entry.th32ProcessID));
				TerminateProcess(process, 0);
				WaitForSingleObject(process, 3000);
				CloseHandle(process);
				++killed;
			} while (Process32NextW(snapshot, &entry));
		}
		CloseHandle(snapshot);

		if (killed > 0) {
			PLOGI.printf("Cleared %d stale instance(s)", killed);
		}
	}

	// Runs off the handler thread. TerminateProcess is only the fallback for a loop stuck
	// where the flag cannot reach.
	DWORD WINAPI shutdown_thread(LPVOID) {
		bootstrapper::request_shutdown();
		websocket_server::shutdown();

		for (int i = 0; i < SHUTDOWN_GRACE_STEPS && !bootstrapper::has_stopped(); ++i) {
			Sleep(SHUTDOWN_GRACE_MS);
		}

		if (!bootstrapper::has_stopped()) {
			PLOGE.printf("Main loop did not stop, terminating");
			utils::flush_logging();
			TerminateProcess(GetCurrentProcess(), 0);
		}
		return 0;
	}

	// Dummy_WinMain never returns, so nothing closes the listener on its own.
	BOOL WINAPI on_console_ctrl(const DWORD type) {
		if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT
			&& type != CTRL_LOGOFF_EVENT && type != CTRL_SHUTDOWN_EVENT) {
			return FALSE;
		}

		PLOGI.printf("Console closing, stopping the main loop");
		const HANDLE thread = CreateThread(nullptr, 0, shutdown_thread, nullptr, 0, nullptr);
		if (thread != nullptr) {
			CloseHandle(thread);
		}
		return TRUE;
	}

	// Writes a starter config and carries on with it, so a first run hooks in the same
	// launch instead of leaving the game up with no emulator behind it.
	void create_default_config() {
		const auto path = config_path();

		// Loopback by default: /task carries the VRChat auth token. A remote client needs
		// bind set to its own address or 0.0.0.0.
		nlohmann::json json;
		json["config_version"] = CONFIG_VERSION;
		json["bind"] = "127.0.0.1";
		json["names"] = nlohmann::json::array();
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["tls"] = true;
		json["strict_hook"] = true;
		json["terminate_stale"] = true;
		json["logger"] = "info";

		if (!utils::write_file(path, json.dump(4))) {
			PLOGE.printf("Could not write server.json to %s", path.c_str());
			return;
		}

		PLOGI.printf("Wrote a starter config to %s, using it for this launch", path.c_str());
		PLOGW.printf("bind=127.0.0.1 serves this host only; set it to an address or 0.0.0.0 for a remote client");
		PLOGW.printf("tls on means TLS only; list the address the client dials in names, or its certificate will not match");
	}
}

BOOL WINAPI DllMain(HINSTANCE, const DWORD fdwReason, LPVOID) {
	if (fdwReason == DLL_PROCESS_DETACH) {
		utils::shutdown_logging();
		return TRUE;
	}

	if (fdwReason != DLL_PROCESS_ATTACH) {
		return TRUE;
	}

	// Every process that loads this needs the real version.dll exports forwarded.
	forwarder::setup();

	if (GetModuleHandleA(GAME_HANDLE_NAME) == nullptr) {
		return TRUE;
	}

	exception_handler::init();

	// No loader is allowed here, so this always takes the standalone path.
	utils::init_logging("eac-emulator-linux", false, true);

	SetConsoleCtrlHandler(on_console_ctrl, TRUE);

	const auto directory = utils::executable_directory();
	if (!directory.empty()) {
		migrate_legacy_config(directory);
	}

	const auto path = config_path();
	std::optional<std::string> config = utils::read_file(path);
	if (!config.has_value()) {
		create_default_config();

		// Read it straight back rather than returning to the game.
		config = utils::read_file(path);
		if (!config.has_value()) {
			PLOGE.printf("server.json could not be created, the emulator cannot start");
			utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
			return TRUE;
		}
	}

	nlohmann::json json;
	try {
		json = nlohmann::json::parse(config.value());
	} catch (const std::exception& error) {
		PLOGE.printf("server.json is not valid JSON: %s", error.what());
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return TRUE;
	}

	if (!json.is_object()) {
		PLOGE.printf("server.json is not a JSON object");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return TRUE;
	}

	utils::set_log_level(utils::parse_severity(json));

	// After the config has been read, so the switch applies to this launch.
	if (utils::read_bool(json, "terminate_stale", true)) {
		terminate_stale_instances();
	}

	// read_port() rejects anything out of range, so these are always bindable.
	bootstrapper::main(utils::read_port(json, "tcp", 7777), utils::read_port(json, "http", 7778));

	return TRUE;
}