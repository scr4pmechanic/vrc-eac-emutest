#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

// Single-shot handoff for an asynchronous EOS callback. `wait_for` is the
// bounded form; `wait` parks until the callback fires, so only use it when a
// callback is guaranteed.
template <typename T>
class vlock {
	// Mutable so the const observers below can take it. Without that they would either
	// fail to compile or read `val` unlocked while a callback writes it.
	mutable std::mutex m;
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

	// Safe from any thread now.
	T get() const {
		std::lock_guard lock(m);
		return val;
	}

	void reset() {
		std::lock_guard lock(m);
		val = T{};
		ready = false;
	}
};