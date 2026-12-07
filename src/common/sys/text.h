#pragma once

#include <string>

namespace text {
	std::string to_utf8(const std::wstring& wide);
	std::wstring to_wide(const std::string& narrow);

	// plog keeps getFunc() narrow and only widens getMessage() through nchar.
	std::wstring as_wide(const char* value);
	std::wstring as_wide(const wchar_t* value);

	// Strips MSVC's anonymous-namespace and lambda decorations from __FUNCTION__.
	std::string clean_function(const char* function);
	std::string trim(const std::string& value);
}