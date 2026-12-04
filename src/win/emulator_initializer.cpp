#include "emulator_initializer.h"

#include <optional>
#include <string>
#include <vector>

#include "common/tls/self_signed_cert.h"
#include "common/utils.h"
#include "win/emulator_client.h"

namespace {
	// The Linux-side DLL and this one share one config.json, so both flat keys and the
	// nested ports object are accepted no matter which side wrote the file.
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

	// logger may be a bool (kept for existing configs) or a level name, so a noisy
	// session can be dialled down without a rebuild.
	plog::Severity parse_severity(const nlohmann::json& config) {
		const nlohmann::json* value = nullptr;
		if (config.contains("logger")) {
			value = &config["logger"];
		} else if (config.contains("logging")) {
			value = &config["logging"];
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

	// The game's working directory under Proton and Steam is frequently not the game
	// folder, so a bare "config.json" resolves somewhere else. Always use the executable,
	// which is also where the Linux side writes it.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "config.json";
		}
		return dir + "\\config.json";
	}

	// Invalid ports and addresses used to fall through to the constructor and only show
	// up as a connect that never completes.
	bool valid_port(int port) {
		return port > 0 && port <= 65535;
	}

	// The banner used to be printf only. With a loader host there is no console, so it
	// has to be a record as well or the user sees nothing at all.
	void announce(const std::string& path) {
		PLOGI.printf("config.json was missing, wrote a starter file to %s", path.c_str());
		PLOGW.printf("Edit that file and start the game again");
	}
}

emulator_client* client;
EmulatorStauts emulator_initializer::init() {
	// VRChat calls EOS_Initialize more than once. Without this, each call builds a
	// second client, opens a second socket, and abandons the first — which is the
	// connect/close flap you see in the first second of every launch.
	if (client != nullptr) {
		PLOGD.printf("Emulator client already running, reusing it");
		return EmulatorStauts::OK;
	}

	const auto path = config_path();
	std::optional<std::string> config = utils::read_file(path);
	if (!config.has_value()) {
		nlohmann::json json;
		json["ip"] = "192.168.XXX.XXX";
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["bind"] = "127.0.0.1";
		json["secret"] = "";
		json["logger"] = "debug";
		utils::write_file(path, json.dump(4));

		announce(path);
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	// parse() throws on malformed input, and nothing above it catches, so a stray comma
	// in a hand-edited file would take the process down through DllMain-adjacent code.
	nlohmann::json json;
	try {
		json = nlohmann::json::parse(config.value());
	} catch (const std::exception& error) {
		PLOGE.printf("config.json is not valid JSON: %s", error.what());
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	if (!json.is_object()) {
		PLOGE.printf("config.json does not contain an object");
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	utils::set_log_level(parse_severity(json));

	const auto http_port = read_port(json, "http", "http", 7778);
	const auto tcp_port = read_port(json, "tcp", "tcp", 7777);
	const auto address = json.contains("ip") && json["ip"].is_string()
		? json["ip"].get<std::string>()
		: std::string("127.0.0.1");

	if (!valid_port(http_port) || !valid_port(tcp_port)) {
		PLOGE.printf("config.json has an out of range port: http=%d tcp=%d", http_port, tcp_port);
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	if (address.empty() || address == "192.168.XXX.XXX") {
		PLOGW.printf("config.json still holds the placeholder address, connect will fail");
	}

	// The server half generates the secret and the certificate on its first run; this
	// half only reads them.
	const auto secret = json.contains("secret") && json["secret"].is_string()
		? json["secret"].get<std::string>()
		: std::string();

	std::string ca_file;
	if (tls::certificate_available(utils::executable_directory(), ca_file)) {
		PLOGD.printf("Using the generated certificate at %s", ca_file.c_str());
	} else {
		PLOGW.printf("No generated certificate yet, the transport will run in plaintext");
		ca_file.clear();
	}

	client = new emulator_client(address, http_port, secret, ca_file);
	client->connect(tcp_port);
	return EmulatorStauts::OK;
}