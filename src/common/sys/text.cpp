#include "text.h"

#include <Windows.h>

#include <string>

namespace {
	// The source can grow between the sizing call and the fill call, so both are retried
	// instead of trusting the first answer.
	constexpr int CONVERSION_ATTEMPTS = 4;
}

std::wstring text::as_wide(const char* narrow) {
	return narrow == nullptr ? std::wstring{} : as_wide(std::string(narrow));
}

std::wstring text::as_wide(const std::string& narrow) {
	if (narrow.empty()) {
		return {};
	}

	for (int attempt = 0; attempt < CONVERSION_ATTEMPTS; ++attempt) {
		const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(),
			static_cast<int>(narrow.size()), nullptr, 0);
		if (size <= 0) {
			return {};
		}

		std::wstring wide(static_cast<size_t>(size), L'\0');
		if (MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
			wide.data(), size) == size) {
			return wide;
		}
	}
	return {};
}

std::wstring text::as_wide(const wchar_t* narrow) {
	return narrow == nullptr ? std::wstring{} : std::wstring(narrow);
}

std::wstring text::as_wide(const std::wstring& narrow) {
	return narrow;
}

std::string text::as_utf8(const char* narrow) {
	return narrow == nullptr ? std::string{} : std::string(narrow);
}

std::string text::as_utf8(const std::string& narrow) {
	return narrow;
}

std::string text::as_utf8(const wchar_t* wide) {
	return wide == nullptr ? std::string{} : as_utf8(std::wstring(wide));
}

std::string text::as_utf8(const std::wstring& wide) {
	if (wide.empty()) {
		return {};
	}

	for (int attempt = 0; attempt < CONVERSION_ATTEMPTS; ++attempt) {
		const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
			static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
		if (size <= 0) {
			return {};
		}

		std::string narrow(static_cast<size_t>(size), '\0');
		if (WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
			narrow.data(), size, nullptr, nullptr) == size) {
			return narrow;
		}
	}
	return {};
}

std::string text::clean_function(const char* function) {
	if (function == nullptr) {
		return {};
	}

	std::string name(function);

	const auto lambda = name.find("::<lambda_");
	if (lambda != std::string::npos) {
		return name.substr(0, lambda);
	}

	// A leading scope is noise; the function alone identifies the call site.
	if (name.rfind("::", 0) == 0) {
		return name.substr(2);
	}
	return name;
}

std::string text::trim(const std::string& value) {
	constexpr const char* WHITESPACE = " \t\n\r\f\v";

	const auto first = value.find_first_not_of(WHITESPACE);
	if (first == std::string::npos) {
		return {};
	}

	const auto last = value.find_last_not_of(WHITESPACE);
	return value.substr(first, last - first + 1);
}