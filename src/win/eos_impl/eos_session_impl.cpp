#include <mutex>
#include <thread>

#include "../emulator_client.h"
#include "common/api/requests/login_request.h"
#include "common/api/requests/login_status_request.h"
#include "common/api/response/login_response.h"
#include "common/api/response/login_status_response.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_login_types.h"
#include "common/utils.h"
#include "eos_notification_impl.h"

namespace {
	// Mirrors what the real SDK does: the transition is reported relative to the last
	// status observed for that user, so a logout surfaces as LoggedIn -> NotLoggedIn.
	std::mutex last_status_mutex;
	EOS_ProductUserId last_status_user = 0;
	EOS_ELoginStatus last_status = 0;  // EOS_LS_NotLoggedIn
}

void login_callback(const EOS_Connect_OnLoginCallback completion_delegate, void* client_data, std::shared_ptr<login_response> response) {
	utils::sleep(400);
	EOS_Connect_LoginCallbackInfo info{};
	info.ResultCode = response->result_code;
	info.ClientData = client_data;
	info.LocalUserId = response->local_user_id;
	info.ContinuanceToken = response->continuance_token;

	if (info.ResultCode == EOS_Success) {
		PLOGD.printf("Login callback: success, user_id=%llu", static_cast<unsigned long long>(info.LocalUserId));
	} else {
		PLOGD.printf("Login callback: failed with %d, user_id=%llu, continuance=%llu",
			info.ResultCode,
			static_cast<unsigned long long>(info.LocalUserId),
			static_cast<unsigned long long>(info.ContinuanceToken));
	}

	completion_delegate(&info);

	if (info.ResultCode != EOS_Success) {
		return;
	}

	EOS_ELoginStatus previous;
	{
		std::lock_guard lock(last_status_mutex);
		previous = (last_status_user == info.LocalUserId) ? last_status : 0;  // EOS_LS_NotLoggedIn
		last_status_user = info.LocalUserId;
		last_status = 2;  // EOS_LS_LoggedIn
	}

	notify_login_status_changed(previous, 2 /* EOS_LS_LoggedIn */, info.LocalUserId);
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Connect_Login(EOS_HConnect handle, const EOS_Connect_LoginOptions* options, void* client_data, const EOS_Connect_OnLoginCallback completion_delegate) {
	auto request = std::make_shared<login_request>();
	request->api_version = options->ApiVersion;

	request->has_credentials = options->Credentials != nullptr;
	if (options->Credentials != nullptr) {
		request->credentials.ApiVersion = options->Credentials->ApiVersion;
		request->credentials.Token = nullable_string(options->Credentials->Token);
		request->credentials.Type = options->Credentials->Type;
	}

	request->has_login_info = options->UserLoginInfo != nullptr;
	if (options->UserLoginInfo != nullptr) {
		request->user_login_info.ApiVersion = options->UserLoginInfo->ApiVersion;
		request->user_login_info.DisplayName = nullable_string(options->UserLoginInfo->DisplayName);
		request->user_login_info.NsaIdToken = nullable_string(options->UserLoginInfo->NsaIdToken);
	}

	PLOGI.printf("Requesting login to proxy");
	auto response = emulator_client::get_instance()->send_request<login_response>(request);
	std::thread(login_callback, completion_delegate, client_data, response).detach();

	// EOS_Success means "accepted, the outcome arrives through the callback". This
	// used to be void, so the game read whatever was left in the return register.
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_ELoginStatus)
DummyEOS_Connect_GetLoginStatus(EOS_HConnect Handle, EOS_ProductUserId LocalUserId) {
	auto request = std::make_shared<login_status_request>();
	request->user_id = LocalUserId;

	auto response = emulator_client::get_instance()->send_request<login_status_response>(request);
	const EOS_ELoginStatus status = response->status;

	EOS_ELoginStatus previous;
	{
		std::lock_guard lock(last_status_mutex);
		previous = (last_status_user == LocalUserId) ? last_status : 0;  // EOS_LS_NotLoggedIn
		last_status_user = LocalUserId;
		last_status = status;
	}

	notify_login_status_changed(previous, status, LocalUserId);
	return status;
}