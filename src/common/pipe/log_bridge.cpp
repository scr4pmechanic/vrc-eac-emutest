#include "common/pipe/log_bridge.h"

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace {
	// Fast while the loader starts, then backs off to medium and slow retries.
	constexpr ULONGLONG FAST_RETRY_MS = 250;
	constexpr ULONGLONG FAST_RETRY_UNTIL_MS = 5000;
	constexpr ULONGLONG MEDIUM_RETRY_MS = 2000;
	constexpr ULONGLONG MEDIUM_RETRY_UNTIL_MS = 30000;
	constexpr ULONGLONG SLOW_RETRY_MS = 5000;

	constexpr ULONGLONG REPORT_INTERVAL_MS = 60000;
	constexpr size_t MAX_HELD_FRAMES = 2048;

	// Handshake expected from the plugin to distinguish it from a stale/other pipe.
	constexpr char GREETING[] = "EACEMU1\n";
	constexpr size_t GREETING_SIZE = sizeof(GREETING) - 1;

	// Cap per-frame body size to avoid runaway allocations.
	constexpr size_t MAX_FRAME_BYTES = 1u << 20;

	enum class state { idle, connected, stopped };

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

	log_bridge::reporter report_fn = nullptr;
	const char* failure = "not attempted";
	bool started = false;

	std::string to_utf8(const wchar_t* value) {
		if (value == nullptr || *value == L'\0') {
			return {};
		}

		const int size = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
		if (size <= 0) {
			return {};
		}

		// `size` includes the null terminator.
		std::string narrow(static_cast<size_t>(size - 1), '\0');
		WideCharToMultiByte(CP_UTF8, 0, value, -1, narrow.data(), size, nullptr, nullptr);
		return narrow;
	}

	// Little-endian uint32 for BitConverter.ToInt32.
	void append_length(std::string& out, const uint32_t value) {
		for (int shift = 0; shift < 32; shift += 8) {
			out.push_back(static_cast<char>((value >> shift) & 0xFF));
		}
	}

	// Wire layout: uint32 length, uint8 severity, uint8 func_len, func, message.
	std::string encode(const plog::Severity severity, const char* function, const std::wstring& message) {
		const auto level = severity == plog::warning
			? 1
			: (severity == plog::error || severity == plog::fatal ? 2 : 0);

		std::string name = function != nullptr ? function : "";
		if (name.size() > 255) {
			name.resize(255);
		}

		std::string body = to_utf8(message.c_str());
		if (body.size() > MAX_FRAME_BYTES) {
			body.resize(MAX_FRAME_BYTES);
		}

		std::string frame;
		frame.reserve(6 + name.size() + body.size());
		append_length(frame, static_cast<uint32_t>(2 + name.size() + body.size()));
		frame.push_back(static_cast<char>(level));
		frame.push_back(static_cast<char>(name.size()));
		frame += name;
		frame += body;
		return frame;
	}

	bool write_all(const HANDLE target, const char* data, const size_t size) {
		for (size_t sent = 0; sent < size;) {
			DWORD written = 0;
			if (!WriteFile(target, data + sent, static_cast<DWORD>(size - sent), &written, nullptr)
				|| written == 0) {
				return false;
			}
			sent += written;
		}
		return true;
	}

	// Caller holds `mutex`.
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

	// Caller holds `mutex`.
	bool connect_locked() {
		// One-way pipe; plugin does not write back.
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

	// Caller holds `mutex`.
	void disconnect_locked(const char* reason) {
		if (pipe != INVALID_HANDLE_VALUE) {
			CloseHandle(pipe);
			pipe = INVALID_HANDLE_VALUE;
		}

		current = state::idle;
		failure = reason;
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

				// Write outside the lock so a slow reader does not stall logging callers.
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
	pipe_name = "\\\\.\\pipe\\eac-emu-log-" + std::to_string(GetCurrentProcessId());
	next_attempt = 0;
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

void log_bridge::write(const plog::Severity severity, const char* function, const std::wstring& message) {
	std::lock_guard lock(mutex);
	if (!started || current == state::stopped) {
		return;
	}

	queue.push_back(encode(severity, function, message));
	if (queue.size() > MAX_HELD_FRAMES) {
		queue.pop_front();
	}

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