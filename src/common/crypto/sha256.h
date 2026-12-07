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

	// True when `value` is exactly `length` hex characters.
	bool is_hex(const std::string& value, size_t length);

	// nonce || instance_id, big-endian, so the two halves cannot drift apart.
	std::string proof_message(uint64_t nonce, uint64_t instance_id);

	// The same message with "server" appended, so a client proof cannot be replayed back.
	std::string server_proof_message(uint64_t nonce, uint64_t instance_id);

	// Lowercase hex HMAC-SHA256 of `message`, keyed with `secret`.
	std::string proof_hex(const std::string& secret, const std::string& message);
}