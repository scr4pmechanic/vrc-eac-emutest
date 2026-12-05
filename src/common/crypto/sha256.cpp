#include "sha256.h"

#include <cstring>

namespace {
	constexpr uint32_t K[64] = {
		0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
		0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
		0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
		0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
		0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
		0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
		0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
		0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
	};

	inline uint32_t rotr(const uint32_t value, const int bits) {
		return (value >> bits) | (value << (32 - bits));
	}

	void compress(uint32_t state[8], const uint8_t block[64]) {
		uint32_t w[64];
		for (int i = 0; i < 16; ++i) {
			w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
			       (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
		}
		for (int i = 16; i < 64; ++i) {
			const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}

		uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
		uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

		for (int i = 0; i < 64; ++i) {
			const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
			const uint32_t ch = (e & f) ^ (~e & g);
			const uint32_t t1 = h + s1 + ch + K[i] + w[i];
			const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t t2 = s0 + maj;

			h = g; g = f; f = e; e = d + t1;
			d = c; c = b; b = a; a = t1 + t2;
		}

		state[0] += a; state[1] += b; state[2] += c; state[3] += d;
		state[4] += e; state[5] += f; state[6] += g; state[7] += h;
	}

	// Incremental so HMAC can be built without concatenating copies of the payload.
	struct context {
		uint32_t state[8] = {
			0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
		};
		uint8_t block[64]{};
		size_t buffered = 0;
		uint64_t total = 0;

		void update(const void* data, const size_t size) {
			const auto* bytes = static_cast<const uint8_t*>(data);
			total += size;

			size_t remaining = size;
			while (remaining > 0) {
				const size_t take = (64 - buffered) < remaining ? (64 - buffered) : remaining;
				std::memcpy(block + buffered, bytes, take);
				buffered += take;
				bytes += take;
				remaining -= take;

				if (buffered == 64) {
					compress(state, block);
					buffered = 0;
				}
			}
		}

		crypto::digest final() {
			const uint64_t bits = total * 8;

			const uint8_t pad = 0x80;
			update(&pad, 1);

			const uint8_t zero = 0;
			while (buffered != 56) {
				update(&zero, 1);
			}

			uint8_t length[8];
			for (int i = 0; i < 8; ++i) {
				length[i] = static_cast<uint8_t>(bits >> (8 * (7 - i)));
			}
			update(length, 8);

			crypto::digest out;
			for (int i = 0; i < 8; ++i) {
				out[i * 4] = static_cast<uint8_t>(state[i] >> 24);
				out[i * 4 + 1] = static_cast<uint8_t>(state[i] >> 16);
				out[i * 4 + 2] = static_cast<uint8_t>(state[i] >> 8);
				out[i * 4 + 3] = static_cast<uint8_t>(state[i]);
			}
			return out;
		}
	};
}

crypto::digest crypto::sha256(const void* data, const size_t size) {
	context ctx;
	if (data != nullptr && size > 0) {
		ctx.update(data, size);
	}
	return ctx.final();
}

crypto::digest crypto::hmac_sha256(const void* key, const size_t key_size, const void* data, const size_t size) {
	uint8_t block[64]{};

	if (key_size > sizeof(block)) {
		const auto hashed = sha256(key, key_size);
		std::memcpy(block, hashed.data(), hashed.size());
	} else if (key_size > 0 && key != nullptr) {
		std::memcpy(block, key, key_size);
	}

	uint8_t inner_pad[64];
	uint8_t outer_pad[64];
	for (size_t i = 0; i < sizeof(block); ++i) {
		inner_pad[i] = block[i] ^ 0x36;
		outer_pad[i] = block[i] ^ 0x5c;
	}

	context inner;
	inner.update(inner_pad, sizeof(inner_pad));
	if (data != nullptr && size > 0) {
		inner.update(data, size);
	}
	const auto inner_digest = inner.final();

	context outer;
	outer.update(outer_pad, sizeof(outer_pad));
	outer.update(inner_digest.data(), inner_digest.size());
	return outer.final();
}

std::string crypto::to_hex(const digest& value) {
	static constexpr char digits[] = "0123456789abcdef";
	std::string out;
	out.reserve(value.size() * 2);
	for (const auto byte : value) {
		out.push_back(digits[byte >> 4]);
		out.push_back(digits[byte & 0x0f]);
	}
	return out;
}

bool crypto::constant_time_equals(const std::string& left, const std::string& right) {
	if (left.size() != right.size()) {
		return false;
	}

	uint8_t difference = 0;
	for (size_t i = 0; i < left.size(); ++i) {
		difference |= static_cast<uint8_t>(left[i] ^ right[i]);
	}
	return difference == 0;
}

bool crypto::is_hex(const std::string& value, const size_t length) {
	if (value.size() != length) {
		return false;
	}

	for (const char character : value) {
		const bool digit = character >= '0' && character <= '9';
		const bool lower = character >= 'a' && character <= 'f';
		const bool upper = character >= 'A' && character <= 'F';
		if (!digit && !lower && !upper) {
			return false;
		}
	}
	return true;
}

void crypto::append_u64_be(std::string& out, const uint64_t value) {
	for (int shift = 56; shift >= 0; shift -= 8) {
		out.push_back(static_cast<char>((value >> shift) & 0xff));
	}
}

std::string crypto::proof_message(const uint64_t nonce, const uint64_t instance_id) {
	std::string message;
	message.reserve(sizeof(nonce) + sizeof(instance_id));
	append_u64_be(message, nonce);
	append_u64_be(message, instance_id);
	return message;
}

std::string crypto::server_proof_message(const uint64_t nonce, const uint64_t instance_id) {
	auto message = proof_message(nonce, instance_id);
	message.append("server");
	return message;
}

std::string crypto::proof_hex(const std::string& secret, const std::string& message) {
	return to_hex(hmac_sha256(secret.data(), secret.size(), message.data(), message.size()));
}

bool crypto::self_test() {
	// FIPS 180-4 "abc", and RFC 4231 case 2.
	const auto abc = sha256("abc", 3);
	if (to_hex(abc) != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") {
		return false;
	}

	const char* key = "Jefe";
	const char* message = "what do ya want for nothing?";
	const auto mac = hmac_sha256(key, 4, message, std::strlen(message));
	return to_hex(mac) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843";
}