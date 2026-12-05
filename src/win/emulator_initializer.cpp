#include "emulator_initializer.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "common/tls/self_signed_cert.h"
#include "common/utils.h"
#include "win/emulator_client.h"

namespace {
	// This side is the client, so it owns client.json. The bind address and the secret
	// live with the server half and are read from there.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "client.json";
		}
		return dir + "\\client.json";
	}

	std::string secret_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "eac-emu.secret";
		}
		return dir + "\\eac-emu.secret";
	}

	std::string tls_state_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "eac-emu.tls";
		}
		return dir + "\\eac-emu.tls";
	}

	std::string trim(const std::string& value) {
		const auto first = value.find_first_not_of(" \t\r\n");
		if (first == std::string::npos) {
			return {};
		}
		const auto last = value.find_last_not_of(" \t\r\n");
		return value.substr(first, last - first + 1);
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

	// logger may be a bool (kept for existing configs) or a level name, so a noisy
	// session can be dialled down without a rebuild.
	plog::Severity parse_severity(const nlohmann::json& config) {
		const nlohmann::json* value = nullptr;
		if (config.contains("logger")) {
			value = &config["logger"];
		} else if (config.contains("logging")) {
			value = &config["logging"];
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

	// Invalid ports and addresses used to fall through to the constructor and only show
	// up as a connect that never completes.
	bool valid_port(int port) {
		return port > 0 && port <= 65535;
	}

	void announce(const std::string& path) {
		PLOGI.printf("client.json was missing, wrote a starter file to %s", path.c_str());
		PLOGW.printf("Set ip to the server's address, then start the game again");
	}

	// The server clears eac-emu.tls at startup and writes the mode it will actually
	// serve, from the listener thread. Reading once raced that: a client that won chose
	// plaintext against a TLS listener and the handshake never completed. Wait for the
	// new value instead; the timeout only matters if the listener never came up.
	constexpr auto TLS_STATE_TIMEOUT = std::chrono::milliseconds(3000);

	bool wait_for_tls_state(const std::string& path, bool& active) {
		const auto deadline = std::chrono::steady_clock::now() + TLS_STATE_TIMEOUT;
		for (;;) {
			if (const auto stored = utils::read_file(path); stored.has_value()) {
				active = trim(stored.value()) == "1";
				return true;
			}
			if (std::chrono::steady_clock::now() >= deadline) {
				return false;
			}
			utils::sleep(25);
		}
	}

	// An install from before the split has one config.json. Seed client.json from it once
	// so the address and ports survive.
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

		nlohmann::json client;
		for (const char* key : { "ip", "tcp", "http", "logger", "logging", "ports" }) {
			if (parsed.contains(key)) {
				client[key] = parsed[key];
			}
		}

		if (utils::write_file(config_path(), client.dump(4))) {
			PLOGI.printf("Migrated config.json to client.json");
		}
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

	// libhv may reinstate its own file logger while starting up; take it back so the
	// session stays in the one log.
	utils::bind_libhv_logging();

	const auto directory = utils::executable_directory();
	if (!directory.empty()) {
		migrate_legacy_config(directory);
	}

	const auto path = config_path();
	std::optional<std::string> config = utils::read_file(path);
	if (!config.has_value()) {
		nlohmann::json json;
		json["ip"] = "127.0.0.1";
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["logger"] = "info";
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
		PLOGE.printf("client.json is not valid JSON: %s", error.what());
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	if (!json.is_object()) {
		PLOGE.printf("client.json does not contain an object");
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	utils::set_log_level(parse_severity(json));

	const auto http_port = read_port(json, "http", "http", 7778);
	const auto tcp_port = read_port(json, "tcp", "tcp", 7777);
	const auto address = json.contains("ip") && json["ip"].is_string()
		? trim(json["ip"].get<std::string>())
		: std::string("127.0.0.1");

	if (!valid_port(http_port) || !valid_port(tcp_port)) {
		PLOGE.printf("client.json has an out of range port: http=%d tcp=%d", http_port, tcp_port);
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	if (address.empty() || address == "192.168.XXX.XXX") {
		PLOGW.printf("client.json still holds the placeholder address, connect will fail");
	}

	// The server half generates the secret and publishes the TLS state; this half only
	// reads them. The secret is per install, so on a two-machine setup it has to be
	// copied from the server folder; without it the handshake is accepted unauthenticated.
	const auto stored_secret = utils::read_file(secret_path());
	const auto secret = stored_secret.has_value() ? trim(stored_secret.value()) : std::string();
	if (secret.empty()) {
		PLOGW.printf("No eac-emu.secret beside the game, the handshake will be unauthenticated "
			"(copy it from the server folder to authenticate)");
	}

	bool tls_active = false;
	if (!wait_for_tls_state(tls_state_path(), tls_active)) {
		PLOGW.printf("The server has not published a TLS mode, assuming plaintext");
		tls_active = false;
	}

	std::string ca_file;
	if (tls_active && tls::openssl_available() &&
		tls::certificate_available(directory, ca_file)) {
		PLOGD.printf("Using the generated certificate at %s", ca_file.c_str());
	} else {
		if (tls_active) {
			PLOGW.printf("TLS is active but the certificate is not usable, running in plaintext");
		} else {
			PLOGW.printf("TLS is not active for this install, the transport will run in plaintext");
		}
		ca_file.clear();
	}

	client = new emulator_client(address, http_port, secret, ca_file);
	client->connect(tcp_port);
	return EmulatorStauts::OK;
}