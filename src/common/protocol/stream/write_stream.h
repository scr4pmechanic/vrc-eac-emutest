#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include <plog/Log.h>

#include "buffer.h"
#include "nullable_string.h"

class write_stream {
public:
	std::vector<char> buffer;

	void write(const void* data, const size_t size) {
		if (data == nullptr || size == 0) {
			return;
		}

		const auto* bytes = static_cast<const char*>(data);
		buffer.insert(buffer.end(), bytes, bytes + size);
	}

	template <typename T>
	void write_as(const T value) {
		write(&value, sizeof(value));
	}

	void write_string(const nullable_string& string) {
		if (string == nullptr) {
			write_as<char>(0); // is valid
			return;
		}

		write_as<char>(1); // is valid

		const size_t length = string.length();

		// Both parenthesised: Windows.h defines min() and max() as macros, and an
		// unparenthesised std::min( is left as std::( by the preprocessor.
		constexpr auto limit = static_cast<size_t>((std::numeric_limits<int32_t>::max)());
		if (length > limit) {
			PLOGE.printf("string of %zu bytes exceeds the int32 length field, clamping", length);
		}

		// Clamped, not just reported: the cast alone wraps to a negative field. The byte
		// count written below must match the field exactly, or everything after this string
		// in the frame desyncs for the reader.
		const size_t clamped = (std::min)(length, limit);
		write_as<int32_t>(static_cast<int32_t>(clamped));
		write(string.c_str(), clamped);
	}

	[[nodiscard]] ::buffer as_buffer() const {
		if (buffer.empty()) {
			return {nullptr, 0};
		}

		void* copy = std::malloc(buffer.size());
		if (copy == nullptr) {
			PLOGF.printf("malloc failed");
			return {nullptr, 0};
		}

		std::memcpy(copy, buffer.data(), buffer.size());
		return {copy, buffer.size()};
	}
};