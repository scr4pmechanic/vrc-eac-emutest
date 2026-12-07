#pragma once

#include <plog/Severity.h>

namespace logging {
	// Installs logging once per process. A standalone host gets a console and its own
	// file; a loader host gets neither unless the caller asks for the file.
	void init(const char* app_name, bool allow_loader, bool file_with_loader);

	// Routes libhv's records through plog and stops its own rotating file. Idempotent.
	void bind_libhv();

	void flush();
	void shutdown();

	// Retries the plugin connection now instead of on the backoff.
	void bind_bridge();

	void set_level(plog::Severity severity);
}