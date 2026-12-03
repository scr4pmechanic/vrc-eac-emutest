#include <Windows.h>
#include <plog/Log.h>

#include <cstdio>
#include <optional>
#include <string>

#include "bootstrapper.h"
#include "common/constants.h"
#include "common/exception_handler.hpp"
#include "common/utils.h"
#include "forwarding/forwarder.h"
#include "json.hpp"

namespace {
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
}

BOOL WINAPI DllMain(HINSTANCE, DWORD fdwReason, LPVOID) {
	forwarder::setup();

	bool isRunningOnGameProcess = GetModuleHandleA(GAME_HANDLE_NAME) != nullptr;
	if (fdwReason != DLL_PROCESS_ATTACH || !isRunningOnGameProcess) {
		return TRUE;
	}
	exception_handler::init();

	utils::init_logging("eac-emulator-linux", false);
	printf("Console Initialized\n");

	std::optional<std::string> config = utils::read_file("config.json");
	if (!config.has_value()) {
		nlohmann::json json;
		json["ip"] = "192.168.XXX.XXX";
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["logger"] = "debug";
		utils::write_file("config.json", json.dump(4));

		printf("\n\r\n\r");
		printf("+========================================================+\n\r");
		printf("|        Configuration file has been generated!          |\n\r");
		printf("| Edit the config.json file and restart the application. |\n\r");
		printf("+========================================================+\n\r");
		system("pause");
		exit(1);
	}

	nlohmann::json json = nlohmann::json::parse(config.value());
	utils::set_log_level(parse_severity(json));
	bootstrapper::main(read_port(json, "tcp", "tcp", 7777), read_port(json, "http", "http", 7778));

	return TRUE;
}