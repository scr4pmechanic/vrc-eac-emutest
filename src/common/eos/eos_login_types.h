#pragma once

#include <cstdint>

#include "eos_api.h"

#pragma pack(push, 8)

struct EOS_Connect_LoginCallbackInfo {
	EOS_EResult ResultCode;
	void* ClientData;
	EOS_ProductUserId LocalUserId;
	EOS_ContinuanceToken ContinuanceToken;
};

struct EOS_Connect_Credentials {
	int32_t ApiVersion;
	const char* Token;
	int Type;
};

struct EOS_Connect_UserLoginInfo {
	int32_t ApiVersion;
	const char* DisplayName;
	const char* NsaIdToken;
};

struct EOS_Connect_LoginOptions {
	int32_t ApiVersion;
	EOS_Connect_Credentials* Credentials;
	EOS_Connect_UserLoginInfo* UserLoginInfo;
};

EOS_DECLARE_CALLBACK(EOS_Connect_OnLoginCallback, const EOS_Connect_LoginCallbackInfo*);

struct EOS_Connect_AddNotifyAuthExpirationOptions {
	int32_t ApiVersion;
};

struct EOS_Connect_AuthExpirationCallbackInfo {
	void* ClientData;
	EOS_ProductUserId LocalUserId;
};

EOS_DECLARE_CALLBACK(EOS_Connect_OnAuthExpirationCallback, const EOS_Connect_AuthExpirationCallbackInfo*);

struct EOS_Connect_AddNotifyLoginStatusChangedOptions {
	int32_t ApiVersion;
};

struct EOS_Connect_LoginStatusChangedCallbackInfo {
	void* ClientData;
	EOS_ProductUserId LocalUserId;
	EOS_ELoginStatus PreviousStatus;
	EOS_ELoginStatus CurrentStatus;
};

EOS_DECLARE_CALLBACK(EOS_Connect_OnLoginStatusChangedCallback, const EOS_Connect_LoginStatusChangedCallbackInfo*);

#pragma pack(pop)

// EOS_LS_* names. The trimmed enum carries the type but not these enumerators, which
// is why the call sites never resolved. Supplied here instead of as bare literals.
inline constexpr EOS_ELoginStatus EOS_LS_NotLoggedIn = static_cast<EOS_ELoginStatus>(0);
inline constexpr EOS_ELoginStatus EOS_LS_LoggedIn = static_cast<EOS_ELoginStatus>(2);