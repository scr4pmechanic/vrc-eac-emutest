#include "text.h"

#include <Windows.h>

namespace {
	constexpr char ANONYMOUS[] = "`anonymous-namespace'::";
	constexpr size_t ANONYMOUS_LENGTH = sizeof(ANONYMOUS) - 1;
}

std::string text::to_utf8(const std::wstring& wide) {
	if (wide.empty()) {
		return {};
	}

	const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
		nullptr, 0, nullptr, nullptr);
	if (size <= 0) {
		return {};
	}

	std::string narrow(static_cast<size_t>(size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
		narrow.data(), size, nullptr, nullptr);
	return narrow;
}

std::wstring text::to_wide(const std::string& narrow) {
	if (narrow.empty()) {
		return {};
	}

	const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
		nullptr, 0);
	if (size <= 0) {
		return {};
	}

	std::wstring wide(static_cast<size_t>(size), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
		wide.data(), size);
	return wide;
}

std::wstring text::as_wide(const char* value) {
	return value != nullptr ? to_wide(std::string(value)) : std::wstring();
}

std::wstring text::as_wide(const wchar_t* value) {
	return value != nullptr ? std::wstring(value) : std::wstring();
}

std::string text::clean_function(const char* function) {
	if (function == nullptr) {
		return {};
	}

	std::string name(function);

	const auto lambda = name.find("::<lambda_");
	if (lambda != std::string::npos) {
		name.erase(lambda);
	}

	if (name.size() > ANONYMOUS_LENGTH && name.compare(0, ANONYMOUS_LENGTH, ANONYMOUS) == 0) {
		name.erase(0, ANONYMOUS_LENGTH);
	}
	return name;
}

std::string text::trim(const std::string& value) {
	const auto first = value.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) {
		return {};
	}
	const auto last = value.find_last_not_of(" \t\r\n");
	return value.substr(first, last - first + 1);
}