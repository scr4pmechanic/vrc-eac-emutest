#pragma once

#include <string>

namespace bootstrapper {
	inline int tcp_port = 7777;
	inline int http_port = 7778;

	inline std::string bind_address = "127.0.0.1";
	inline std::string secret;
	inline std::string cert_file;
	inline std::string key_file;

	// The switch from server.json. The effective mode is what the listeners actually
	// manage and is published in eac-emu.tls, so the preference survives a restart even
	// when TLS cannot be served right now.
	inline bool tls_requested = false;

	// Resolved once in main(). The server threads need it and must not re-resolve it.
	inline std::string directory;

	void main(int tcp_port, int http_port);

	// Reads the bind address, adopts an existing secret and certificate pair, and
	// defaults the TLS switch. Generates nothing.
	void prepare_identity(const std::string& directory);

	// Generates the certificate on first use. RSA keygen is slow, so this runs on a
	// server thread. Idempotent and thread-safe; the listeners call it before binding.
	void ensure_certificate(const std::string& directory);

	void hook_winmain();

	int Dummy_WinMain();

	void request_shutdown();

	bool is_running();

	bool has_stopped();

	// Drops the session, the outbound binding and the platform. Called when the client
	// is gone for good, or when a different client process connects.
	void teardown_eos();
}