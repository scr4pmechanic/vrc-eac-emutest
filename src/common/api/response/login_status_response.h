#pragma once

#include <common/api/response.h>
#include <common/eos/eos_login_types.h>

class login_status_response : public response {
public:
	EOS_ELoginStatus status = static_cast<EOS_ELoginStatus>(0);

	void serialize(nlohmann::json& json) override;

	void deserialize(nlohmann::json const& json) override;

	unsigned char get_id() override;
};