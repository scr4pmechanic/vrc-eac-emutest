#pragma once

#include <cstdint>

#include "eos_api.h"

#pragma pack(push, 8)

struct EOS_Achievements_AddNotifyAchievementsUnlockedOptions {
	int32_t ApiVersion;
};

struct EOS_Achievements_OnAchievementsUnlockedCallbackInfo {
	void* ClientData;
	EOS_ProductUserId UserId;
	const char** AchievementIds;
	uint32_t AchievementIdsCount;
};

EOS_DECLARE_CALLBACK(EOS_Achievements_OnAchievementsUnlockedCallback, const EOS_Achievements_OnAchievementsUnlockedCallbackInfo*);

struct EOS_Achievements_AddNotifyAchievementsUnlockedV2Options {
	int32_t ApiVersion;
};

struct EOS_Achievements_OnAchievementsUnlockedCallbackV2Info {
	void* ClientData;
	EOS_ProductUserId UserId;
	const char* AchievementId;
	uint64_t UnlockTime;
};

EOS_DECLARE_CALLBACK(EOS_Achievements_OnAchievementsUnlockedCallbackV2, const EOS_Achievements_OnAchievementsUnlockedCallbackV2Info*);

#pragma pack(pop)