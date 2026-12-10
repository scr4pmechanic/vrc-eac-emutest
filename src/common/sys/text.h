#pragma once

#include <string>

// Overloaded on both widths on purpose: plog's util::nchar is wchar_t in a Unicode build
// and char in a PLOG_CHAR_IS_UTF8 one, and the sinks pass .c_str() of whatever
// getMessage() returns. Without the wide overloads those calls do not resolve.
class text {
public:
	static std::wstring as_wide(const char* narrow);
	static std::wstring as_wide(const std::string& narrow);
	static std::wstring as_wide(const wchar_t* narrow);
	static std::wstring as_wide(const std::wstring& narrow);

	static std::string as_utf8(const char* narrow);
	static std::string as_utf8(const std::string& narrow);
	static std::string as_utf8(const wchar_t* wide);
	static std::string as_utf8(const std::wstring& wide);

	// Drops a trailing "::<lambda_N>" and a leading scope, so a log tag carries the
	// function name and nothing else. Takes what plog's getFunc() hands over.
	static std::string clean_function(const char* function);

	static std::string trim(const std::string& value);
};