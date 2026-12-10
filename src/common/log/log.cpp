#include "log.h"

#include <Windows.h>
#include <plog/Init.h>
#include <plog/Log.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "common/libhv/hv_log.h"
#include "common/pipe/log_bridge.h"
#include "common/sys/paths.h"
#include "common/sys/text.h"
#include "console_sink.h"
#include "file_sink.h"
#include "router.h"
#include "state.h"

namespace {
	std::atomic<bool> resize_watch_alive = true;

	void ensure_console() {
		// A valid stdout handle does not mean a console exists: under Proton the game
		// inherits one while having no window.
		if (GetConsoleWindow() != nullptr) {
			return;
		}

		if (!AllocConsole()) {
			return;
		}
		SetConsoleTitleA("EAC Emulator");

		FILE* reopened = nullptr;
		freopen_s(&reopened, "CONOUT$", "w", stdout);
		freopen_s(&reopened, "CONOUT$", "w", stderr);
		freopen_s(&reopened, "CONIN$", "r", stdin);
	}

	// Polled rather than event driven: ReadConsoleInput would take key events away from
	// getchar().
	void start_resize_watch() {
		std::thread([] {
			while (resize_watch_alive.load()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
				if (resize_watch_alive.load()) {
					console_sink::instance().redraw_if_resized();
				}
			}
		}).detach();
	}
}

void logging::init(const char* app_name, const bool allow_loader, const bool file_with_loader) {
	if (log_state::initialised.exchange(true)) {
		return;
	}

	const auto forced = log_state::forced();
	const bool loader = allow_loader && log_state::loader_present();
	const auto chosen = forced.value_or(loader ? log_state::mode::loader_file : log_state::mode::standalone);

	// A loader host writes a file only where the caller asked, which is nowhere on
	// Windows: the plugin carries the records instead.
	log_state::file_enabled = chosen == log_state::mode::standalone || file_with_loader;

	const auto dir = paths::executable_directory();
	if (!dir.empty()) {
		const auto full = dir + "\\" + app_name + ".log";

		// Fresh per launch, and removed even when it will not be rewritten.
		DeleteFileW(text::as_wide(full).c_str());
		log_state::path = full;
	} else {
		log_state::path = std::string(app_name) + ".log";
	}

	if (log_state::file_enabled) {
		file_sink::instance().set_path(log_state::path);
	}

	if (chosen == log_state::mode::standalone) {
		ensure_console();
		SetConsoleTitleA("EAC Emulator");
	}

	plog::init(plog::debug, nullptr).addAppender(router::appender());

	// After the sinks exist, so the first libhv line has somewhere to land.
	bind_libhv();

	if (chosen != log_state::mode::standalone) {
		log_state::current = log_state::mode::loader_file;
		log_bridge::set_reporter(&router::on_bridge_transition);
		log_bridge::start();
	}

	if (chosen == log_state::mode::standalone) {
		start_resize_watch();
		router::route(plog::info, "logging::init", L"Standalone host, console and file logging");
		return;
	}

	router::route(plog::info, "logging::init", log_state::file_enabled
		? L"MelonLoader detected, no console window; log file is " + text::as_wide(log_state::path)
		: L"MelonLoader detected, no console window and no standalone log; waiting for the plugin");

	if (forced.has_value() && *forced == log_state::mode::loader_plugin) {
		router::route(plog::info, "logging::init", L"EACEMU_LOG_MODE=plugin, waiting for the log plugin");
	}
}

void logging::bind_libhv() {
	// The handler strips libhv's timestamp and level and re-emits through plog, which is
	// also what stops libhv writing its own libhv.YYYYMMDD.log.
	hv_log::install();
}

void logging::flush() {
	file_sink::instance().flush();
}

void logging::shutdown() {
	resize_watch_alive = false;
	log_bridge::stop();
	file_sink::instance().close();
}

void logging::bind_bridge() {
	if (log_state::current == log_state::mode::loader_file) {
		log_bridge::connect_now();
	}
}

void logging::set_level(const plog::Severity severity) {
	// libhv stays at verbose and plog is the only filter, so a record is never cut off
	// before the handler formats it.
	if (auto* logger = plog::get()) {
		logger->setMaxSeverity(severity);
	}
}