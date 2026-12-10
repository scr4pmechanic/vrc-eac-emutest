#pragma once

#include <common/api/request.h>
#include <common/eos/eos_api.h>

// Shared body for a request whose entire payload is one EOS_ProductUserId field named
// "user_id" -- id2string_request and login_status_request are exactly this shape and
// differ only in which wire id they report, so ID is the one thing each instantiation
// supplies.
template <unsigned char ID>
class user_id_request : public request {
public:
	EOS_ProductUserId user_id = 0;

	void serialize(nlohmann::json& json) override {
		request::serialize(json);
		json["user_id"] = user_id;
	}

	// value(), not operator[]: on a non-const object a missing key is inserted as null and
	// the conversion to the id type then throws.
	void deserialize(nlohmann::json const& json) override {
		user_id = static_cast<EOS_ProductUserId>(json.value("user_id", 0ull));
	}

	unsigned char get_id() override {
		return ID;
	}
};
