#pragma once

#include <plog/Appenders/IAppender.h>

#include <string>

namespace router {
	// Single dispatch, so the mode switch exists once.
	void route(plog::Severity severity, const char* function, const std::wstring& message);

	// Called on the bridge thread. Only failures are worth a line.
	void on_bridge_transition(bool connected, const char* reason);

	plog::IAppender* appender();
}