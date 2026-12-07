#pragma once

// Shim over the split namespaces. Delete a forward once nothing calls it, then this file.

#include <optional>
#include <string>

#include <plog/Severity.h>

#include "common/config/json_config.h"
#include "common/log/log.h"
#include "common/sys/paths.h"
#include "common/sys/process.h"
#include "common/sys/text.h"

namespace utils {
	inline void init_logging(const char* app_name, const bool allow_loader, const bool file_with_loader) {
		logging::init(app_name, allow_loader, file_with_loader);
	}

	inline void bind_libhv_logging() {
		logging::bind_libhv();
	}

	inline void flush_logging() {
		logging::flush();
	}

	inline void shutdown_logging() {
		logging::shutdown();
	}

	inline void bind_log_bridge() {
		logging::bind_bridge();
	}

	inline void set_log_level(const plog::Severity severity) {
		logging::set_level(severity);
	}

	inline bool has_console() {
		return process::has_console();
	}

	inline void sleep(const unsigned int ms) {
		process::sleep(ms);
	}

	inline void wait_for_acknowledge(const unsigned int seconds, const bool terminate = true) {
		process::wait_for_acknowledge(seconds, terminate);
	}

	inline std::string executable_directory() {
		return paths::executable_directory();
	}

	inline std::optional<std::string> read_file(const std::string& path) {
		return paths::read_file(path);
	}

	inline bool write_file(const std::string& path, const std::string& content) {
		return paths::write_file(path, content);
	}

	inline std::string trim(const std::string& value) {
		return text::trim(value);
	}

	inline std::wstring to_wide(const std::string& narrow) {
		return text::to_wide(narrow);
	}

	inline int read_port(const nlohmann::json& config, const char* key, const int fallback) {
		return config::read_port(config, key, fallback);
	}

	inline bool read_bool(const nlohmann::json& config, const char* key, const bool fallback) {
		return config::read_bool(config, key, fallback);
	}

	inline plog::Severity parse_severity(const nlohmann::json& config) {
		return config::parse_severity(config);
	}
}