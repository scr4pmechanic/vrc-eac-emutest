#pragma once

#include <optional>
#include <string>
#include <vector>

#include <json.hpp>
#include <plog/Severity.h>

namespace config {
	// The flat key wins; a nested ports object is only an older layout.
	int read_port(const nlohmann::json& config, const char* key, int fallback);
	bool read_bool(const nlohmann::json& config, const char* key, bool fallback);
	plog::Severity parse_severity(const nlohmann::json& config);

	// Parses `old_path` as JSON, copies each of `keys` verbatim into a fresh object, folds
	// a legacy `require_tls`/`tls` pair into a single `tls` (true if either was true; tls
	// defaults true), and stamps `config_version`. Returns std::nullopt if `old_path` is
	// missing, unreadable, not valid JSON, or not a JSON object -- there is nothing to
	// migrate. Does not read or write `new_path`, and does not know about any field that
	// needs remapping rather than a verbatim copy (e.g. a legacy `ip` becoming `bind`);
	// callers add `ip` to `keys` and post-process the result themselves when that applies.
	std::optional<nlohmann::json> migrate_legacy(const std::string& old_path,
		const std::vector<const char*>& keys, int config_version);

	// Bumps config_version to target_version if it is lower than that, turning tls on if it
	// was explicitly set to false under the old version (tls became the default at some
	// later version). Returns true if the json was modified, so the caller knows to persist
	// it; logs via PLOGI through file_label only when tls was actually turned on.
	bool upgrade_tls_default(nlohmann::json& config, int target_version, const char* file_label);
}