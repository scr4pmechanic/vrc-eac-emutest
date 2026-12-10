#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

#include <plog/Log.h>

#include "common/eos/eos_api.h"

// Every EOS notification-registration list (Connect auth expiration, login status,
// Achievements unlocked, AntiCheat client integrity violated, ...) has the same add/remove/
// snapshot shape; only the callback type differs. Each instance owns its own mutex and id
// counter, so unrelated registration kinds never serialize against each other and each
// kind's ids are its own independent sequence.
template <typename Fn>
class registration_list {
	struct entry {
		EOS_NotificationId id;
		void* client_data;
		Fn notification_fn;
	};

	std::mutex mutex_;
	// 0 is the "no notification" sentinel, so start at 1.
	std::atomic<EOS_NotificationId> next_id_ = 1;
	std::vector<entry> items_;

public:
	EOS_NotificationId add(const char* label, void* client_data, const Fn notification_fn) {
		if (notification_fn == nullptr) {
			PLOGE.printf("%s called without a callback", label);
			return 0;
		}

		const auto id = next_id_.fetch_add(1);
		{
			std::lock_guard lock(mutex_);
			items_.push_back({ id, client_data, notification_fn });
		}

		PLOGV.printf("%s registered: id=%llu", label, static_cast<unsigned long long>(id));
		return id;
	}

	void remove(const char* label, const EOS_NotificationId id) {
		std::lock_guard lock(mutex_);
		const auto removed = std::erase_if(items_, [id](const entry& current) {
			return current.id == id;
		});

		if (removed > 0) {
			PLOGV.printf("%s removed: id=%llu", label, static_cast<unsigned long long>(id));
		} else {
			PLOGW.printf("%s remove of unknown id: %llu", label, static_cast<unsigned long long>(id));
		}
	}

	std::vector<entry> snapshot() {
		std::lock_guard lock(mutex_);
		return items_;
	}
};
