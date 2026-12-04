#pragma once

#include <plog/Severity.h>

#include <string>

// Delivers records to the MelonLoader plugin over a per-process named pipe.
//
// Detection is the connect itself. A loader can be installed with no plugin, so the
// presence of a module says nothing about whether anyone is listening; only a completed
// handshake does. Everything here runs on a private worker thread, so start() is safe
// from DllMain and no caller ever blocks on a dead pipe.
namespace log_bridge {
	// Called on every transition. connected=false carries the reason it failed. Invoked
	// from the worker thread, so it must not call back into the bridge.
	using reporter = void (*)(bool connected, const char* reason);

	// Installed once by utils before start().
	void set_reporter(reporter fn);

	// Spawns the worker and returns without doing any work on the calling thread.
	void start();

	// Retries immediately, ignoring the backoff and restarting the fast cadence. Called
	// from EOS_Initialize and EOS_Platform_Create, which run long after the plugin has
	// had its chance to load.
	void connect_now();

	bool is_connected();

	// Queues one record and returns. Framing is done here so the worker only copies.
	// The function name is narrow because plog keeps getFunc() narrow; the message is
	// wide because getMessage() follows nchar.
	void write(plog::Severity severity, const char* function, const std::wstring& message);

	// Stops the worker and closes the pipe. Called on DLL detach.
	void stop();
}