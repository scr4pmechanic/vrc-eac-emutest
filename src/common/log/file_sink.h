#pragma once

#include <Windows.h>
#include <plog/Appenders/IAppender.h>
#include <plog/Util.h>

#include <string>

// Append-only, and it gives up quietly rather than dropping the record when the path
// cannot be opened.
class file_sink : public plog::IAppender {
public:
	void write(const plog::Record& record) override;

	bool write_line(plog::Severity severity, const char* function, const std::wstring& message);

	void set_path(std::string path);
	void close();
	void flush();

	static file_sink& instance();

private:
	bool ensure();

	plog::util::Mutex m_mutex;
	std::string m_path;
	HANDLE m_file = INVALID_HANDLE_VALUE;
	ULONGLONG m_retry_after = 0;
};