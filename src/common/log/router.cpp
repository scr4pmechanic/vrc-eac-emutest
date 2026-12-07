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
	// Not named `appender`: the member function of that name hides an
	// anonymous-namespace class inside router::appender().
	class router_appender : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			router::route(record.getSeverity(), record.getFunc(), text::as_wide(record.getMessage()));
		}
	};
}

plog::IAppender* router::appender() {
	static router_appender instance;
	return &instance;
}

void router::route(const plog::Severity severity, const char* function, const std::wstring& message) {
	const std::string cleaned = text::clean_function(function);
	const auto mode = log_state::current.load();

	if (mode == log_state::mode::standalone) {
		console_sink::instance().write_line(severity, cleaned.c_str(), message);
		file_sink::instance().write_line(severity, cleaned.c_str(), message);
		return;
	}

	if (mode == log_state::mode::loader_file && log_state::file_enabled) {
		file_sink::instance().write_line(severity, cleaned.c_str(), message);
	}
	log_bridge::write(severity, cleaned.c_str(), message);
}

void router::on_bridge_transition(const bool connected, const char* reason) {
	if (connected) {
		// Set the mode before closing, so nothing lands in the file after this.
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