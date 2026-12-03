#include "login_handler.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <plog/Log.h>

#include "vlock.h"
#include "common/api/requests/login_request.h"
#include "common/api/response/login_response.h"
#include "common/eos/eos_login_types.h"

#include "../eos/eos_connect.h"
#include "../eos/eos_platform.h"
#include "../servers/websocket_server.h"

namespace {
	// VRChat re-sends EOS_Connect_Login with the byte-identical token when
	// GetLoginStatus has not reported LoggedIn inside its retry window (observed at
	// ~600 ms). Running the second one as a fresh backend auth replaces the first
	// session's continuance token and leaves the game holding the stale one, which
	// is what makes it look like two clients logging in at once.
	//
	// The mutex serializes logins: two auths in flight complete out of order and the
	// loser's token is what gets stored, so the cache has to be written and read
	// under it. A repeat token is answered from the stored result instead.
	std::mutex login_mutex;
	std::string last_token;
	std::shared_ptr<login_response> last_result;
	bool last_result_valid = false;
}

void EOS_CALL request_login_callback(const EOS_Connect_LoginCallbackInfo* data) {
	if (data->ResultCode == EOS_Success) {
		PLOGI.printf("Login successful: %llu", static_cast<unsigned long long>(data->LocalUserId));
	} else {
		PLOGE.printf("Login failed: %d", data->ResultCode);
	}

	auto response = std::make_shared<login_response>();
	response->result_code = data->ResultCode;
	response->local_user_id = data->LocalUserId;
	response->continuance_token = data->ContinuanceToken;

	auto lock = static_cast<vlock<std::shared_ptr<login_response>>*>(data->ClientData);
	lock->set_callback(response);
}

std::shared_ptr<response> login_handler::handle(std::shared_ptr<request> request) {
	auto request_login = std::static_pointer_cast<login_request>(request);

	// Keyed on type and token, so an account switch or a fresh token always
	// re-authenticates and only a true retry is coalesced.
	std::string cache_key;
	if (request_login->has_credentials) {
		cache_key = std::format("{}|{}", request_login->credentials.Type, request_login->credentials.Token.c_str());
	}

	std::lock_guard login_lock(login_mutex);

	if (!cache_key.empty() && last_result_valid && cache_key == last_token) {
		PLOGD.printf("Repeat login for the same token, replaying the cached result");

		// Replay through the same callback so the response shape cannot drift from
		// the real path.
		vlock<std::shared_ptr<login_response>> replay_lock;
		EOS_Connect_LoginCallbackInfo replay{};
		replay.ResultCode = last_result->result_code;
		replay.LocalUserId = last_result->local_user_id;
		replay.ContinuanceToken = last_result->continuance_token;
		replay.ClientData = &replay_lock;
		request_login_callback(&replay);
		return replay_lock.wait();
	}

	std::string logText = "Processing Login:\n";
	if (request_login->has_credentials) {
		logText.append(" - Credentials\n");
		logText.append(std::format("    ApiVersion: {}\n", request_login->credentials.ApiVersion));
		logText.append(std::format("    Type: {}\n", request_login->credentials.Type));
		logText.append(std::format("    Token: {}\n", request_login->credentials.Token.c_str()));
	}
	if (request_login->has_login_info) {
		logText.append(" - Login Info\n");
		logText.append(std::format("    ApiVersion: {}\n", request_login->user_login_info.ApiVersion));
		logText.append(std::format("    DisplayName: {}\n", request_login->user_login_info.DisplayName.c_str()));
		logText.append(std::format("    NsaIdToken: {}", request_login->user_login_info.NsaIdToken.c_str()));
	}
	PLOGI.printf("%s", logText.c_str());

	EOS_Connect_LoginOptions options{};
	options.ApiVersion = request_login->api_version;

	EOS_Connect_Credentials credentials{};
	options.Credentials = nullptr;
	if (request_login->has_credentials) {
		credentials.ApiVersion = request_login->credentials.ApiVersion;
		credentials.Token = request_login->credentials.Token.c_str();
		credentials.Type = request_login->credentials.Type;
		options.Credentials = &credentials;
	}

	EOS_Connect_UserLoginInfo user_login_info{};
	options.UserLoginInfo = nullptr;
	if (request_login->has_login_info) {
		user_login_info.ApiVersion = request_login->user_login_info.ApiVersion;
		user_login_info.DisplayName = request_login->user_login_info.DisplayName.c_str();
		user_login_info.NsaIdToken = request_login->user_login_info.NsaIdToken.c_str();
		options.UserLoginInfo = &user_login_info;
	}

	vlock<std::shared_ptr<login_response>> lock;
	EOS_HConnect connect_interface = eos_platform::get_connect_interface();
	if (connect_interface == 0) {
		// Login arrives over HTTP, but the platform is created over the websocket, so
		// this can genuinely race the create_platform packet. Wait for it, but do not
		// park the HTTP worker forever: VRChat gives up on the request and tears the
		// whole session down if it hangs.
		PLOGW.printf("Connect interface unavailable during login, waiting up to 10s for platform creation");
		if (!eos_platform::wait_for_platform_created(std::chrono::seconds(10))) {
			PLOGE.printf("Platform was still not created after 10s, failing the login");
			auto response = std::make_shared<login_response>();
			response->result_code = -1;
			response->local_user_id = 0;
			response->continuance_token = 0;
			return response;
		}
		connect_interface = eos_platform::get_connect_interface();
	}

	if (connect_interface == 0) {
		PLOGE.printf("Connect interface is still unavailable after waiting");
		auto response = std::make_shared<login_response>();
		response->result_code = -1;
		response->local_user_id = 0;
		response->continuance_token = 0;
		return response;
	}

	const auto login_result = eos_connect::login(connect_interface, options, &lock, &request_login_callback);
	if (login_result != EOS_Success) {
		// EOS does not invoke the callback on a rejected call, so waiting on the
		// vlock here would park this HTTP worker for good.
		PLOGE.printf("eos_connect::login returned %d, no callback will fire", login_result);
		auto response = std::make_shared<login_response>();
		response->result_code = login_result;
		response->local_user_id = 0;
		response->continuance_token = 0;
		return response;
	}

	auto response = lock.wait();

	// Only a success is worth replaying; a failed token has to be retried for real.
	if (response && response->result_code == EOS_Success && !cache_key.empty()) {
		last_token = cache_key;
		last_result = response;
		last_result_valid = true;
	}

	return response;
}