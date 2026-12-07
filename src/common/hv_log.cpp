#include "hv_log.h"

#include <atomic>
#include <cstring>
#include <string>

#include <hv/hlog.h>
#include <plog/Log.h>

namespace {
	// Matched with surrounding spaces, so "WARN" cannot swallow the front of "WARNING".
	constexpr const char* LEVEL_TOKENS[] = { "VERBOSE", "DEBUG", "INFO", "WARNING", "WARN", "ERROR", "FATAL" };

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

	// Named to keep the [forward_libhv] tag the plog pattern already prints.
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

		// libhv's default format is "<date> <time> <LEVEL> <message> tid=<n> [<file>:<line>:<func>]".
		// Everything up to and including the level token is dropped: plog supplies the
		// timestamp and the severity, and the tid and origin tag stay in the message.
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
			// libhv pads the level to a fixed width ("INFO  ", "WARN   "), so the run of
			// spaces after the token has to go too, not just one separator.
			const auto start = padded.find_first_not_of(' ', best + std::strlen(matched) + 1);
			message = start == std::string::npos ? std::string() : padded.substr(start);

			while (!message.empty() && message.back() == ' ') {
				message.pop_back();
			}
		}

		if (message.empty()) {
			return;
		}

		// The transport probe greets a TLS listener with a plain request. OpenSSL reports
		// that as a protocol error and libhv repeats it as a handshake failure, so every
		// session starts with two errors that are not faults. The repeat is only demoted
		// when it directly follows, so a real handshake failure still shows as one.
		static thread_local bool probe_alert = false;
		auto severity = severity_of(level);

		if (message.find("SSL routines::http request") != std::string::npos) {
			severity = plog::info;
			probe_alert = true;
		} else if (probe_alert && message.find("tls server handshake failed") != std::string::npos) {
			severity = plog::info;
			probe_alert = false;
		} else {
			probe_alert = false;
		}

		switch (severity) {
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

	// Everything reaches the handler and plog decides, so plog's level is the only one
	// that filters anything. Replacing the handler is also what keeps libhv from writing
	// its own rotating file next to the plog one.
	hlog_set_level(LOG_LEVEL_VERBOSE);
	hlog_set_handler(forward_libhv);
}