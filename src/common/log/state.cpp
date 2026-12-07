#include "state.h"

#include <Windows.h>

#include "common/sys/paths.h"
#include "common/sys/text.h"

bool log_state::loader_present() {
	if (GetModuleHandleA("MelonLoader.dll") != nullptr || GetModuleHandleA("dobby.dll") != nullptr) {
		return true;
	}

	const auto dir = text::to_wide(paths::executable_directory());
	if (dir.empty()) {
		return false;
	}

	const auto marker = dir + L"\\MelonLoader";
	const auto attributes = GetFileAttributesW(marker.c_str());
	if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		return true;
	}

	for (const wchar_t* bootstrap : { L"\\dobby.dll", L"\\MelonLoader.dll" }) {
		if (GetFileAttributesW((dir + bootstrap).c_str()) != INVALID_FILE_ATTRIBUTES) {
			return true;
		}
	}
	return false;
}

std::optional<log_state::mode> log_state::forced() {
	wchar_t buffer[16]{};
	if (GetEnvironmentVariableW(L"EACEMU_LOG_MODE", buffer, 16) == 0) {
		return std::nullopt;
	}

	const std::wstring value(buffer);
	if (_wcsicmp(value.c_str(), L"console") == 0) {
		return mode::standalone;
	}
	if (_wcsicmp(value.c_str(), L"file") == 0) {
		return mode::loader_file;
	}
	if (_wcsicmp(value.c_str(), L"plugin") == 0) {
		return mode::loader_plugin;
	}
	return std::nullopt;
}