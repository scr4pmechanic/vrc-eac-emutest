#include "eos_notification_impl.h"

#include <atomic>
#include <mutex>
#include <vector>

#include "common/eos/eos_achievements_types.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_login_types.h"
#include "plog/Log.h"

namespace {
	struct auth_expiration_registration {
		EOS_NotificationId id;
		void* client_data;
		EOS_Connect_OnAuthExpirationCallback notification_fn;
	};

	struct login_status_registration {
		EOS_NotificationId id;
		void* client_data;
		EOS_Connect_OnLoginStatusChangedCallback notification_fn;
	};

	struct achievements_unlocked_registration {
		EOS_NotificationId id;
		void* client_data;
		EOS_Achievements_OnAchievementsUnlockedCallback notification_fn;
	};

	struct achievements_unlocked_v2_registration {
		EOS_NotificationId id;
		void* client_data;
		EOS_Achievements_OnAchievementsUnlockedCallbackV2 notification_fn;
	};

	std::mutex registrations_mutex;
	std::vector<auth_expiration_registration> auth_expiration_registrations;
	std::vector<login_status_registration> login_status_registrations;
	std::vector<achievements_unlocked_registration> achievements_unlocked_registrations;
	std::vector<achievements_unlocked_v2_registration> achievements_unlocked_v2_registrations;

	// 0 is the "no notification" sentinel, so start at 1.
	std::atomic<EOS_NotificationId> next_notification_id = 1;
}

void notify_auth_expiration(EOS_ProductUserId local_user_id) {
	std::vector<auth_expiration_registration> snapshot;
	{
		std::lock_guard lock(registrations_mutex);
		snapshot = auth_expiration_registrations;
	}

	if (snapshot.empty()) {
		return;
	}

	EOS_Connect_AuthExpirationCallbackInfo info{};
	info.LocalUserId = local_user_id;

	for (auto& registration : snapshot) {
		info.ClientData = registration.client_data;
		registration.notification_fn(&info);
	}

	PLOGD.printf("Auth expiration raised for user %d (%d listener(s))",
		local_user_id, static_cast<int>(snapshot.size()));
}

void notify_login_status_changed(EOS_ELoginStatus previous_status, EOS_ELoginStatus current_status, EOS_ProductUserId local_user_id) {
	if (previous_status == current_status) {
		return;
	}

	std::vector<login_status_registration> snapshot;
	{
		std::lock_guard lock(registrations_mutex);
		snapshot = login_status_registrations;
	}

	if (snapshot.empty()) {
		return;
	}

	EOS_Connect_LoginStatusChangedCallbackInfo info{};
	info.LocalUserId = local_user_id;
	info.PreviousStatus = previous_status;
	info.CurrentStatus = current_status;

	for (auto& registration : snapshot) {
		info.ClientData = registration.client_data;
		registration.notification_fn(&info);
	}

	PLOGD.printf("Login status changed %d -> %d for user %d (%d listener(s))",
		previous_status, current_status, local_user_id, static_cast<int>(snapshot.size()));
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Connect_AddNotifyAuthExpiration(EOS_HConnect Handle, const EOS_Connect_AddNotifyAuthExpirationOptions* Options, void* ClientData, const EOS_Connect_OnAuthExpirationCallback NotificationFn) {
	if (NotificationFn == nullptr) {
		PLOGE.printf("AddNotifyAuthExpiration called without a callback");
		return 0;
	}

	const auto id = next_notification_id.fetch_add(1);
	{
		std::lock_guard lock(registrations_mutex);
		auth_expiration_registrations.push_back({id, ClientData, NotificationFn});
	}

	// DummyEOS_Connect_AddNotifyAuthExpiration
	PLOGV.printf("AddNotifyAuthExpiration registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(void)
DummyEOS_Connect_RemoveNotifyAuthExpiration(EOS_HConnect Handle, EOS_NotificationId InId) {
	std::lock_guard lock(registrations_mutex);
	for (auto it = auth_expiration_registrations.begin(); it != auth_expiration_registrations.end(); ++it) {
		if (it->id == InId) {
			auth_expiration_registrations.erase(it);
			// DummyEOS_Connect_RemoveNotifyAuthExpiration
			PLOGV.printf("AddNotifyAuthExpiration removed: id=%llu", static_cast<unsigned long long>(InId));
			return;
		}
	}

	PLOGW.printf("AddNotifyAuthExpiration remove of unknown id: %llu", static_cast<unsigned long long>(InId));
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Connect_AddNotifyLoginStatusChanged(EOS_HConnect Handle, const EOS_Connect_AddNotifyLoginStatusChangedOptions* Options, void* ClientData, const EOS_Connect_OnLoginStatusChangedCallback NotificationFn) {
	if (NotificationFn == nullptr) {
		PLOGE.printf("AddNotifyLoginStatusChanged called without a callback");
		return 0;
	}

	const auto id = next_notification_id.fetch_add(1);
	{
		std::lock_guard lock(registrations_mutex);
		login_status_registrations.push_back({id, ClientData, NotificationFn});
	}

	// DummyEOS_Connect_AddNotifyLoginStatusChanged
	PLOGV.printf("AddNotifyLoginStatusChanged registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(void)
DummyEOS_Connect_RemoveNotifyLoginStatusChanged(EOS_HConnect Handle, EOS_NotificationId InId) {
	std::lock_guard lock(registrations_mutex);
	for (auto it = login_status_registrations.begin(); it != login_status_registrations.end(); ++it) {
		if (it->id == InId) {
			login_status_registrations.erase(it);
			// DummyEOS_Connect_RemoveNotifyLoginStatusChanged
			PLOGV.printf("AddNotifyLoginStatusChanged removed: id=%llu", static_cast<unsigned long long>(InId));
			return;
		}
	}

	PLOGW.printf("AddNotifyLoginStatusChanged remove of unknown id: %llu", static_cast<unsigned long long>(InId));
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Achievements_AddNotifyAchievementsUnlocked(EOS_HAchievements Handle, const EOS_Achievements_AddNotifyAchievementsUnlockedOptions* Options, void* ClientData, const EOS_Achievements_OnAchievementsUnlockedCallback NotificationFn) {
	if (NotificationFn == nullptr) {
		PLOGE.printf("AddNotifyAchievementsUnlocked called without a callback");
		return 0;
	}

	const auto id = next_notification_id.fetch_add(1);
	{
		std::lock_guard lock(registrations_mutex);
		achievements_unlocked_registrations.push_back({id, ClientData, NotificationFn});
	}

	// DummyEOS_Achievements_AddNotifyAchievementsUnlocked
	PLOGV.printf("AddNotifyAchievementsUnlocked registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(void)
DummyEOS_Achievements_RemoveNotifyAchievementsUnlocked(EOS_HAchievements Handle, EOS_NotificationId InId) {
	std::lock_guard lock(registrations_mutex);
	for (auto it = achievements_unlocked_registrations.begin(); it != achievements_unlocked_registrations.end(); ++it) {
		if (it->id == InId) {
			achievements_unlocked_registrations.erase(it);
			return;
		}
	}
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Achievements_AddNotifyAchievementsUnlockedV2(EOS_HAchievements Handle, const EOS_Achievements_AddNotifyAchievementsUnlockedV2Options* Options, void* ClientData, const EOS_Achievements_OnAchievementsUnlockedCallbackV2 NotificationFn) {
	if (NotificationFn == nullptr) {
		PLOGE.printf("AddNotifyAchievementsUnlockedV2 called without a callback");
		return 0;
	}

	const auto id = next_notification_id.fetch_add(1);
	{
		std::lock_guard lock(registrations_mutex);
		achievements_unlocked_v2_registrations.push_back({id, ClientData, NotificationFn});
	}

	// DummyEOS_Achievements_AddNotifyAchievementsUnlockedV2
	PLOGV.printf("AddNotifyAchievementsUnlockedV2 registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(void)
DummyEOS_Achievements_RemoveNotifyAchievementsUnlockedV2(EOS_HAchievements Handle, EOS_NotificationId InId) {
	std::lock_guard lock(registrations_mutex);
	for (auto it = achievements_unlocked_v2_registrations.begin(); it != achievements_unlocked_v2_registrations.end(); ++it) {
		if (it->id == InId) {
			achievements_unlocked_v2_registrations.erase(it);
			return;
		}
	}
}