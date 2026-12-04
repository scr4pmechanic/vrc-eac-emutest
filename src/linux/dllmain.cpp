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

	// Shares config.json with the Windows-side DLL, which writes a nested ports object.
	// Accept both shapes so either side can create the file first.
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
			return plog::debug;
		}

		if (value->is_boolean()) {
			return value->get<bool>() ? plog::debug : plog::none;
		}
		if (!value->is_string()) {
			return plog::debug;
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
			TerminateProcess(GetCurrentProcess(), 0);
		}
		return 0;
	}

	// Dummy_WinMain never returns, so nothing closes the listener on its own.
	BOOL WINAPI on_console_ctrl(DWORD type) {
		if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT
			&& type != CTRL_LOGOFF_EVENT && type != CTRL_SHUTDOWN_EVENT) {
			return FALSE;
		}

		PLOGI.printf("Console closing, stopping the main loop");
		CloseHandle(CreateThread(nullptr, 0, shutdown_thread, nullptr, 0, nullptr));
		return TRUE;
	}

	// Both exit() and system("pause") run under the loader lock when called from
	// DllMain. Waiting on a detached thread avoids both: the process keeps loading and
	// dies when the user acknowledges.
	void wait_for_key_and_exit(const int code) {
		std::thread([code] {
			std::getchar();
			TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
		}).detach();
	}

	void print_config_banner() {
		printf("\n\r\n\r");
		printf("+========================================================+\n\r");
		printf("|        Configuration file has been generated!          |\n\r");
		printf("| Edit the config.json file and restart the application. |\n\r");
		printf("+========================================================+\n\r");
	}

	// Writes a starter config and parks the process until the user has edited it.
	void create_default_config() {
		nlohmann::json json;
		json["ip"] = "192.168.XXX.XXX";
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["logger"] = "debug";

		if (!utils::write_file("config.json", json.dump(4))) {
			PLOGE.printf("Could not write config.json");
		}

		print_config_banner();
		wait_for_key_and_exit(1);
	}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD fdwReason, LPVOID) {
	forwarder::setup();

	const bool on_game_process = GetModuleHandleA(GAME_HANDLE_NAME) != nullptr;
	if (fdwReason != DLL_PROCESS_ATTACH || !on_game_process) {
		return TRUE;
	}

	exception_handler::init();

	utils::init_logging("eac-emulator-linux", false);
	printf("Console Initialized\n");

	SetConsoleCtrlHandler(on_console_ctrl, TRUE);

	std::optional<std::string> config = utils::read_file("config.json");
	if (!config.has_value()) {
		create_default_config();
		return TRUE;
	}

	nlohmann::json json;
	try {
		json = nlohmann::json::parse(config.value());
	} catch (const std::exception& error) {
		PLOGE.printf("config.json is not valid JSON: %s", error.what());
		printf("\n\rconfig.json is not valid JSON: %s\n\r", error.what());
		wait_for_key_and_exit(1);
		return TRUE;
	}

	if (!json.is_object()) {
		PLOGE.printf("config.json is not a JSON object");
		wait_for_key_and_exit(1);
		return TRUE;
	}

	utils::set_log_level(parse_severity(json));

	terminate_stale_instances();
	bootstrapper::main(read_port(json, "tcp", "tcp", 7777), read_port(json, "http", "http", 7778));

	return TRUE;
}