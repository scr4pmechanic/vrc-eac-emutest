#pragma once

class bootstrapper {
	static inline int tcp_port;
	static inline int http_port;

	static int __stdcall Dummy_WinMain();

	static void hook_winmain();

     public:
	// Clears the loop flag so Dummy_WinMain can return and Unity can shut down normally.
	static void request_shutdown();

 	static bool is_running();
 
	// True once the loop has actually left and WinMain is about to return.
	static bool has_stopped();

 	static void main(int tcp_port, int http_port);
};
