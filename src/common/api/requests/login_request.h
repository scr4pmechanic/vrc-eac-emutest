#pragma once

#include <common/api/request.h>
#include <common/eos/eos_login_types.h>
#include <nullable_string.h>

class login_request : public request {
public:
	int32_t api_version = 0;

	bool has_credentials = false;
	EOS_Connect_Credentials credentials{};

	bool has_login_info = false;
	EOS_Connect_UserLoginInfo user_login_info{};

	void serialize(nlohmann::json& json) override;

	void deserialize(nlohmann::json const& json) override;

	unsigned char get_id() override;
};