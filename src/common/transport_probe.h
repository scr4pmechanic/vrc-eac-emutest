#pragma once

#include <string>

namespace transport {
	enum class kind {
		unknown = 0,
		tls,
		plaintext,
	};

	// Asks `host:port` for a plain request and reads the first bytes of the answer. Only
	// an HTTP status line means plaintext; a TLS listener replies with an alert or closes,
	// and both of those mean TLS. Unknown is reserved for a failed dial or send, so a
	// reachable server never lands there.
	//
	// Point this at the HTTP port: both listeners are always the same mode, and the HTTP
	// one has no connection callbacks to log the probe as a client. The SSL_accept error
	// the TLS listener logs at the start of every session is this probe.
	kind probe(const std::string& host, int port, int timeout_ms = 1500);
}