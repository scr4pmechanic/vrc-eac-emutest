#include "login_request.h"

#include <common/api/json_helper.h>
#include <common/api/session_id.h>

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

void login_request::deserialize(nlohmann::json json) {
	api_version = json.value("api_version", 0);

	has_credentials = json.value("has_credentials", false);
	if (has_credentials) {
		// The flag can claim credentials the body does not carry, so the nested object is
		// checked rather than assumed; at() threw when it was absent.
		nlohmann::json credentials_json;
		if (json.contains("credentials") && json["credentials"].is_object()) {
			credentials_json = json["credentials"];
		}

		credentials.ApiVersion = credentials_json.value("ApiVersion", 0);
		nullable_string token;
		json_helper::deserialize(credentials_json, "Token", token);
		credentials.Token = token.c_str();
		credentials.Type = credentials_json.value("Type", 0);
	}

	has_login_info = json.value("has_login_info", false);
	if (has_login_info) {
		nlohmann::json login_info_json;
		if (json.contains("user_login_info") && json["user_login_info"].is_object()) {
			login_info_json = json["user_login_info"];
		}

		user_login_info.ApiVersion = login_info_json.value("ApiVersion", 0);
		nullable_string display_name;
		json_helper::deserialize(login_info_json, "DisplayName", display_name);
		user_login_info.DisplayName = display_name.c_str();

		nullable_string nsa_id_token;
		json_helper::deserialize(login_info_json, "NsaIdToken", nsa_id_token);
		user_login_info.NsaIdToken = nsa_id_token.c_str();
	}
}

unsigned char login_request::get_id() {
	return LOGIN_REQ_ID;
}