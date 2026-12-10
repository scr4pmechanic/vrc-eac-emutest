#include "process.h"

#include <Windows.h>

#include <chrono>
#include <cstdio>
#include <thread>

#include "common/log/log.h"

bool process::has_console() {
	return GetConsoleWindow() != nullptr;
}

void process::sleep(const unsigned int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void process::wait_for_acknowledge(const unsigned int seconds, const bool terminate) {
	// Detached because exit() and system("pause") both run under the loader lock when
	// reached from DllMain.
	std::thread([seconds, terminate] {
		bool acknowledged = false;
		if (has_console()) {
			// getchar() answers EOF at once when stdin is redirected or already closed, so
			// a console alone is not enough to say a key can be read. Only a real character
			// satisfies the wait; anything else falls through to the timeout.
			acknowledged = std::getchar() != EOF;
		}

		if (!acknowledged) {
			std::this_thread::sleep_for(std::chrono::seconds(seconds));
		}

		logging::flush();
		if (terminate) {
			TerminateProcess(GetCurrentProcess(), 1);
		}
	}).detach();
}