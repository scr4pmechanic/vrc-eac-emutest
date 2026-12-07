#pragma once

#include <json.hpp>
#include <plog/Severity.h>

namespace config {
	// The flat key wins; a nested ports object is only an older layout.
	int read_port(const nlohmann::json& config, const char* key, int fallback);
	bool read_bool(const nlohmann::json& config, const char* key, bool fallback);
	plog::Severity parse_severity(const nlohmann::json& config);
}