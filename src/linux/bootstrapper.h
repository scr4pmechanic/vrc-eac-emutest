#pragma once

#include <string>
#include <vector>

namespace bootstrapper {
	inline int tcp_port = 7777;
	inline int http_port = 7778;

	// Where the listeners bind. 0.0.0.0 by default: the normal setup has the two halves
	// on different machines, and a loopback default only ever worked on one host.
	inline std::string bind_address = "0.0.0.0";

	// Extra names for the certificate SAN. With a wildcard bind the address the client
	// dials is not derivable from bind_address, so it has to be listed here.
	inline std::vector<std::string> cert_names;

	inline std::string secret;
	inline std::string cert_file;
	inline std::string key_file;

	// The switch from server.json. The effective mode is what the listeners actually
	// manage and is published in eac-emu.tls, so the preference survives a restart even
	// when TLS cannot be served right now.
	inline bool tls_requested = false;

	// Also from server.json. When no takeover path fires, true ends the process instead
	// of leaving a running game with no emulator behind it.
	inline bool strict_hook = true;

	// Resolved once in main(). The server threads need it and must not re-resolve it.
	inline std::string directory;

	void main(int tcp_port, int http_port);

	// Reads the bind address, adopts an existing secret and certificate pair, and
	// defaults the TLS and strict switches. Generates only the secret. Clears the
	// published TLS state first so no launch reads a stale mode.
	void prepare_identity(const std::string& directory);

	// Generates the certificate on first use. RSA keygen is slow, so this runs on a
	// server thread. Idempotent and thread-safe; the listeners call it before deciding
	// their transport and before binding.
	void ensure_certificate(const std::string& directory);

	// Records the mode a listener is actually serving. Called after the TLS context
	// decision and before the port is reachable, which is what the client waits on.
	void publish_tls_state(const std::string& directory, bool active);

	// Arms every takeover path. None of them assume this ran before the game reached
	// Unity: each one parks its caller, and the first to fire wins.
	void hook_winmain();

	// The detour on UnityMain. Parks forever; the emulator does not run here.
	int Dummy_WinMain();

	// The detour on UnityPlayerLoop, for when UnityMain was already entered.
	void Dummy_PlayerLoop();

	// The emulator itself. Runs on its own thread so the parked main thread is free.
	void emulator_loop();

	void request_shutdown();

	bool is_running();

	bool has_stopped();

	// Drops the session, the outbound binding and the platform. Called when the client
	// is gone for good, or when a different client process connects.
	void teardown_eos();
}