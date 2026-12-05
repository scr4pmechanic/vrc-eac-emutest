#include "emulator_initializer.h"

#include <optional>
#include <string>

#include "common/tls/self_signed_cert.h"
#include "common/utils.h"
#include "win/emulator_client.h"

namespace {
	// This side is the client, so it owns client.json. The server owns server.json.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		if (dir.empty()) {
			return "client.json";
		}
		return dir + "\\client.json";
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

	bool valid_port(int port) {
		return port > 0 && port <= 65535;
	}

	void announce(const std::string& path) {
		PLOGI.printf("client.json was missing, wrote a starter file to %s", path.c_str());
		PLOGW.printf("Set ip to the server's address, then start the game again");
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
	// second client, opens a second socket, and abandons the first.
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
		json["tls"] = false;
		json["require_tls"] = false;
		json["logger"] = "info";
		utils::write_file(path, json.dump(4));

		announce(path);
		return EmulatorStauts::REQUIRED_CLOSE;
	}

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

	// Decided from this half's own client.json. The server writes eac-emu.tls next to
	// itself, which a client on another machine never sees, so that file cannot be the
	// source of truth here.
	const bool tls_wanted = json.contains("tls") && json["tls"].is_boolean() && json["tls"].get<bool>();
	const bool tls_required = json.contains("require_tls") && json["require_tls"].is_boolean()
		&& json["require_tls"].get<bool>();

	std::string ca_file;
	bool use_tls = false;
	bool verify = false;

	if (tls_wanted) {
		if (!tls::openssl_available()) {
			PLOGW.printf("tls is on but the OpenSSL runtime is not present");
		} else if (tls::certificate_available(directory, ca_file)) {
			// Only possible when the server's certificate was copied here as well.
			use_tls = true;
			verify = true;
			PLOGD.printf("Verifying the server against %s", ca_file.c_str());
		} else {
			// Encrypted but unauthenticated. Still better than plaintext, and the only
			// option when the certificate was not copied over.
			PLOGW.printf("No eac-emu-cert.pem beside the game, TLS will run unverified "
				"(copy it from the server folder to verify the peer)");
			use_tls = true;
		}
	}

	if (!use_tls) {
		if (tls_required) {
			PLOGE.printf("require_tls is on and TLS is unavailable, refusing to use plaintext");
			return EmulatorStauts::REQUIRED_CLOSE;
		}
		PLOGW.printf("TLS is off for this install, the transport will run in plaintext");
	}

	// The secret is issued by the server in the handshake and lives only in memory, so
	// there is nothing to read from disk and nothing to keep in sync between machines.
	client = new emulator_client(address, http_port, std::string(), ca_file, use_tls, verify, !tls_required);
	client->connect(tcp_port);
	return EmulatorStauts::OK;
}