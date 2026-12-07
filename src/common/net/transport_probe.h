#pragma once

#include <string>

namespace transport {
	enum class kind {
		unknown = 0,
		tls,
		plaintext,
	};

	// Probes `host:port` with an HTTP request; only an "HTTP/" response indicates plaintext.
	kind probe(const std::string& host, int port, int timeout_ms = 1500);
}