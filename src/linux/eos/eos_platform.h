#pragma once

#include <chrono>

#include <plog/Log.h>

#include <common/eos/eos_login_types.h>
#include <common/eos/eos_platform_types.h>

class eos_platform {
public:
	static void create_platform(EOS_Platform_Options const& options);

	// Releases the platform and clears the created flag, so the next Create rebuilds it.
	// Safe to call when nothing was created.
	static void release_platform();

	static void tick();

	static EOS_HConnect get_connect_interface();

	static EOS_HAntiCheatClient get_anticheat_client_interface();

	static bool is_platform_created();

	static void wait_for_platform_created();

	static bool wait_for_platform_created(std::chrono::milliseconds timeout);

	// Shared shape for "an interface came back null, which can genuinely race platform
	// creation (over a different transport in some callers), so wait once and re-ask
	// before giving up." `getter` is get_connect_interface or
	// get_anticheat_client_interface; `interface_label`/`context_label` fill the same
	// warning line each call site used to write by hand (e.g. "Connect interface",
	// "login status query"). Returns the interface, still 0/null if the wait timed out --
	// callers keep their own final null-check and bail behavior, since what they do on
	// failure (return value, extra log wording) differs per call site.
	template <typename Interface>
	static Interface wait_for_interface(Interface (*getter)(), const std::chrono::milliseconds timeout,
		const char* interface_label, const char* context_label) {
		Interface interface = getter();
		if (interface != static_cast<Interface>(0)) {
			return interface;
		}

		PLOGW.printf("%s unavailable during %s, waiting up to %llds for platform creation",
			interface_label, context_label,
			static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(timeout).count()));

		if (!wait_for_platform_created(timeout)) {
			PLOGE.printf("Platform was still not created after waiting");
			return static_cast<Interface>(0);
		}

		return getter();
	}
};