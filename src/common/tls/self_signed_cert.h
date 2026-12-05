#pragma once

#include <string>
#include <vector>

namespace tls {
	// True when the OpenSSL runtime is actually loadable in this process. OpenSSL is
	// delay-loaded, so this has to be asked before any other entry point here is used:
	// a delayed import that is missing raises instead of returning a failure.
	bool openssl_available();

	// Ensures a usable certificate/key pair exists in `directory`, generating one when it
	// is missing, unparseable, expired, or does not cover every name in `hosts`. Outputs
	// the two paths. False means TLS is unavailable and the caller should fall back to
	// plaintext.
	//
	// This generates an RSA key, so it is slow enough to matter and must not be called
	// under the loader lock.
	bool ensure_certificate(const std::string& directory, const std::vector<std::string>& hosts,
		std::string& cert_path, std::string& key_path);

	// Read-only check for the client side, which must not mint a competing pair. Outputs
	// the certificate path when one is present and still valid.
	bool certificate_available(const std::string& directory, std::string& cert_path);

	std::string certificate_path(const std::string& directory);

	std::string key_path(const std::string& directory);
}