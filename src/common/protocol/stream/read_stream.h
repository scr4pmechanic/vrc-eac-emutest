#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <plog/Log.h>

#include "nullable_string.h"

// Decoder for one frame. Owns a private copy, so the transport buffer can be released
// immediately, and clamps every read so a truncated frame yields zero values instead of
// reading past the copy.
class read_stream {
public:
	read_stream(const void* data, const size_t size) : buffer(size) {
		if (data != nullptr && size > 0) {
			std::memcpy(buffer.data(), data, size);
		}
		ok_ = data != nullptr;
	}

	[[nodiscard]] bool ok() const {
		return ok_;
	}

	[[nodiscard]] size_t bytes_remaining() const {
		return position < buffer.size() ? buffer.size() - position : 0;
	}

	char* read(const size_t size) {
		const size_t remaining = bytes_remaining();
		if (size > remaining) {
			PLOGE.printf("read of %zu bytes overshoots the frame by %zu", size, size - remaining);
			position = buffer.size();
			return nullptr;
		}

		char* at = reinterpret_cast<char*>(buffer.data()) + position;
		position += size;
		return at;
	}

	template <typename T>
	T read_as() {
		// memcpy, not a cast: a string of odd length leaves position odd, and dereferencing
		// a misaligned T* is undefined.
		T value{};
		const auto* at = read(sizeof(T));
		if (at == nullptr) {
			return value;
		}
		std::memcpy(&value, at, sizeof(T));
		return value;
	}

	[[nodiscard]] nullable_string read_string() {
		// The wire format is a validity byte, an int32 length, then the bytes.
		if (read_as<char>() == 0) {
			return {};
		}

		const int32_t length = read_as<int32_t>();
		if (length <= 0) {
			return nullable_string(std::string{});
		}

		if (static_cast<size_t>(length) > bytes_remaining()) {
			PLOGE.printf("string of %d bytes overshoots the frame", length);
			position = buffer.size();
			return {};
		}

		const auto* at = read(static_cast<size_t>(length));
		return nullable_string(std::string(at, static_cast<size_t>(length)));
	}

	// Storage is a vector, so this is a no-op and a double close is harmless.
	void close() const {}

private:
	std::vector<uint8_t> buffer;
	size_t position = 0;
	bool ok_ = false;
};