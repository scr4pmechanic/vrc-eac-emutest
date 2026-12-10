#pragma once

#include <cstdint>

#include "json.hpp"

class request {
public:
	// Fills the shared envelope. Void: every caller used to assign the returned copy back
	// over the same object, paying a deep copy per request.
	virtual void serialize(nlohmann::json& json) {
		json["id"] = get_id();
	}

	virtual void deserialize(nlohmann::json const& json) = 0;

	virtual unsigned char get_id() = 0;
};