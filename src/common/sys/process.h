#pragma once

namespace process {
	bool has_console();
	void sleep(unsigned int ms);

	// Blocks on a keypress when a console exists, otherwise for `seconds`. Terminates
	// when the wait is over unless told not to.
	void wait_for_acknowledge(unsigned int seconds, bool terminate = true);
}