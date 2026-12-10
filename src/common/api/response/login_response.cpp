#include "login_response.h"

#include "common/api/session_id.h"

void login_response::serialize(nlohmann::json& json) {
	response::serialize(json);
	json["result_code"] = result_code;
	json["local_user_id"] = local_user_id;
	json["continuance_token"] = continuance_token;
}

void login_response::deserialize(nlohmann::json const& json) {
	result_code = static_cast<EOS_EResult>(json.value("result_code", 0));
	local_user_id = static_cast<EOS_ProductUserId>(json.value("local_user_id", 0ull));
	continuance_token = static_cast<EOS_ContinuanceToken>(json.value("continuance_token", 0ull));
}

unsigned char login_response::get_id() {
	return LOGIN_RES_ID;
}