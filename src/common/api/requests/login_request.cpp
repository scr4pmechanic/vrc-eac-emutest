#include "login_request.h"

#include <common/api/json_helper.h>
#include <common/api/session_id.h>

namespace {
	// A presence flag (has_credentials/has_login_info) can claim a nested object the body
	// does not actually carry, so the key is checked and type-guarded rather than assumed;
	// at()/operator[] would throw or insert null on a miss. Returns an empty object when
	// `key` is absent or not itself an object.
	nlohmann::json extract_object(nlohmann::json const& json, const char* key) {
		if (json.contains(key) && json[key].is_object()) {
			return json[key];
		}
		return nlohmann::json::object();
	}
}

void login_request::serialize(nlohmann::json& json) {
	request::serialize(json);
	json["api_version"] = api_version;

	json["has_credentials"] = has_credentials;
	if (has_credentials) {
		json["credentials"]["ApiVersion"] = credentials.ApiVersion;
		json_helper::serialize(json["credentials"], "Token", nullable_string(credentials.Token));
		json["credentials"]["Type"] = credentials.Type;
	}

	json["has_login_info"] = has_login_info;
	if (has_login_info) {
		json["user_login_info"]["ApiVersion"] = user_login_info.ApiVersion;
		json_helper::serialize(json["user_login_info"], "DisplayName", nullable_string(user_login_info.DisplayName));
		json_helper::serialize(json["user_login_info"], "NsaIdToken", nullable_string(user_login_info.NsaIdToken));
	}
}

void login_request::deserialize(nlohmann::json const& json) {
	api_version = json.value("api_version", 0);

	has_credentials = json.value("has_credentials", false);
	if (has_credentials) {
		const auto credentials_json = extract_object(json, "credentials");

		credentials.ApiVersion = credentials_json.value("ApiVersion", 0);
		// token_storage_ is a member (not a local): credentials.Token points into it, and
		// it must outlive this function so that pointer stays valid for callers.
		json_helper::deserialize(credentials_json, "Token", token_storage_);
		credentials.Token = token_storage_.c_str();
		credentials.Type = credentials_json.value("Type", 0);
	}

	has_login_info = json.value("has_login_info", false);
	if (has_login_info) {
		const auto login_info_json = extract_object(json, "user_login_info");

		user_login_info.ApiVersion = login_info_json.value("ApiVersion", 0);
		// Same lifetime reasoning as credentials.Token above.
		json_helper::deserialize(login_info_json, "DisplayName", display_name_storage_);
		user_login_info.DisplayName = display_name_storage_.c_str();

		json_helper::deserialize(login_info_json, "NsaIdToken", nsa_id_token_storage_);
		user_login_info.NsaIdToken = nsa_id_token_storage_.c_str();
	}
}

unsigned char login_request::get_id() {
	return LOGIN_REQ_ID;
}