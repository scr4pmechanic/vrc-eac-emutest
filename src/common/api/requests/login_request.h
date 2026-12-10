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

	// credentials.Token/user_login_info.DisplayName/NsaIdToken are raw EOS SDK `const
	// char*` fields; backed by the object-lifetime members below so the pointers stay
	// valid for as long as this request does (a function-local string would be destroyed,
	// and its pointer left dangling, before callers such as login_handler read these
	// fields).
	void deserialize(nlohmann::json const& json) override;

	unsigned char get_id() override;

private:
	// Backing storage for the raw pointers set in deserialize().
	nullable_string token_storage_;
	nullable_string display_name_storage_;
	nullable_string nsa_id_token_storage_;
};