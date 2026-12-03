#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

template <typename T>
class vlock {
	std::mutex m;
	std::condition_variable cv;
	T val{};
	bool ready = false;
public:
	void set_callback(T val) {
		{
			std::lock_guard lk(m);
			this->val = val;
			ready = true;
		}
		cv.notify_one();
	}

	T wait() {
		std::unique_lock lk(m);
		cv.wait(lk, [this] { return ready; });
		return val;
	}

	bool wait_for(std::chrono::milliseconds timeout) {
		std::unique_lock lk(m);
		return cv.wait_for(lk, timeout, [this] { return ready; });
	}

	T get() const { return val; }
};