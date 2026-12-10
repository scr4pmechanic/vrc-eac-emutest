#include "id2string_request.h"

#include "common/api/session_id.h"

void id2string_request::serialize(nlohmann::json& json) {
	request::serialize(json);
	json["user_id"] = user_id;
}

void id2string_request::deserialize(nlohmann::json json) {
	// value(), not operator[]: on a non-const object a missing key is inserted as null and
	// the conversion to the id type then throws.
	user_id = static_cast<EOS_ProductUserId>(json.value("user_id", 0ull));
}

unsigned char id2string_request::get_id() {
	return ID2STRING_REQ_ID;
}