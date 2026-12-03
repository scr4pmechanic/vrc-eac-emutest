#pragma once

#include <nullable_string.h>
#include <common/api/request.h>

class login_request : public request {
public:
	int32_t api_version = 0;
	bool has_credentials = false;
	struct {
		int32_t ApiVersion = 0;
		nullable_string Token;
		int Type = 0;
	} credentials;
	bool has_login_info = false;
	struct {
		int32_t ApiVersion = 0;
		nullable_string DisplayName;
		nullable_string NsaIdToken;
	} user_login_info;

	nlohmann::json serialize(nlohmann::json& json) override;

	void deserialize(nlohmann::json json) override;

	unsigned char get_id() override;
};