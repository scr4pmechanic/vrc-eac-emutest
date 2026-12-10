#include "login_handler.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/api/requests/login_request.h"
#include "common/api/response/login_response.h"
#include "common/eos/eos_login_types.h"
#include "json.hpp"
#include "vlock.h"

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
	// Two auths in flight also complete out of order, so the whole handler is
	// serialized: the repeat waits for the first to finish instead of racing it.
	std::mutex login_mutex;

	// All guarded by login_mutex, which the handler holds for its whole body.
	std::string last_key;
	std::shared_ptr<login_response> last_result;
	std::chrono::steady_clock::time_point last_result_time;
	bool last_result_valid = false;

	// The retry lands well inside this; a deliberate re-login after a pause does not.
	constexpr auto LOGIN_REPLAY_WINDOW = std::chrono::seconds(2);

	// Enough of the payload to identify the subject without holding the whole JWT.
	constexpr size_t LOGIN_KEY_PREFIX = 48;

	// The callback is asynchronous, so a lost one must not park the HTTP worker.
	constexpr auto LOGIN_CALLBACK_TIMEOUT = std::chrono::seconds(15);

	// Bounded wait for the platform when the websocket create packet has not landed yet.
	// VRChat gives up on the request and tears the session down if this hangs.
	constexpr auto PLATFORM_WAIT = std::chrono::seconds(10);

	const char* safe_cstr(const char* value) {
		return value != nullptr ? value : "";
	}

	std::shared_ptr<login_response> make_failure(const int result_code) {
		auto response = std::make_shared<login_response>();
		response->result_code = result_code;
		response->local_user_id = 0;
		response->continuance_token = 0;
		return response;
	}

	// Logged by the handler rather than the callback: the replay path calls the callback
	// too, so logging there printed a second "successful" line for one login.
	void log_login_result(const std::shared_ptr<login_response>& response) {
		if (response == nullptr) {
			PLOGE.printf("Login produced no response");
			return;
		}

		if (response->result_code == EOS_Success) {
			PLOGI.printf("Login successful: product_user_id=%llu",
				static_cast<unsigned long long>(response->local_user_id));
			return;
		}

		PLOGE.printf("Login failed: %d (continuance=%llu)", response->result_code,
			static_cast<unsigned long long>(response->continuance_token));
	}

	// The token is a JWT minted fresh per call: same subject, different nonce. The
	// payload opens with the stable user id, so a prefix identifies the caller.
	std::string make_login_key(const login_request& request) {
		if (!request.has_credentials || request.credentials.Token == nullptr) {
			return {};
		}

		const std::string token(request.credentials.Token);
		const auto payload = token.find('.');
		if (payload == std::string::npos) {
			return std::to_string(request.credentials.Type) + ":" + token;
		}

		return std::to_string(request.credentials.Type) + ":" + token.substr(payload + 1, LOGIN_KEY_PREFIX);
	}

	// What the token says about its own holder. The account is `id` (a usr_<uuid>); `sub`
	// and `userId` are accepted in case that changes. The display name is carried in the
	// same payload, which is the only place it is available: the game leaves
	// UserLoginInfo.DisplayName empty, so this used to collapse to the account id and the
	// identity line named nobody.
	//
	// Best effort only, since the payload is base64url and anything can be in it.
	struct jwt_claims {
		std::string account_id;
		std::string display_name;
	};

	jwt_claims jwt_claims_from(const std::string& token) {
		const auto first = token.find('.');
		if (first == std::string::npos) {
			return {};
		}

		const auto second = token.find('.', first + 1);
		if (second == std::string::npos || second <= first + 1) {
			return {};
		}

		std::string payload = token.substr(first + 1, second - first - 1);
		std::replace(payload.begin(), payload.end(), '-', '+');
		std::replace(payload.begin(), payload.end(), '_', '/');
		while (payload.size() % 4 != 0) {
			payload.push_back('=');
		}

		try {
			const auto decoded = base64::decode_into<std::vector<char>>(payload);
			const auto json = nlohmann::json::parse(std::string(decoded.begin(), decoded.end()));

			if (!json.is_object()) {
				return {};
			}

			jwt_claims claims;

			for (const char* claim : { "id", "sub", "userId" }) {
				if (json.contains(claim) && json[claim].is_string()) {
					const auto value = json[claim].get<std::string>();
					if (!value.empty()) {
						claims.account_id = value;
						break;
					}
				}
			}

			for (const char* claim : { "displayName", "display_name", "username", "preferred_username" }) {
				if (json.contains(claim) && json[claim].is_string()) {
					const auto value = json[claim].get<std::string>();
					if (!value.empty()) {
						claims.display_name = value;
						break;
					}
				}
			}

			return claims;
		} catch (const std::exception&) {
			return {};
		}
	}
}

void EOS_CALL request_login_callback(const EOS_Connect_LoginCallbackInfo* data) {
	auto response = std::make_shared<login_response>();
	response->result_code = data->ResultCode;
	response->local_user_id = data->LocalUserId;
	response->continuance_token = data->ContinuanceToken;

	auto lock = static_cast<vlock<std::shared_ptr<login_response>>*>(data->ClientData);
	lock->set_callback(response);
}

std::shared_ptr<response> login_handler::handle(std::shared_ptr<request> request) {
	auto request_login = std::static_pointer_cast<login_request>(request);
	if (request_login == nullptr) {
		PLOGE.printf("Null login request");
		return make_failure(-1);
	}

	std::lock_guard login_lock(login_mutex);

	const std::string cache_key = make_login_key(*request_login);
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

		auto replayed = replay_lock.wait();
		log_login_result(replayed);
		return replayed;
	}

	if (!cache_key.empty() && last_result_valid) {
		// Two distinct reasons to get here: the account changed, or the same account came
		// back after the window. The first is worth seeing, the second is routine.
		const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_result_time);
		if (cache_key == last_key) {
			PLOGD.printf("Cached login expired (%lld ms), re-authenticating",
				static_cast<long long>(age.count()));
		} else {
			PLOGD.printf("Login account changed: key='%s' cached='%s'",
				cache_key.c_str(), last_key.c_str());
		}
	}

	// One line plus the token at verbose. The full JWT at info was a 351 character
	// blob twice per launch.
	if (request_login->has_credentials) {
		PLOGI.printf("Processing Login: type=%d api=%d",
			request_login->credentials.Type, request_login->api_version);
		PLOGV.printf("  token=%s", safe_cstr(request_login->credentials.Token));
	} else {
		PLOGI.printf("Processing Login: no credentials, api=%d", request_login->api_version);
	}

	// Both halves of the identity come from the token. The account is only a candidate,
	// and the resolved product user id below is its fallback.
	const jwt_claims claims = (request_login->has_credentials && request_login->credentials.Token != nullptr)
		? jwt_claims_from(std::string(request_login->credentials.Token))
		: jwt_claims{};

	// What the game supplied, used only if the payload had no display name.
	const std::string requested_display = request_login->has_login_info
		? std::string(safe_cstr(request_login->user_login_info.DisplayName))
		: std::string();

	if (request_login->has_login_info) {
		PLOGV.printf("  login info: display='%s' nsaid='%s'",
			safe_cstr(request_login->user_login_info.DisplayName),
			safe_cstr(request_login->user_login_info.NsaIdToken));
	}

	EOS_Connect_LoginOptions options{};
	options.ApiVersion = request_login->api_version;

	EOS_Connect_Credentials credentials{};
	options.Credentials = nullptr;
	if (request_login->has_credentials) {
		credentials.ApiVersion = request_login->credentials.ApiVersion;
		credentials.Token = request_login->credentials.Token;
		credentials.Type = request_login->credentials.Type;
		options.Credentials = &credentials;
	}

	EOS_Connect_UserLoginInfo user_login_info{};
	options.UserLoginInfo = nullptr;
	if (request_login->has_login_info) {
		user_login_info.ApiVersion = request_login->user_login_info.ApiVersion;
		user_login_info.DisplayName = request_login->user_login_info.DisplayName;
		user_login_info.NsaIdToken = request_login->user_login_info.NsaIdToken;
		options.UserLoginInfo = &user_login_info;
	}

	vlock<std::shared_ptr<login_response>> lock;
	EOS_HConnect connect_interface = eos_platform::get_connect_interface();
	if (connect_interface == 0) {
		// Login arrives over HTTP, but the platform is created over the websocket, so
		// this can genuinely race the create_platform packet.
		PLOGW.printf("Connect interface unavailable during login, waiting up to %llds for platform creation",
			static_cast<long long>(PLATFORM_WAIT.count()));
		if (!eos_platform::wait_for_platform_created(PLATFORM_WAIT)) {
			PLOGE.printf("Platform was still not created after waiting, failing the login");
			return make_failure(-1);
		}
		connect_interface = eos_platform::get_connect_interface();
	}

	if (connect_interface == 0) {
		PLOGE.printf("Connect interface is still unavailable after waiting");
		return make_failure(-1);
	}

	const auto login_result = eos_connect::login(connect_interface, options, &lock, &request_login_callback);
	if (login_result != EOS_Success) {
		// Not fatal, and on a device with no PUID it is the normal shape: the call is
		// async, so the return code only says whether it was accepted. EOS_InvalidUser
		// (3) is followed ~250 ms later by a callback with EOS_Success and a real PUID.
		PLOGD.printf("eos_connect::login returned %d, waiting for the callback anyway", login_result);
	}

	if (!lock.wait_for(LOGIN_CALLBACK_TIMEOUT)) {
		PLOGE.printf("Login callback never arrived (sync result %d)", login_result);
		return make_failure(login_result != EOS_Success ? login_result : -1);
	}

	auto response = lock.get();
	log_login_result(response);

	// Who logged in. The account id is the token's user claim, which is stable per VRChat
	// account; the product user id is the fallback when the payload is unreadable. Logged
	// here rather than before the attempt because that is the first point it can be
	// accurate.
	const std::string account_id = !claims.account_id.empty()
		? claims.account_id
		: (response && response->local_user_id != 0
			? std::format("player_{}", static_cast<unsigned long long>(response->local_user_id))
			: std::string("player"));

	// The person, not the id. The payload is preferred, then the game's own field, and the
	// id is only the last resort.
	const std::string display = !claims.display_name.empty()
		? claims.display_name
		: (!requested_display.empty() ? requested_display : account_id);

	PLOGI.printf("Login identity: account_id='%s' display='%s'", account_id.c_str(), display.c_str());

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