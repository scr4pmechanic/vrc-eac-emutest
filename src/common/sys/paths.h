#pragma once

#include <optional>
#include <string>

namespace paths {
	std::string executable_directory();

	std::optional<std::string> read_file(const std::string& path);

	// Atomic: temp file, flush, rename, so a crash cannot leave a truncated file.
	bool write_file(const std::string& path, const std::string& content);
}