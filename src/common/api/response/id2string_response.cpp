#include "id2string_response.h"

#include <common/api/json_helper.h>
#include <common/api/session_id.h>

void id2string_response::serialize(nlohmann::json& json) {
	response::serialize(json);
	json["result"] = result;
	json_helper::serialize(json, "buffer", buffer);
	json["buffer_size"] = buffer_size;
}

void id2string_response::deserialize(nlohmann::json const& json) {
	result = static_cast<EOS_EResult>(json.value("result", 0));
	json_helper::deserialize(json, "buffer", buffer);
	buffer_size = json.value("buffer_size", 0);
}

unsigned char id2string_response::get_id() {
	return ID2STRING_RES_ID;
}