#pragma once

#include <plog/Severity.h>

#include <string>

// Delivers records to the MelonLoader plugin over a per-process named pipe.
// Detection is the connect itself; everything runs on a private worker thread so
// start() is safe from DllMain and callers never block on a dead pipe.
namespace log_bridge {
	// Invoked from the worker thread on transitions; must not call back in.
	using reporter = void (*)(bool connected, const char* reason);

	void set_reporter(reporter fn);
	void start();
	void connect_now();
	void write(plog::Severity severity, const char* function, const std::wstring& message);
	void stop();
}