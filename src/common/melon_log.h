#pragma once

#include <plog/Severity.h>

#include <string>

namespace melon_log {
	// Resolves MelonLoader.MelonLogger through the Il2Cpp API. False when the host is
	// not MelonLoader or the assembly shape is not what we expect.
	bool bind();

	bool is_bound();

	// Stage the last bind() stopped at. Only meaningful after a false return, and used to
	// put a reason in the fallback log instead of a bare "it failed".
	const char* last_failure();

	// Writes one record through MelonLogger. Drops the binding if the invoke throws;
	// the caller retries bind() on a budget instead of raising one exception per line.
	void write(plog::Severity severity, const char* function, const std::wstring& message);
}