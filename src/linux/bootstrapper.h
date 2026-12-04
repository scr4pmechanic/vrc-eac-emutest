#pragma once

#include <string>

namespace bootstrapper {
	inline int tcp_port = 7777;
	inline int http_port = 7778;

	inline std::string bind_address = "127.0.0.1";
	inline std::string secret;
	inline std::string cert_file;
	inline std::string key_file;

	void main(int tcp_port, int http_port);

	void hook_winmain();

	int Dummy_WinMain();

	void request_shutdown();

	bool is_running();

	bool has_stopped();

	// Drops the session, the outbound binding and the platform. Called when the client
	// is gone for good, or when a different client process connects.
	void teardown_eos();
}