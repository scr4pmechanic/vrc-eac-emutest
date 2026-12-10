#include "login_status_response.h"

#include "common/api/session_id.h"

void login_status_response::serialize(nlohmann::json& json) {
	response::serialize(json);
	json["status"] = status;
}

void login_status_response::deserialize(nlohmann::json const& json) {
	status = static_cast<EOS_ELoginStatus>(json.value("status", 0));
}

unsigned char login_status_response::get_id() {
	return LOGIN_STATUS_RES_ID;
}