#ifndef NOMINMAX
#define NOMINMAX
#endif
// winsock.h and winsock2.h cannot both be in. Windows.h pulls winsock.h unless this is
// set, and anything that includes openssl/ssl.h pulls winsock2.h.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <plog/Log.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cwchar>
#include <optional>
#include <string>
#include <thread>

#include "bootstrapper.h"
#include "common/constants.h"
#include "common/exception_handler.hpp"
#include "common/utils.h"
#include "forwarding/forwarder.h"
#include "json.hpp"
#include "servers/websocket_server.h"

namespace {
	constexpr DWORD SHUTDOWN_GRACE_MS = 100;
	constexpr int SHUTDOWN_GRACE_STEPS = 50;

	// How long a fatal startup problem is held before the process ends. Only used when
	// there is no console to wait on.
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;

	// This side is the server, so it owns server.json. The Windows half owns client.json
	// and they no longer share a file: a bind address and a dial address are different
	// things, and one of them being rewritten by the other half is how they diverged.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "server.json";
		}
		return dir + "\\server.json";
	}

	// Accept both the flat shape and the nested ports object an older config may carry.
	int read_port(const nlohmann::json& config, const char* flat_key, const char* nested_key, int fallback) {
		if (config.contains(flat_key) && config[flat_key].is_number()) {
			return config[flat_key].get<int>();
		}

		if (config.contains("ports") && config["ports"].is_object()
			&& config["ports"].contains(nested_key) && config["ports"][nested_key].is_number()) {
			return config["ports"][nested_key].get<int>();
		}

		return fallback;
	}

	plog::Severity parse_severity(const nlohmann::json& config) {
		const nlohmann::json* value = nullptr;
		if (config.contains("logging")) {
			value = &config["logging"];
		} else if (config.contains("logger")) {
			value = &config["logger"];
		} else {
			return plog::info;
		}

		if (value->is_boolean()) {
			return value->get<bool>() ? plog::debug : plog::none;
		}
		if (!value->is_string()) {
			return plog::info;
		}

		const auto level = value->get<std::string>();
		if (level == "verbose") {
			return plog::verbose;
		}
		if (level == "debug") {
			return plog::debug;
		}
		if (level == "info") {
			return plog::info;
		}
		if (level == "warning") {
			return plog::warning;
		}
		if (level == "error") {
			return plog::error;
		}
		return plog::none;
	}

	// An install from before the split has one config.json. Seed server.json from it once
	// so the settings survive, then leave the old file alone as a reference.
	void migrate_legacy_config(const std::string& directory) {
		const auto legacy_path = directory + "\\config.json";
		if (utils::read_file(config_path()).has_value()) {
			return;
		}

		const auto legacy = utils::read_file(legacy_path);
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
		// A legacy `ip` was the dial address, so it becomes the bind and the first SAN
		// name. Binding loopback while ip pointed elsewhere is what made a working client
		// config unreachable.
		if (parsed.contains("ip") && parsed["ip"].is_string()) {
			const auto ip = parsed["ip"].get<std::string>();
			server["bind"] = ip;
			server["names"] = nlohmann::json::array({ ip });
		}

		// tls is the only switch now. An old require_tls folds into it: either one being
		// set means the transport is TLS-only.
		const bool legacy_require = parsed.contains("require_tls") && parsed["require_tls"].is_boolean()
			&& parsed["require_tls"].get<bool>();
		const bool tls = legacy_require
			|| (parsed.contains("tls") && parsed["tls"].is_boolean() && parsed["tls"].get<bool>());
		server["tls"] = tls;

		if (utils::write_file(config_path(), server.dump(4))) {
			PLOGI.printf("Migrated config.json to server.json");
		}
	}

	// A killed session can leave the old game alive with 7777 still bound, and the new
	// instance then sits in wait_for_connection() with no window ever appearing. Clear
	// the old one instead of asking for a reboot.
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

	// Runs off the handler thread. The loop is told to stop and the listener is closed;
	// the loop then exits the process itself. TerminateProcess is only the fallback for a
	// loop that is stuck somewhere the flag cannot reach.
	DWORD WINAPI shutdown_thread(LPVOID) {
		bootstrapper::request_shutdown();
		websocket_server::shutdown();

		// The loop ticks at 30 fps, so leaving takes a frame at most unless it is stuck.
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

	// Dummy_WinMain never returns, so nothing closes the listener on its own. This side
	// always owns a console, so the window is how a session is stopped.
	BOOL WINAPI on_console_ctrl(const DWORD type) {
		if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT
			&& type != CTRL_LOGOFF_EVENT && type != CTRL_SHUTDOWN_EVENT) {
			return FALSE;
		}

		PLOGI.printf("Console closing, stopping the main loop");
		CloseHandle(CreateThread(nullptr, 0, shutdown_thread, nullptr, 0, nullptr));
		return TRUE;
	}

	// Writes a starter config. Nothing waits afterwards: the values are complete and
	// valid, and the caller reads the file back and carries on, so a first run hooks in
	// the same launch instead of leaving the game up with no emulator behind it.
	void create_default_config() {
		const auto path = config_path();

		nlohmann::json json;
		json["bind"] = "0.0.0.0";
		json["names"] = nlohmann::json::array();
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["tls"] = false;
		json["strict_hook"] = true;
		json["terminate_stale"] = true;
		json["logger"] = "info";

		if (!utils::write_file(path, json.dump(4))) {
			PLOGE.printf("Could not write server.json to %s", path.c_str());
			return;
		}

		PLOGI.printf("Wrote a starter config to %s, using it for this launch", path.c_str());
		PLOGW.printf("bind=0.0.0.0 serves every interface; set 127.0.0.1 to restrict it to this host");
		PLOGW.printf("tls on means TLS only; list the address the client dials in names, or its certificate will not match");
	}

	bool read_switch(const nlohmann::json& config, const char* key, const bool fallback) {
		if (config.contains(key) && config[key].is_boolean()) {
			return config[key].get<bool>();
		}
		return fallback;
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

	// Every process that loads this needs the real version.dll exports forwarded, not
	// just the game.
	forwarder::setup();

	if (GetModuleHandleA(GAME_HANDLE_NAME) == nullptr) {
		return TRUE;
	}

	exception_handler::init();

	// No loader is allowed here. This side runs with nothing but version.dll and the
	// launch script, so it always takes the standalone path: own console, own file, and
	// no bridge thread doing Il2Cpp lookups for a loader that is not part of it.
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

		// Read it straight back rather than returning to the game. A restart here only
		// cost a relaunch and a running game with no emulator in the meantime.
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

	utils::set_log_level(parse_severity(json));

	// After the config has been read, so the switch applies to this launch rather than to
	// a guess made before it.
	if (read_switch(json, "terminate_stale", true)) {
		terminate_stale_instances();
	}

	bootstrapper::main(read_port(json, "tcp", "tcp", 7777), read_port(json, "http", "http", 7778));

	return TRUE;
}