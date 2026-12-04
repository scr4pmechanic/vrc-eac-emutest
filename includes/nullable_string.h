#pragma once

#include <cstddef>
#include <string>
#include <utility>

class nullable_string {
	std::string str;
	bool null_state = false;

public:
	nullable_string() {
		null_state = true;
	}

	explicit nullable_string(const char* value) {
		if (value == nullptr) {
			null_state = true;
			return;
		}
		str = value;
	}

	explicit nullable_string(std::string value) : str(std::move(value)) {}

	[[nodiscard]] bool is_null() const {
		return null_state;
	}

	[[nodiscard]] const char* c_str() const {
		return null_state ? nullptr : str.c_str();
	}

	[[nodiscard]] size_t length() const {
		return str.length();
	}

	bool operator==(std::nullptr_t) const {
		return null_state;
	}

	bool operator!=(std::nullptr_t) const {
		return !null_state;
	}
};