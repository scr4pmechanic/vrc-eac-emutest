#include "json_config.h"

namespace config {
	int read_port(const nlohmann::json& config, const char* key, const int fallback) {
		if (config.contains(key) && config[key].is_number()) {
			return config[key].get<int>();
		}

		if (config.contains("ports") && config["ports"].is_object()
			&& config["ports"].contains(key) && config["ports"][key].is_number()) {
			return config["ports"][key].get<int>();
		}
		return fallback;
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
		return level == "info" ? plog::info : plog::none;
	}
}