#pragma once

#include <Windows.h>
#include <plog/Appenders/IAppender.h>
#include <plog/Util.h>

#include <deque>
#include <string>

#include "format.h"

// Own window output with scrollback, so a resize can be redrawn at the new width.
class console_sink : public plog::IAppender {
public:
	void write(const plog::Record& record) override;

	bool write_line(plog::Severity severity, const char* function, const std::wstring& message);

	// A resize changes the buffer width and the console does not re-wrap what is already
	// there, so the tail is redrawn.
	void redraw_if_resized();

	static console_sink& instance();

private:
	struct entry {
		std::wstring time;
		std::wstring function;
		std::wstring message;
		WORD attribute = log_format::BRACKET;
	};

	void render(const entry& item);
	void redraw();
	bool ensure();

	plog::util::Mutex m_mutex;
	HANDLE m_out = nullptr;
	short m_width = 0;
	std::deque<entry> m_history;
};