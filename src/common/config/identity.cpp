#include "identity.h"

#include <plog/Log.h>

#include "common/sys/paths.h"
#include "common/sys/text.h"
#include "json_config.h"

namespace {
	const char* file_name(const config::side owner) {
		return owner == config::side::server ? "server.json" : "client.json";
	}
}

std::string config::path(const side owner) {
	const auto dir = paths::executable_directory();
	return dir.empty() ? file_name(owner) : dir + "\\" + file_name(owner);
}

void config::migrate_legacy(const std::string& directory, const side owner) {
	if (paths::read_file(path(owner)).has_value()) {
		return;
	}

	const auto legacy = paths::read_file(directory + "\\config.json");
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

	nlohmann::json out;
	for (const char* key : { "tcp", "http", "logger", "logging", "ports" }) {
		if (parsed.contains(key)) {
			out[key] = parsed[key];
		}
	}

	if (owner == side::server) {
		// A legacy `ip` was the dial address, so it becomes the bind and the first SAN
		// name.
		if (parsed.contains("ip") && parsed["ip"].is_string()) {
			const auto ip = parsed["ip"].get<std::string>();
			out["bind"] = ip;
			out["names"] = nlohmann::json::array({ ip });
		}
	} else if (parsed.contains("ip")) {
		out["ip"] = parsed["ip"];
	}

	// tls is the only switch now, and it defaults on. An old require_tls folds into it.
	out["tls"] = read_bool(parsed, "require_tls", true) || read_bool(parsed, "tls", true);

	if (paths::write_file(path(owner), out.dump(4))) {
		PLOGI.printf("Migrated config.json to %s", file_name(owner));
	}
}

std::optional<nlohmann::json> config::load(const std::string& file) {
	const auto text = paths::read_file(file);
	if (!text.has_value()) {
		return std::nullopt;
	}

	nlohmann::json parsed;
	try {
		parsed = nlohmann::json::parse(text.value());
	} catch (const std::exception& error) {
		PLOGE.printf("%s is not valid JSON: %s", file.c_str(), error.what());
		return std::nullopt;
	}

	if (!parsed.is_object()) {
		PLOGE.printf("%s is not a JSON object", file.c_str());
		return std::nullopt;
	}
	return parsed;
}