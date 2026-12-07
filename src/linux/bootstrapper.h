#pragma once

#include <common/tls/self_signed_cert.h>

#include <string>
#include <vector>

namespace bootstrapper {
	inline int tcp_port = 0;
	inline int http_port = 0;

	inline std::string bind_address;
	inline std::vector<std::string> cert_names;

	// Per process only, generated once on the listener thread.
	inline tls::pair material;

	// On means TLS or nothing; off means plaintext and no certificate work at all.
	inline bool tls_requested = false;

	inline bool strict_hook = true;
	inline std::string directory;

	// Issued in the handshake and rotated per client process.
	inline std::string secret;

	void main(int tcp_port, int http_port);

	void prepare_identity(const std::string& directory);

	// Generates the pair on first use and blocks any second caller. Keygen is slow, so
	// this runs on a listener thread, never under the loader lock.
	void ensure_certificate();

	void publish_tls_state(const std::string& directory, bool active);

	void rotate_secret();
	void clear_secret();
	std::string current_secret();

	// Ends the AntiCheat session and releases the platform, skipping the work when the
	// platform was built for the connection that is still open.
	void teardown_eos();

	int Dummy_WinMain();
	void emulator_loop();
	bool hook_winmain();

	void request_shutdown();
	bool is_running();
	bool has_stopped();
}