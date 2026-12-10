#include "json_config.h"

#include <plog/Log.h>

#include "common/sys/paths.h"

namespace config {
	int read_port(const nlohmann::json& config, const char* key, const int fallback) {
		// The flat key wins; a nested ports object is only an older layout.
		const nlohmann::json* value = nullptr;
		if (config.contains(key)) {
			value = &config[key];
		} else if (config.contains("ports") && config["ports"].is_object()
			&& config["ports"].contains(key)) {
			value = &config["ports"][key];
		}

		if (value == nullptr || !value->is_number()) {
			return fallback;
		}

		// Nothing checked this before the value reached setPort(), so a negative or
		// oversized entry bound nothing at all and the failure surfaced as a missing
		// listener rather than as a config error.
		const auto port = value->get<int>();
		if (port < 1 || port > 65535) {
			PLOGW.printf("%s is out of range (%d), using %d", key, port, fallback);
			return fallback;
		}
		return port;
	}

	bool read_bool(const nlohmann::json& config, const char* key, const bool fallback) {
		return config.contains(key) && config[key].is_boolean() ? config[key].get<bool>() : fallback;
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

		const auto& level = value->get_ref<const std::string&>();
		if (level == "verbose") {
			return plog::verbose;
		}
		if (level == "debug") {
			return plog::debug;
		}
		if (level == "warning") {
			return plog::warning;
		}
		if (level == "error") {
			return plog::error;
		}
		if (level == "none") {
			return plog::none;
		}
		if (level == "info") {
			return plog::info;
		}

		// A typo used to return none and silently stop every record.
		PLOGW.printf("Unknown log level '%s', using info", level.c_str());
		return plog::info;
	}

	std::optional<nlohmann::json> migrate_legacy(const std::string& old_path,
		const std::vector<const char*>& keys, const int config_version) {
		const auto legacy = paths::read_file(old_path);
		if (!legacy.has_value()) {
			return std::nullopt;
		}

		nlohmann::json parsed;
		try {
			parsed = nlohmann::json::parse(legacy.value());
		} catch (const std::exception& error) {
			PLOGE.printf("%s is not valid JSON, not migrating: %s", old_path.c_str(), error.what());
			return std::nullopt;
		}
		if (!parsed.is_object()) {
			return std::nullopt;
		}

		nlohmann::json migrated;
		for (const char* key : keys) {
			if (parsed.contains(key)) {
				migrated[key] = parsed[key];
			}
		}

		// TLS is the default; an old require_tls forces it on. Stamped, so the migration is
		// not repeated and a later explicit false sticks.
		migrated["tls"] = read_bool(parsed, "require_tls", true) || read_bool(parsed, "tls", true);
		migrated["config_version"] = config_version;

		return migrated;
	}

	bool upgrade_tls_default(nlohmann::json& config, const int target_version, const char* file_label) {
		if (config.value("config_version", 1) >= target_version) {
			return false;
		}

		if (config.contains("tls") && config["tls"].is_boolean() && !config["tls"].get<bool>()) {
			PLOGI.printf("Upgrading %s to config version %d, turning tls on", file_label, target_version);
			config["tls"] = true;
		}
		config["config_version"] = target_version;
		return true;
	}
}