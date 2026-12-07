#pragma once

#include <string>
#include <vector>

namespace bootstrapper {
	inline int tcp_port = 7777;
	inline int http_port = 7778;

	inline std::string bind_address = "0.0.0.0";
	inline std::vector<std::string> cert_names;

	// Per-client-process secret. Memory only: never written to disk, regenerated for each
	// new client process and cleared on teardown. A copy is issued to the client in the
	// handshake reply, so nothing has to be copied between machines.
	inline std::string secret;

	inline std::string cert_file;
	inline std::string key_file;

	// The single transport switch. On means TLS or nothing: the listener refuses to fall
	// back to plaintext. Off means plaintext and no certificate work at all.
	inline bool tls_requested = false;

	inline bool strict_hook = true;
	inline std::string directory;

	void main(int tcp_port, int http_port);

	void prepare_identity(const std::string& directory);

	// Generates the certificate on first use and blocks any second caller until it is
	// done. RSA keygen is slow, so this runs on a listener thread, never under the loader
	// lock.
	void ensure_certificate(const std::string& directory);

	void publish_tls_state(const std::string& directory, bool active);

	// Replaces the secret with fresh entropy. Called at startup and on every new client
	// process.
	void rotate_secret();

	// Drops it. Called on teardown, so a value never outlives the session.
	void clear_secret();

	// A copy, so a caller can hold it without racing a rotation.
	std::string current_secret();

	// Hooks UnityMain and returns whether the hook is in place.
	bool hook_winmain();

	int Dummy_WinMain();

	void emulator_loop();

	void request_shutdown();
	bool is_running();
	bool has_stopped();
	void teardown_eos();
}