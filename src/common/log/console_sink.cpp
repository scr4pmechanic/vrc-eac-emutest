#include "console_sink.h"

#include <plog/Util.h>

#include "common/sys/text.h"
#include "format.h"

namespace {
	constexpr size_t HISTORY_LIMIT = 1000;
}

console_sink& console_sink::instance() {
	static console_sink sink;
	return sink;
}

void console_sink::write(const plog::Record& record) {
	write_line(record.getSeverity(), record.getFunc(), text::as_wide(record.getMessage()));
}

bool console_sink::write_line(const plog::Severity severity, const char* function, const std::wstring& message) {
	plog::util::MutexLock lock(m_mutex);
	if (!ensure()) {
		return false;
	}

	entry item;
	item.time = log_format::time_digits();
	item.function = text::as_wide(function);
	item.message = message;
	item.attribute = log_format::body_attribute(severity);

	render(item);
	m_history.push_back(std::move(item));
	while (m_history.size() > HISTORY_LIMIT) {
		m_history.pop_front();
	}
	return true;
}

void console_sink::redraw_if_resized() {
	plog::util::MutexLock lock(m_mutex);
	if (!ensure()) {
		return;
	}

	CONSOLE_SCREEN_BUFFER_INFO info{};
	if (!GetConsoleScreenBufferInfo(m_out, &info) || info.dwSize.X == m_width) {
		return;
	}
	m_width = info.dwSize.X;
	redraw();
}

void console_sink::render(const entry& item) {
	log_format::write_segment(m_out, log_format::BRACKET, L"[");
	log_format::write_segment(m_out, log_format::TIME, item.time);
	log_format::write_segment(m_out, log_format::BRACKET, L"] [");
	log_format::write_segment(m_out, log_format::TAG, L"eac-emu");
	log_format::write_segment(m_out, log_format::BRACKET, L"] [");
	log_format::write_segment(m_out, log_format::BRACKET, item.function);
	log_format::write_segment(m_out, log_format::BRACKET, L"] ");
	log_format::write_segment(m_out, item.attribute, item.message);
	log_format::write_segment(m_out, log_format::BRACKET, L"\n");
	SetConsoleTextAttribute(m_out, log_format::BRACKET);
}

void console_sink::redraw() {
	CONSOLE_SCREEN_BUFFER_INFO info{};
	if (!GetConsoleScreenBufferInfo(m_out, &info)) {
		return;
	}

	const COORD home{ 0, 0 };
	const auto cells = static_cast<DWORD>(info.dwSize.X) * static_cast<DWORD>(info.dwSize.Y);
	DWORD written = 0;
	FillConsoleOutputCharacterW(m_out, L' ', cells, home, &written);
	FillConsoleOutputAttribute(m_out, log_format::BRACKET, cells, home, &written);
	SetConsoleCursorPosition(m_out, home);

	for (const auto& item : m_history) {
		render(item);
	}
}

bool console_sink::ensure() {
	if (m_out != nullptr) {
		return true;
	}

	m_out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_WRITE | FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (m_out == INVALID_HANDLE_VALUE) {
		m_out = nullptr;
		return false;
	}
	return true;
}