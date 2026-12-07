#pragma once

#include <Windows.h>
#include <plog/Severity.h>

#include <string>

namespace log_format {
	// ERROR is a Windows macro, hence ERROR_TEXT.
	constexpr WORD BRACKET = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
	constexpr WORD TIME = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
	constexpr WORD TAG = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
	constexpr WORD WARNING = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
	constexpr WORD ERROR_TEXT = FOREGROUND_RED | FOREGROUND_INTENSITY;

	// Fixed width, no stream allocation.
	std::wstring time_digits();

	// Same line shape MelonLoader writes, so a record reads the same either way.
	std::wstring prefix(const char* function);

	WORD body_attribute(plog::Severity severity);
	void write_segment(HANDLE out, WORD attribute, const std::wstring& value);
}