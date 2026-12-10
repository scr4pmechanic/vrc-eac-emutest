#pragma once

#include "nullable_string.h"
#include <common/api/response.h>
#include <common/eos/eos_api.h>

class id2string_response : public response {
public:
	// Initialised, not left indeterminate: a partial deserialize would otherwise be read.
	EOS_EResult result = static_cast<EOS_EResult>(0);
	nullable_string buffer;
	int32_t buffer_size = 0;

	void serialize(nlohmann::json& json) override;

	void deserialize(nlohmann::json const& json) override;

	unsigned char get_id() override;
};