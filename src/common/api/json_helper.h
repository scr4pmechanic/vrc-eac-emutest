#pragma once

#include "json.hpp"
#include "nullable_string.h"

class json_helper {
public:
	static void serialize(nlohmann::json& json, std::string const& key, nullable_string const& value) {
		if (value == nullptr) {
			return;
		}

		json[key] = value.c_str();
	}

	static void deserialize(nlohmann::json const& json, std::string const& key, nullable_string& val) {
		// find(), not operator[]: the object is const, and a present-but-null entry would
		// throw out of get<std::string>().
		if (!json.is_object()) {
			val = nullable_string{};
			return;
		}

		const auto entry = json.find(key);
		if (entry == json.end() || !entry->is_string()) {
			val = nullable_string{};
			return;
		}

		val = nullable_string(entry->get<std::string>());
	}
};