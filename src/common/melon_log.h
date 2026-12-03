#pragma once

#include <plog/Severity.h>

#include <string>

namespace melon_log {
	// Resolves MelonLoader.MelonLogger through the Il2Cpp API. False when the host is
	// not MelonLoader or the assembly shape is not what we expect.
	bool bind();

	bool is_bound();

	// Writes one record through MelonLogger. Unbinds permanently if the invoke throws,
	// so a mid-session failure falls back instead of raising one exception per line.
	void write(plog::Severity severity, const char* function, const std::wstring& message);
}