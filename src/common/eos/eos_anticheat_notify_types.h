#pragma once

#include <cstdint>

#include "eos_api.h"

#pragma pack(push, 8)

struct EOS_AntiCheatClient_AddNotifyClientIntegrityViolatedOptions {
	int32_t ApiVersion;
};

struct EOS_AntiCheatClient_ClientIntegrityViolatedCallbackInfo {
	void* ClientData;
	int32_t ViolationType;
	const char* ViolationMessage;
};

EOS_DECLARE_CALLBACK(EOS_AntiCheatClient_OnClientIntegrityViolatedCallback, const EOS_AntiCheatClient_ClientIntegrityViolatedCallbackInfo*);

#pragma pack(pop)