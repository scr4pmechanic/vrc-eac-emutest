#include "file_sink.h"

#include "common/sys/text.h"
#include "format.h"

namespace {
	// A sink that cannot open retries at this cadence instead of once per record.
	constexpr ULONGLONG OPEN_RETRY_MS = 1000;
}

file_sink& file_sink::instance() {
	static file_sink sink;
	return sink;
}

void file_sink::write(const plog::Record& record) {
	write_line(record.getSeverity(), record.getFunc(), text::as_wide(record.getMessage()));
}

void file_sink::set_path(std::string path) {
	m_path = std::move(path);
}

void file_sink::close() {
	plog::util::MutexLock lock(m_mutex);
	if (m_file != INVALID_HANDLE_VALUE) {
		FlushFileBuffers(m_file);
		CloseHandle(m_file);
		m_file = INVALID_HANDLE_VALUE;
	}
}

void file_sink::flush() {
	plog::util::MutexLock lock(m_mutex);
	if (m_file != INVALID_HANDLE_VALUE) {
		FlushFileBuffers(m_file);
	}
}

// Severity is unused; every line carries the tag and the function instead.
bool file_sink::write_line(plog::Severity, const char* function, const std::wstring& message) {
	const auto utf8 = text::as_utf8(log_format::prefix(function) + message + L"\n");
	if (utf8.empty()) {
		return false;
	}

	plog::util::MutexLock lock(m_mutex);
	if (!ensure()) {
		return false;
	}

	DWORD written = 0;
	if (WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr)) {
		return true;
	}

	// The handle went stale. Reopen once and drop the record if that fails too.
	CloseHandle(m_file);
	m_file = INVALID_HANDLE_VALUE;

	// Cleared, not left as-is: ensure() refuses while now < m_retry_after, and that value
	// was set to open time + 1 s, so a write failing right after the open used to drop the
	// record even though the file reopened fine.
	m_retry_after = 0;

	return ensure()
		&& WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != 0;
}

bool file_sink::ensure() {
	if (m_file != INVALID_HANDLE_VALUE) {
		return true;
	}

	const auto now = GetTickCount64();
	if (now < m_retry_after || m_path.empty()) {
		return false;
	}
	m_retry_after = now + OPEN_RETRY_MS;

	const auto wide = text::as_wide(m_path);
	if (wide.empty()) {
		return false;
	}

	// FILE_APPEND_DATA puts every write at the true end of file, so a reader can hold the
	// same file open and neither side has to seek.
	m_file = CreateFileW(wide.c_str(), FILE_APPEND_DATA,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	return m_file != INVALID_HANDLE_VALUE;
}