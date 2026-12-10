#include "eos_notification_impl.h"

#include <cstdint>

#include <plog/Log.h>

#include "common/eos/eos_achievements_types.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_login_types.h"
#include "registration_list.h"

namespace {
	registration_list<EOS_Connect_OnAuthExpirationCallback> auth_expiration;
	registration_list<EOS_Connect_OnLoginStatusChangedCallback> login_status;
	registration_list<EOS_Achievements_OnAchievementsUnlockedCallback> achievements_unlocked;
	registration_list<EOS_Achievements_OnAchievementsUnlockedCallbackV2> achievements_unlocked_v2;

	// EOS_ProductUserId is an integer handle; %d through a variadic slot truncated it.
	unsigned long long as_id(EOS_ProductUserId user_id) {
		return static_cast<unsigned long long>(user_id);
	}
}

void notify_auth_expiration(EOS_ProductUserId local_user_id) {
	auto snapshot = auth_expiration.snapshot();
	if (snapshot.empty()) {
		return;
	}

	EOS_Connect_AuthExpirationCallbackInfo info{};
	info.LocalUserId = local_user_id;

	for (auto& registration : snapshot) {
		info.ClientData = registration.client_data;
		registration.notification_fn(&info);
	}

	PLOGD.printf("Auth expiration raised for user %llu (%d listener(s))",
		as_id(local_user_id), static_cast<int>(snapshot.size()));
}

void notify_login_status_changed(EOS_ELoginStatus previous_status, EOS_ELoginStatus current_status, EOS_ProductUserId local_user_id) {
	if (previous_status == current_status) {
		return;
	}

	auto snapshot = login_status.snapshot();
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

	PLOGD.printf("Login status changed %d -> %d for user %llu (%d listener(s))",
		static_cast<int>(previous_status), static_cast<int>(current_status),
		as_id(local_user_id), static_cast<int>(snapshot.size()));
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Connect_AddNotifyAuthExpiration(EOS_HConnect, const EOS_Connect_AddNotifyAuthExpirationOptions*, void* ClientData, const EOS_Connect_OnAuthExpirationCallback NotificationFn) {
	return auth_expiration.add("AddNotifyAuthExpiration", ClientData, NotificationFn);
}

EOS_DECLARE_FUNC(void)
DummyEOS_Connect_RemoveNotifyAuthExpiration(EOS_HConnect, const EOS_NotificationId InId) {
	auth_expiration.remove("RemoveNotifyAuthExpiration", InId);
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Connect_AddNotifyLoginStatusChanged(EOS_HConnect, const EOS_Connect_AddNotifyLoginStatusChangedOptions*, void* ClientData, const EOS_Connect_OnLoginStatusChangedCallback NotificationFn) {
	return login_status.add("AddNotifyLoginStatusChanged", ClientData, NotificationFn);
}

EOS_DECLARE_FUNC(void)
DummyEOS_Connect_RemoveNotifyLoginStatusChanged(EOS_HConnect, const EOS_NotificationId InId) {
	login_status.remove("RemoveNotifyLoginStatusChanged", InId);
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Achievements_AddNotifyAchievementsUnlocked(EOS_HAchievements, const EOS_Achievements_AddNotifyAchievementsUnlockedOptions*, void* ClientData, const EOS_Achievements_OnAchievementsUnlockedCallback NotificationFn) {
	return achievements_unlocked.add("AddNotifyAchievementsUnlocked", ClientData, NotificationFn);
}

EOS_DECLARE_FUNC(void)
DummyEOS_Achievements_RemoveNotifyAchievementsUnlocked(EOS_HAchievements, const EOS_NotificationId InId) {
	achievements_unlocked.remove("RemoveNotifyAchievementsUnlocked", InId);
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_Achievements_AddNotifyAchievementsUnlockedV2(EOS_HAchievements, const EOS_Achievements_AddNotifyAchievementsUnlockedV2Options*, void* ClientData, const EOS_Achievements_OnAchievementsUnlockedCallbackV2 NotificationFn) {
	return achievements_unlocked_v2.add("AddNotifyAchievementsUnlockedV2", ClientData, NotificationFn);
}

EOS_DECLARE_FUNC(void)
DummyEOS_Achievements_RemoveNotifyAchievementsUnlockedV2(EOS_HAchievements, const EOS_NotificationId InId) {
	achievements_unlocked_v2.remove("RemoveNotifyAchievementsUnlockedV2", InId);
}