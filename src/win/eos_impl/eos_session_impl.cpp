#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

#include <plog/Log.h>

#include "../emulator_client.h"
#include "common/api/requests/login_request.h"
#include "common/api/requests/login_status_request.h"
#include "common/api/response/login_response.h"
#include "common/api/response/login_status_response.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_general_types.h"
#include "common/eos/eos_login_types.h"
#include "common/utils.h"
#include "eos_notification_impl.h"

namespace {
	// The game treats the callback as a round trip and starts its own retry clock if it
	// lands too fast.
	constexpr unsigned int CALLBACK_DELAY_MS = 400;

	// Mirrors the SDK: the transition is reported relative to the last status seen for
	// that user, so a logout surfaces as LoggedIn -> NotLoggedIn.
	std::mutex last_status_mutex;
	EOS_ProductUserId last_status_user = 0;
	EOS_ELoginStatus last_status = EOS_LS_NotLoggedIn;

	EOS_ELoginStatus record_status(const EOS_ProductUserId user, const EOS_ELoginStatus status) {
		std::lock_guard lock(last_status_mutex);
		const auto previous = last_status_user == user ? last_status : EOS_LS_NotLoggedIn;
		last_status_user = user;
		last_status = status;
		return previous;
	}
}

void login_callback(const EOS_Connect_OnLoginCallback completion_delegate, void* client_data, std::shared_ptr<login_response> response) {
	utils::sleep(CALLBACK_DELAY_MS);

	EOS_Connect_LoginCallbackInfo info{};
	info.ClientData = client_data;

	if (response == nullptr) {
		// The request never reached the server. Complete the delegate anyway, or the game
		// waits on a callback that is never coming.
		info.ResultCode = eos_result::UnexpectedError;
		PLOGE.printf("Login callback: request did not complete, reporting failure");
	} else {
		info.ResultCode = response->result_code;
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
	}

	if (completion_delegate == nullptr) {
		PLOGE.printf("Login completed with no completion delegate");
		return;
	}
	completion_delegate(&info);

	if (info.ResultCode != EOS_Success) {
		return;
	}

	notify_login_status_changed(record_status(info.LocalUserId, EOS_LS_LoggedIn), EOS_LS_LoggedIn, info.LocalUserId);
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Connect_Login(EOS_HConnect, const EOS_Connect_LoginOptions* options, void* client_data, const EOS_Connect_OnLoginCallback completion_delegate) {
	if (options == nullptr) {
		PLOGE.printf("EOS_Connect_Login called without options");
		return eos_result::InvalidParameters;
	}

	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		PLOGF.printf("EOS_Connect_Login called before EOS_Initialize");
		return eos_result::UnexpectedError;
	}

	auto request = std::make_shared<login_request>();
	request->api_version = options->ApiVersion;

	// Assigned straight from `options`, not round-tripped through a temporary
	// nullable_string: nullable_string(x).c_str() dangles the instant that statement ends
	// -- the temporary is destroyed before serialize() (called inside send_request() below)
	// ever reads credentials.Token/user_login_info.DisplayName/NsaIdToken. The pointers
	// below stay valid because `options` itself is guaranteed valid for this whole call.
	request->has_credentials = options->Credentials != nullptr;
	if (options->Credentials != nullptr) {
		request->credentials.ApiVersion = options->Credentials->ApiVersion;
		request->credentials.Token = options->Credentials->Token;
		request->credentials.Type = options->Credentials->Type;
	}

	request->has_login_info = options->UserLoginInfo != nullptr;
	if (options->UserLoginInfo != nullptr) {
		request->user_login_info.ApiVersion = options->UserLoginInfo->ApiVersion;
		request->user_login_info.DisplayName = options->UserLoginInfo->DisplayName;
		request->user_login_info.NsaIdToken = options->UserLoginInfo->NsaIdToken;
	}

	PLOGI.printf("Requesting login to proxy");
	auto response = client->send_request<login_response>(request);
	std::thread(login_callback, completion_delegate, client_data, response).detach();

	// EOS_Success means "accepted, the outcome arrives through the callback".
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_ELoginStatus)
DummyEOS_Connect_GetLoginStatus(EOS_HConnect, const EOS_ProductUserId LocalUserId) {
	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		PLOGF.printf("EOS_Connect_GetLoginStatus called before EOS_Initialize");
		return EOS_LS_NotLoggedIn;
	}

	auto request = std::make_shared<login_status_request>();
	request->user_id = LocalUserId;

	auto response = client->send_request<login_status_response>(request);
	if (response == nullptr) {
		PLOGE.printf("Login status request did not complete");
	}

	const EOS_ELoginStatus status = response != nullptr ? response->status : EOS_LS_NotLoggedIn;

	notify_login_status_changed(record_status(LocalUserId, status), status, LocalUserId);
	return status;
}