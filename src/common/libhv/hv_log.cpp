#include "common/libhv/hv_log.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>

#include <hv/hlog.h>
#undef LOGD
#undef LOGI
#undef LOGW
#undef LOGE
#undef LOGF
#include <plog/Log.h>

namespace {
	constexpr const char* LEVEL_TOKENS[] = { "VERBOSE", "DEBUG", "INFO", "WARNING", "WARN", "ERROR", "FATAL" };

	// libhv logs its loop bookkeeping and every HTTP completion at info. With one client that
	// is two dozen lines per launch and one line per /task.
	constexpr const char* QUIET[] = {
		"hloop_new",
		"hloop_run",
		"hloop_stop",
		"hloop_free",
		"EventLoop",
		"]=>[",
	};

	// The probe alert and libhv's repeat of it can land on different threads, so this is a
	// timestamp rather than a thread_local flag.
	std::mutex alert_mutex;
	std::chrono::steady_clock::time_point alert_at{};
	constexpr auto ALERT_WINDOW = std::chrono::milliseconds(500);

	plog::Severity severity_of(const int level) {
		switch (level) {
		case LOG_LEVEL_VERBOSE:
			return plog::verbose;
		case LOG_LEVEL_DEBUG:
			return plog::debug;
		case LOG_LEVEL_INFO:
			return plog::info;
		case LOG_LEVEL_WARN:
			return plog::warning;
		case LOG_LEVEL_ERROR:
			return plog::error;
		default:
			return plog::fatal;
		}
	}

	void forward_libhv(const int level, const char* buf, const int len) {
		if (buf == nullptr || len <= 0) {
			return;
		}

		std::string line(buf, static_cast<size_t>(len));
		while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
			line.pop_back();
		}
		if (line.empty()) {
			return;
		}

		// Strip libhv's "<date> <time> <LEVEL> " prefix so plog provides timestamp/severity.
		const std::string padded = " " + line + " ";
		std::string message = line;
		size_t best = std::string::npos;
		const char* matched = nullptr;

		for (const char* token : LEVEL_TOKENS) {
			const auto needle = std::string(" ") + token + " ";
			const auto at = padded.find(needle);
			if (at != std::string::npos && (best == std::string::npos || at < best)) {
				best = at;
				matched = token;
			}
		}

		if (matched != nullptr) {
			const auto start = padded.find_first_not_of(' ', best + std::strlen(matched) + 1);
			message = start == std::string::npos ? std::string() : padded.substr(start);

			while (!message.empty() && message.back() == ' ') {
				message.pop_back();
			}
		}

		if (message.empty()) {
			return;
		}

		// The transport probe opens a plaintext request against the TLS port, so every
		// session starts with an OpenSSL protocol error and libhv's repeat of it. Neither is
		// a fault; drop both rather than printing a pair of errors per launch.
		if (message.find("SSL routines::http request") != std::string::npos) {
			std::lock_guard lock(alert_mutex);
			alert_at = std::chrono::steady_clock::now();
			return;
		}

		if (message.find("tls server handshake failed") != std::string::npos) {
			std::lock_guard lock(alert_mutex);
			const bool paired = alert_at.time_since_epoch().count() != 0
				&& std::chrono::steady_clock::now() - alert_at < ALERT_WINDOW;
			alert_at = {};
			if (paired) {
				return;
			}
		}

		for (const char* quiet : QUIET) {
			if (message.find(quiet) != std::string::npos) {
				return;
			}
		}

		switch (severity_of(level)) {
		case plog::verbose:
			PLOGV.printf("%s", message.c_str());
			break;
		case plog::debug:
			PLOGD.printf("%s", message.c_str());
			break;
		case plog::info:
			PLOGI.printf("%s", message.c_str());
			break;
		case plog::warning:
			PLOGW.printf("%s", message.c_str());
			break;
		case plog::error:
			PLOGE.printf("%s", message.c_str());
			break;
		default:
			PLOGF.printf("%s", message.c_str());
			break;
		}
	}
}

void hv_log::install() {
	static std::atomic<bool> installed = false;
	if (installed.exchange(true)) {
		return;
	}

	// Let plog handle filtering and avoid libhv creating its own rotating log file.
	hlog_set_level(LOG_LEVEL_VERBOSE);
	hlog_set_handler(forward_libhv);
}