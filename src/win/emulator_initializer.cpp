#include "emulator_initializer.h"

#include <optional>
#include <string>

#include "common/net/transport_probe.h"
#include "common/utils.h"
#include "win/emulator_client.h"

namespace {
	// Bumped when a default changes; see the upgrade block in init().
	constexpr int CONFIG_VERSION = 2;

	// This side is the client, so it owns client.json.
	std::string config_path() {
		const auto dir = utils::executable_directory();
		return dir.empty() ? "client.json" : dir + "\\client.json";
	}

	bool valid_port(const int port) {
		return port > 0 && port <= 65535;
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

		// TLS is the default; an old require_tls forces it on. Stamped, so the migration is
		// not repeated and a later explicit false sticks.
		client["tls"] = utils::read_bool(parsed, "require_tls", true)
			|| utils::read_bool(parsed, "tls", true);
		client["config_version"] = CONFIG_VERSION;

		if (utils::write_file(config_path(), client.dump(4))) {
			PLOGI.printf("Migrated config.json to client.json");
		}
	}
}

emulator_client* client;

EmulatorStauts emulator_initializer::init() {
	// VRChat calls EOS_Initialize more than once; each call would otherwise build a second
	// client, open a second socket and abandon the first.
	if (client != nullptr) {
		PLOGD.printf("Emulator client already running, reusing it");
		return EmulatorStauts::OK;
	}

	// libhv may reinstate its own file logger while starting up.
	utils::bind_libhv_logging();

	const auto directory = utils::executable_directory();
	if (!directory.empty()) {
		migrate_legacy_config(directory);
	}

	const auto path = config_path();
	std::optional<std::string> config = utils::read_file(path);
	if (!config.has_value()) {
		// TLS is the default: the handshake secret and the whole stream are cleartext
		// without it.
		nlohmann::json json;
		json["config_version"] = CONFIG_VERSION;
		json["ip"] = "127.0.0.1";
		json["tcp"] = 7777;
		json["http"] = 7778;
		json["tls"] = true;
		json["logger"] = "info";
		utils::write_file(path, json.dump(4));

		PLOGI.printf("client.json was missing, wrote a starter file to %s", path.c_str());
		PLOGW.printf("Set ip to the server's address, then start the game again");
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

	// A file written before TLS was the default carries no version and may hold
	// "tls": false purely because that was the default then. Turned on once, then stamped.
	if (json.value("config_version", 1) < CONFIG_VERSION) {
		if (json.contains("tls") && json["tls"].is_boolean() && !json["tls"].get<bool>()) {
			PLOGI.printf("Upgrading client.json to config version %d, turning tls on", CONFIG_VERSION);
			json["tls"] = true;
		}
		json["config_version"] = CONFIG_VERSION;
		utils::write_file(path, json.dump(4));
	}

	utils::set_log_level(utils::parse_severity(json));

	const auto http_port = utils::read_port(json, "http", 7778);
	const auto tcp_port = utils::read_port(json, "tcp", 7777);
	const auto address = json.contains("ip") && json["ip"].is_string()
		? utils::trim(json["ip"].get<std::string>())
		: std::string("127.0.0.1");

	if (!valid_port(http_port) || !valid_port(tcp_port)) {
		PLOGE.printf("client.json has an out of range port: http=%d tcp=%d", http_port, tcp_port);
		return EmulatorStauts::REQUIRED_CLOSE;
	}

	if (address.empty() || address == "192.168.XXX.XXX") {
		PLOGW.printf("client.json still holds the placeholder address, connect will fail");
	}

	// The mode is probed rather than read from disk. An inconclusive probe falls back to
	// client.json, and only then is a plaintext retry still worth allowing.
	bool use_tls = true;
	bool plaintext_allowed = false;
	switch (transport::probe(address, http_port)) {
	case transport::kind::tls:
		PLOGI.printf("Server on %s:%d answered over TLS, connecting with TLS", address.c_str(), http_port);
		break;
	case transport::kind::plaintext:
		PLOGI.printf("Server on %s:%d answered in plaintext, connecting without TLS", address.c_str(), http_port);
		use_tls = false;
		break;
	default:
		use_tls = utils::read_bool(json, "tls", true);
		plaintext_allowed = true;
		PLOGW.printf("Could not tell how %s:%d is served, using tls=%d from client.json",
			address.c_str(), http_port, use_tls ? 1 : 0);
		break;
	}

	// The secret and the certificate fingerprint both arrive in the handshake reply, and
	// the fingerprint is pinned on first use, so the chain itself is not verified.
	std::string ca_file;
	const bool verify = false;

	client = new emulator_client(address, http_port, std::string(), ca_file, use_tls, verify, plaintext_allowed);
	client->connect(tcp_port);
	return EmulatorStauts::OK;
}