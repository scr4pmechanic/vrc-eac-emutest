#pragma once

#include <string>
#include <vector>

namespace tls {
	// One ephemeral identity. Generated per process and never written to disk, so every
	// launch presents a certificate nobody has seen before.
	struct pair {
		std::string cert_pem;
		std::string key_pem;
	};

	// Builds a fresh self-signed certificate for `hosts`, in memory.
	bool generate(const std::vector<std::string>& hosts, pair& material);

	// Loads both halves into a server context, returned as hssl_ctx_t (an SSL_CTX*).
	// Deliberately void*: pulling OpenSSL in here would put winsock2.h behind winsock.h
	// for every caller. Ownership passes to the caller, one context per listener attempt.
	void* server_context(const pair& material);

	// SHA-256 of the certificate, hex, so two machines can be compared by eye.
	std::string fingerprint(const pair& material);
}