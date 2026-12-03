#include "login_handler.h"

#include <chrono>
#include <condition_variable>
#include <format>
#include <memory>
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
	// VRChat re-sends EOS_Connect_Login with the same account when GetLoginStatus has
	// not reported LoggedIn inside its retry window (observed at ~600 ms). Running the
	// second one as a fresh backend auth replaces the first session's continuance
	// token and leaves the game holding the stale one, which is what makes it look
	// like two clients logging in at once.
	//
	// The mutex serializes logins: two auths in flight complete out of order and the
	// loser's token is what gets stored, so the cache has to be written and read
	// under it. A repeat is answered from the stored result instead.
	std::mutex login_mutex;
	std::string last_key;
	std::shared_ptr<login_response> last_result;
	bool last_result_valid = false;
	std::chrono::steady_clock::time_point last_result_time;

	// The replay window. The retry lands well inside it; a deliberate re-login after
	// a pause does not, so it still gets a real auth.
	constexpr auto LOGIN_REPLAY_WINDOW = std::chrono::seconds(2);

	// The token is a JWT and VRChat mints a fresh one for every call: identical
	// subject, identical length, different "nonce" claim. Keying on the raw bytes
	// therefore never hits. The nonce sits late in the payload, while the payload
	// opens with the stable user id, so a prefix of it identifies the caller and
	// ignores the per-call churn.
	std::string make_login_key(const login_request& request) {
		if (!request.has_credentials) {
			return {};
		}

		const std::string token = request.credentials.Token.c_str();
		const auto payload = token.find('.');
		if (payload == std::string::npos) {
			return std::to_string(request.credentials.Type) + ":" + token;
		}

		constexpr size_t KEY_PREFIX = 48;
		return std::to_string(request.credentials.Type) + ":" + token.substr(payload + 1, KEY_PREFIX);
	}
}

void EOS_CALL request_login_callback(const EOS_Connect_LoginCallbackInfo* data) {
	if (data->ResultCode == EOS_Success) {
		PLOGI.printf("Login successful: %llu", static_cast<unsigned long long>(data->LocalUserId));
	} else {
		PLOGE.printf("Login failed: %d (continuance=%llu)",
			data->ResultCode,
			static_cast<unsigned long long>(data->ContinuanceToken));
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
	const std::string cache_key = make_login_key(*request_login);

	std::lock_guard login_lock(login_mutex);

	const auto now = std::chrono::steady_clock::now();
	if (!cache_key.empty() && last_result_valid && cache_key == last_key &&
		now - last_result_time < LOGIN_REPLAY_WINDOW) {
		PLOGD.printf("Repeat login for the same account, replaying the cached result");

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

	if (!cache_key.empty() && last_result_valid) {
		// Only reachable on a key change or after the window: an account switch, or a
		// retry that arrived too late. The key is short, so the line stays readable.
		PLOGD.printf("Login cache miss: key='%s' cached='%s' age=%lld ms",
			cache_key.c_str(), last_key.c_str(),
			static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - last_result_time).count()));
	}

	// One line plus the token at verbose. The full JWT at info was a 351 character
	// blob twice per launch.
	if (request_login->has_credentials) {
		PLOGI.printf("Processing Login: type=%d api=%d key='%s'",
			request_login->credentials.Type, request_login->api_version, cache_key.c_str());
		PLOGV.printf("  token=%s", request_login->credentials.Token.c_str());
	} else {
		PLOGI.printf("Processing Login: no credentials, api=%d", request_login->api_version);
	}
	if (request_login->has_login_info) {
		PLOGV.printf("  login info: display='%s' nsaid='%s'",
			request_login->user_login_info.DisplayName.c_str(),
			request_login->user_login_info.NsaIdToken.c_str());
	}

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
		// Not fatal, and on a device with no PUID it is the normal shape: the call is
		// async, so the return code only says whether it was accepted. EOS_InvalidUser
		// (3) is followed ~250 ms later by a callback with EOS_Success and a real PUID.
		PLOGD.printf("eos_connect::login returned %d, waiting for the callback anyway", login_result);
	}

	// Bounded so a lost callback still cannot park this HTTP worker for good.
	if (!lock.wait_for(std::chrono::seconds(15))) {
		PLOGE.printf("Login callback never arrived (sync result %d)", login_result);
		auto response = std::make_shared<login_response>();
		response->result_code = login_result != EOS_Success ? login_result : -1;
		response->local_user_id = 0;
		response->continuance_token = 0;
		return response;
	}

	auto response = lock.get();

	// Cache anything the game can act on: a success, or an InvalidUser carrying a
	// continuance token. A transient error is not cached, so a real retry re-auths.
	if (response && !cache_key.empty() &&
		(response->result_code == EOS_Success || response->continuance_token != 0)) {
		last_key = cache_key;
		last_result = response;
		last_result_valid = true;
		last_result_time = std::chrono::steady_clock::now();
	}

	return response;
}