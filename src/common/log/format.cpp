#include "format.h"

#include "common/sys/text.h"

namespace log_format {
	std::wstring time_digits() {
		SYSTEMTIME now{};
		GetLocalTime(&now);

		const unsigned values[] = { now.wHour, now.wMinute, now.wSecond, now.wMilliseconds };
		wchar_t buffer[13];
		size_t at = 0;
		for (int i = 0; i < 4; ++i) {
			const unsigned width = i == 3 ? 3 : 2;
			unsigned value = values[i];
			for (int d = static_cast<int>(width) - 1; d >= 0; --d) {
				buffer[at + d] = static_cast<wchar_t>(L'0' + value % 10);
				value /= 10;
			}
			at += width;
			buffer[at++] = i < 3 ? L':' : L'\0';
		}
		return std::wstring(buffer, at - 1);
	}

	std::wstring prefix(const char* function) {
		return L"[" + time_digits() + L"] [eac-emu] [" + text::as_wide(function) + L"] ";
	}

	WORD body_attribute(const plog::Severity severity) {
		switch (severity) {
		case plog::warning:
			return WARNING;
		case plog::error:
		case plog::fatal:
			return ERROR_TEXT;
		default:
			return BRACKET;
		}
	}

	void write_segment(const HANDLE out, const WORD attribute, const std::wstring& value) {
		if (value.empty()) {
			return;
		}

		SetConsoleTextAttribute(out, attribute);
		DWORD written = 0;
		WriteConsoleW(out, value.c_str(), static_cast<DWORD>(value.size()), &written, nullptr);
	}
}