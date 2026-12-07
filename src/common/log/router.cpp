#include "router.h"

#include <Windows.h>
#include <plog/Appenders/IAppender.h>
#include <plog/Log.h>

#include "common/pipe/log_bridge.h"
#include "common/sys/text.h"
#include "console_sink.h"
#include "file_sink.h"
#include "state.h"

namespace {
	class appender : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			router::route(record.getSeverity(), record.getFunc(), text::as_wide(record.getMessage()));
		}
	};
}

plog::IAppender* router::appender() {
	static appender instance;
	return &instance;
}

void router::route(const plog::Severity severity, const char* function, const std::wstring& message) {
	const std::string cleaned = text::clean_function(function);

	switch (log_state::current.load()) {
	case log_state::mode::standalone:
		// Only this mode may allocate a window; a loader host already has one.
		console_sink::instance().write_line(severity, cleaned.c_str(), message);
		file_sink::instance().write_line(severity, cleaned.c_str(), message);
		return;

	case log_state::mode::loader_file:
		if (log_state::file_enabled) {
			file_sink::instance().write_line(severity, cleaned.c_str(), message);
		}
		log_bridge::write(severity, cleaned.c_str(), message);
		return;

	case log_state::mode::loader_plugin:
		log_bridge::write(severity, cleaned.c_str(), message);
		return;
	}
}

void router::on_bridge_transition(const bool connected, const char* reason) {
	if (connected) {
		// Set the mode first so no record can still land in the file after this.
		log_state::current = log_state::mode::loader_plugin;
		file_sink::instance().close();
		return;
	}

	if (log_state::current != log_state::mode::loader_file || !log_state::file_enabled) {
		return;
	}

	file_sink::instance().write_line(plog::warning, "logging::init",
		L"Log plugin not connected: " + text::to_wide(reason) + L"; writing to the file until it is");
}