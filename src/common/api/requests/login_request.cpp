#include "login_request.h"

#include <common/api/json_helper.h>
#include <common/api/session_id.h>

nlohmann::json login_request::serialize(nlohmann::json& json) {
	json = request::serialize(json);
	json["api_version"] = api_version;
	json["has_credentials"] = has_credentials;
	if (has_credentials) {
		json["credentials"]["ApiVersion"] = credentials.ApiVersion;
		json_helper::serialize(json["credentials"], "Token", credentials.Token);
		json["credentials"]["Type"] = credentials.Type;
	}

	json["has_login_info"] = has_login_info;
	if (has_login_info) {
		json["user_login_info"]["ApiVersion"] = user_login_info.ApiVersion;
		json_helper::serialize(json["user_login_info"], "DisplayName", user_login_info.DisplayName);
		json_helper::serialize(json["user_login_info"], "NsaIdToken", user_login_info.NsaIdToken);
	}

	return json;
}

void login_request::deserialize(nlohmann::json json) {
	api_version = json.value("api_version", 0);
	has_credentials = json.value("has_credentials", false);
	if (has_credentials) {
		const auto& credentials_json = json.at("credentials");
		credentials.ApiVersion = credentials_json.value("ApiVersion", 0);
		json_helper::deserialize(credentials_json, "Token", credentials.Token);
		credentials.Type = credentials_json.value("Type", 0);
	}

	has_login_info = json.value("has_login_info", false);
	if (has_login_info) {
		const auto& login_info_json = json.at("user_login_info");
		user_login_info.ApiVersion = login_info_json.value("ApiVersion", 0);
		json_helper::deserialize(login_info_json, "DisplayName", user_login_info.DisplayName);
		json_helper::deserialize(login_info_json, "NsaIdToken", user_login_info.NsaIdToken);
	}
}

unsigned char login_request::get_id() {
	return LOGIN_REQ_ID;
}