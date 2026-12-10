#include "login_status_request.h"

#include "common/api/session_id.h"

void login_status_request::serialize(nlohmann::json& json) {
	request::serialize(json);
	json["user_id"] = user_id;
}

void login_status_request::deserialize(nlohmann::json json) {
	user_id = static_cast<EOS_ProductUserId>(json.value("user_id", 0ull));
}

unsigned char login_status_request::get_id() {
	return LOGIN_STATUS_REQ_ID;
}