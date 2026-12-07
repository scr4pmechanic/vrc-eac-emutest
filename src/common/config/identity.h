#pragma once

#include <json.hpp>

#include <optional>
#include <string>

// The two halves own separate files: a bind address and a dial address are different
// things, and one being rewritten by the other is how they diverged.
namespace config {
	enum class side { server, client };

	std::string path(side owner);

	// Seeds the split file from a pre-split config.json once, keeping the keys each side
	// still understands.
	void migrate_legacy(const std::string& directory, side owner);

	std::optional<nlohmann::json> load(const std::string& path);
}