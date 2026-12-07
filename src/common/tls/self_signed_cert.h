#pragma once

#include <string>
#include <vector>

namespace tls {
	// One ephemeral identity. Generated once per process and never written to disk, so
	// every launch presents a certificate nobody has seen before.
	struct pair {
		std::string cert_pem;
		std::string key_pem;
	};

	// Builds a fresh RSA-2048 self-signed certificate for `hosts`, in memory.
	bool generate(const std::vector<std::string>& hosts, pair& material);

	// Loads both halves into a server context, returned as hssl_ctx_t (an SSL_CTX*).
	// Deliberately void*: this header is included by bootstrapper.h, which dllmain.cpp
	// includes after Windows.h, and pulling OpenSSL in here is what put winsock2.h behind
	// winsock.h. Callers cast. Ownership passes to the caller: libhv frees the context
	// with the listener, so build one per listener attempt and never share one.
	void* server_context(const pair& material);

	// SHA-256 of the certificate, hex. Logged so two machines can be compared by eye.
	std::string fingerprint(const pair& material);

	// Always false now. The pair is ephemeral, so a file left beside the game is stale
	// and verifying against it would fail. Kept so the client half is unchanged.
	bool certificate_available(const std::string& directory, std::string& cert_path);
}