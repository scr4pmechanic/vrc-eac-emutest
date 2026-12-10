#pragma once

#include <common/api/response.h>
#include <common/eos/eos_api.h>

class login_response : public response {
public:
	EOS_EResult result_code = static_cast<EOS_EResult>(0);
	EOS_ProductUserId local_user_id = 0;
	EOS_ContinuanceToken continuance_token = 0;

	void serialize(nlohmann::json& json) override;

	void deserialize(nlohmann::json const& json) override;

	unsigned char get_id() override;
};