#include "log_bridge.h"

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace {
	// The first attempt lands just past DllMain. The plugin cannot be loaded that early,
	// so an immediate try only burns one CreateFile.
	constexpr ULONGLONG FIRST_ATTEMPT_MS = 100;

	// Tight while the loader is still starting, then progressively slower. The plugin
	// loads about a second in, so the fast window covers every case that works. The long
	// tail only covers "the plugin is installed but its load failed", which costs one
	// failed open per interval.
	constexpr ULONGLONG FAST_RETRY_MS = 250;
	constexpr ULONGLONG FAST_RETRY_UNTIL_MS = 5000;
	constexpr ULONGLONG MEDIUM_RETRY_MS = 2000;
	constexpr ULONGLONG MEDIUM_RETRY_UNTIL_MS = 30000;
	constexpr ULONGLONG SLOW_RETRY_MS = 5000;

	// One report per reason per interval. A failed open would otherwise repeat four times
	// a second, and the file already carries the records themselves.
	constexpr ULONGLONG REPORT_INTERVAL_MS = 60000;

	// Replayed into the plugin when it connects. Past this the oldest go; the file holds
	// the same window, so nothing is lost outright.
	constexpr size_t MAX_HELD_FRAMES = 2048;

	// Handshake the plugin answers with. A pipe that accepts the connection but does not
	// answer is a different plugin, or a stale one, and is rejected.
	constexpr char GREETING[] = "EACEMU1\n";
	constexpr size_t GREETING_SIZE = sizeof(GREETING) - 1;

	// Ceiling on one frame, so a runaway format string cannot make the plugin allocate
	// wildly.
	constexpr size_t MAX_FRAME_BYTES = 1u << 20;

	enum class state { idle, connected, stopped };

	// Recursive and condition_variable_any because the reporter is invoked while the
	// lock is held and writes through the sinks.
	std::recursive_mutex mutex;
	std::condition_variable_any cv;

	std::thread worker;
	std::deque<std::string> queue;

	std::string pipe_name;
	HANDLE pipe = INVALID_HANDLE_VALUE;
	state current = state::idle;

	ULONGLONG first_attempt = 0;
	ULONGLONG next_attempt = 0;
	ULONGLONG last_report = 0;
	std::string reported_reason;

	// Qualified: `reporter` belongs to the namespace, not to this anonymous one.
	log_bridge::reporter report_fn = nullptr;
	const char* failure = "not attempted";
	bool started = false;

	std::string to_utf8(const wchar_t* text) {
		if (text == nullptr || *text == L'\0') {
			return {};
		}

		const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
		if (size <= 0) {
			return {};
		}

		// size includes the terminator; the buffer is null-terminated past its size, so
		// writing all of it fits exactly.
		std::string narrow(static_cast<size_t>(size - 1), '\0');
		WideCharToMultiByte(CP_UTF8, 0, text, -1, narrow.data(), size, nullptr, nullptr);
		return narrow;
	}

	// uint32 little-endian, which is what BitConverter.ToInt32 expects on the other end.
	void append_length(std::string& out, const uint32_t value) {
		out.push_back(static_cast<char>(value & 0xFF));
		out.push_back(static_cast<char>((value >> 8) & 0xFF));
		out.push_back(static_cast<char>((value >> 16) & 0xFF));
		out.push_back(static_cast<char>((value >> 24) & 0xFF));
	}

	// Layout: uint32 length, uint8 severity, uint8 function length, function, message.
	// The length covers everything after itself.
	std::string encode(const plog::Severity severity, const char* function, const std::wstring& message) {
		const auto level = severity == plog::warning
			? 1
			: (severity == plog::error || severity == plog::fatal ? 2 : 0);

		// Already UTF-8: the function name is a compiler literal.
		std::string name = function != nullptr ? function : "";
		if (name.size() > 255) {
			name.resize(255);
		}

		std::string body = to_utf8(message.c_str());
		if (body.size() > MAX_FRAME_BYTES) {
			body.resize(MAX_FRAME_BYTES);
		}

		const auto length = static_cast<uint32_t>(2 + name.size() + body.size());

		std::string frame;
		frame.reserve(4 + length);
		append_length(frame, length);
		frame.push_back(static_cast<char>(level));
		frame.push_back(static_cast<char>(name.size()));
		frame += name;
		frame += body;
		return frame;
	}

	bool write_all(const HANDLE target, const char* data, const size_t size) {
		size_t sent = 0;
		while (sent < size) {
			DWORD written = 0;
			if (!WriteFile(target, data + sent, static_cast<DWORD>(size - sent), &written, nullptr)) {
				return false;
			}
			if (written == 0) {
				return false;
			}
			sent += written;
		}
		return true;
	}

	// Lock held.
	void report_locked(const bool connected, const char* reason) {
		if (report_fn == nullptr) {
			return;
		}

		if (connected) {
			reported_reason.clear();
			report_fn(true, "connected");
			return;
		}

		const auto now = GetTickCount64();
		if (reported_reason == reason && now - last_report < REPORT_INTERVAL_MS) {
			return;
		}

		reported_reason = reason;
		last_report = now;
		report_fn(false, reason);
	}

	// Lock held.
	bool connect_locked() {
		// GENERIC_WRITE only: the pipe is one-way, the plugin never answers.
		const HANDLE candidate = CreateFileA(pipe_name.c_str(), GENERIC_WRITE, 0, nullptr,
			OPEN_EXISTING, 0, nullptr);
		if (candidate == INVALID_HANDLE_VALUE) {
			failure = GetLastError() == ERROR_PIPE_BUSY
				? "the plugin pipe is busy"
				: "the plugin is not listening";
			return false;
		}

		if (!write_all(candidate, GREETING, GREETING_SIZE)) {
			CloseHandle(candidate);
			failure = "the plugin closed during the handshake";
			return false;
		}

		pipe = candidate;
		current = state::connected;
		failure = "connected";
		return true;
	}

	// Lock held.
	void disconnect_locked(const char* reason) {
		if (pipe != INVALID_HANDLE_VALUE) {
			CloseHandle(pipe);
			pipe = INVALID_HANDLE_VALUE;
		}

		current = state::idle;
		failure = reason;

		// A dropped pipe is usually a restart, so go back to the fast cadence rather than
		// continuing the schedule a long session had already climbed.
		first_attempt = 0;
		next_attempt = GetTickCount64() + FAST_RETRY_MS;
	}

	void worker_loop() {
		std::unique_lock lock(mutex);

		while (current != state::stopped) {
			if (current == state::connected) {
				if (queue.empty()) {
					cv.wait(lock);
					continue;
				}

				// The write happens outside the lock so a slow reader cannot stall the
				// threads that are logging.
				std::string frame = std::move(queue.front());
				queue.pop_front();
				lock.unlock();
				const bool ok = write_all(pipe, frame.data(), frame.size());
				lock.lock();

				if (!ok) {
					disconnect_locked("the plugin stopped reading");
				}
				continue;
			}

			const auto now = GetTickCount64();
			if (now < next_attempt) {
				cv.wait_for(lock, std::chrono::milliseconds(next_attempt - now));
				continue;
			}

			if (first_attempt == 0) {
				first_attempt = now;
			}

			if (connect_locked()) {
				report_locked(true, nullptr);
				continue;
			}

			report_locked(false, failure);

			const auto elapsed = now - first_attempt;
			next_attempt = now + (elapsed >= MEDIUM_RETRY_UNTIL_MS
				? SLOW_RETRY_MS
				: (elapsed >= FAST_RETRY_UNTIL_MS ? MEDIUM_RETRY_MS : FAST_RETRY_MS));
		}
	}
}

void log_bridge::set_reporter(const reporter fn) {
	std::lock_guard lock(mutex);
	report_fn = fn;
}

void log_bridge::start() {
	std::lock_guard lock(mutex);
	if (started) {
		return;
	}

	started = true;
	// Per process, so two games at once cannot cross their records.
	pipe_name = "\\\\.\\pipe\\eac-emu-log-" + std::to_string(GetCurrentProcessId());
	next_attempt = GetTickCount64() + FIRST_ATTEMPT_MS;
	worker = std::thread(worker_loop);
}

void log_bridge::connect_now() {
	std::lock_guard lock(mutex);
	if (!started || current != state::idle) {
		return;
	}

	first_attempt = 0;
	next_attempt = 0;
	cv.notify_one();
}

bool log_bridge::is_connected() {
	std::lock_guard lock(mutex);
	return current == state::connected;
}

void log_bridge::write(const plog::Severity severity, const char* function, const std::wstring& message) {
	std::lock_guard lock(mutex);
	if (!started || current == state::stopped) {
		return;
	}

	queue.push_back(encode(severity, function, message));
	if (queue.size() > MAX_HELD_FRAMES) {
		queue.pop_front();
	}

	// Only worth a wake while a reader exists. Idle attempts run on their own timer.
	if (current == state::connected) {
		cv.notify_one();
	}
}

void log_bridge::stop() {
	std::unique_lock lock(mutex);
	if (!started || current == state::stopped) {
		return;
	}

	current = state::stopped;
	cv.notify_all();
	lock.unlock();

	if (worker.joinable()) {
		worker.join();
	}
}