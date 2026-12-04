#pragma once

#include <string>
#include <vector>

namespace tls {
	// Ensures a usable certificate/key pair exists in `directory`, generating one when it
	// is missing, unparseable, expired, or does not cover every name in `hosts`. Outputs
	// the two paths. False means TLS is unavailable and the caller should fall back to
	// plaintext.
	bool ensure_certificate(const std::string& directory, const std::vector<std::string>& hosts,
		std::string& cert_path, std::string& key_path);

	// Read-only check for the client side, which must not mint a competing pair. Outputs
	// the certificate path when one is present and still valid.
	bool certificate_available(const std::string& directory, std::string& cert_path);

	std::string certificate_path(const std::string& directory);
}