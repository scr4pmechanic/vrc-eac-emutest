#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace crypto {
	using digest = std::array<uint8_t, 32>;

	digest sha256(const void* data, size_t size);

	digest hmac_sha256(const void* key, size_t key_size, const void* data, size_t size);

	std::string to_hex(const digest& value);

	// Compares without an early exit, so a prefix match is not observable in timing.
	bool constant_time_equals(const std::string& left, const std::string& right);

	// Known-answer check against the FIPS and RFC 4231 vectors. Called once at startup so
	// a mistake in here fails loudly instead of silently accepting everything.
	bool self_test();
}