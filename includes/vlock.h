#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

// Single-shot handoff for an asynchronous EOS callback. `wait_for` is the
// bounded form; `wait` parks until the callback fires, so only use it when a
// callback is guaranteed.
template <typename T>
class vlock {
	std::mutex m;
	std::condition_variable cv;
	T val{};
	bool ready = false;

public:
	void set_callback(T value) {
		{
			std::lock_guard lock(m);
			val = std::move(value);
			ready = true;
		}
		cv.notify_one();
	}

	T wait() {
		std::unique_lock lock(m);
		cv.wait(lock, [this] { return ready; });
		return val;
	}

	bool wait_for(std::chrono::milliseconds timeout) {
		std::unique_lock lock(m);
		return cv.wait_for(lock, timeout, [this] { return ready; });
	}

	[[nodiscard]] bool is_ready() const {
		std::lock_guard lock(m);
		return ready;
	}

	// Readable only after wait()/wait_for() returned true.
	T get() const {
		return val;
	}

	void reset() {
		std::lock_guard lock(m);
		val = T{};
		ready = false;
	}
};