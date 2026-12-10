#pragma once

#include <cstdint>

#include "json.hpp"

class response {
public:
	virtual void serialize(nlohmann::json& json) {
		json["id"] = get_id();
	}

	virtual void deserialize(nlohmann::json const& json) = 0;

	virtual unsigned char get_id() = 0;
};