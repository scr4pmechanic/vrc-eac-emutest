#include "eos_platform.h"

#include <atomic>
#include <condition_variable>
#include <mutex>

#include <plog/Log.h>

#include "common/eos/eos_api.h"
#include "eos_utils.h"

namespace {
	std::mutex platform_mutex;
	std::condition_variable platform_created_cv;
	EOS_HPlatform hPlatform = NULL;

	// The anticheat getter is polled from the game's own thread during startup. One
	// warning is enough; a line per poll would bury the log.
	std::atomic<bool> anticheat_before_platform_warned = false;

	EOS_HPlatform current_platform() {
		std::lock_guard lock(platform_mutex);
		return hPlatform;
	}
}

void eos_platform::create_platform(EOS_Platform_Options const& options) {
	{
		std::lock_guard lock(platform_mutex);
		// Nothing releases the platform, so the client replays Create on every
		// reconnect. Creating a second one stacks another messaging stack on top of
		// the live one, so ignore the repeat.
		if (hPlatform != NULL) {
			PLOGD.printf("Platform already created, ignoring repeated EOS_Platform_Create");
			return;
		}
	}

	using EOS_Platform_Create = EOS_HPlatform(EOS_CALL*)(EOS_Platform_Options const*);
	static auto eos_create_platform = reinterpret_cast<EOS_Platform_Create>(
		eos_utils::get_eos_proc_addr("EOS_Platform_Create"));
	if (!eos_create_platform) {
		PLOGF.printf("Could not resolve EOS_Platform_Create");
		return;
	}

	auto platform = eos_create_platform(&options);
	if (!platform) {
		PLOGE.printf("Failed to call EOS_Platform_Create!");
		return;
	}

	{
		std::lock_guard lock(platform_mutex);
		hPlatform = platform;
	}
	platform_created_cv.notify_all();
	PLOGI.printf("Platform Created: product_id=%s, client_id=%s", options.ProductId, options.ClientCredentials.ClientId);
}

void eos_platform::release_platform() {
	EOS_HPlatform platform;
	{
		std::lock_guard lock(platform_mutex);
		platform = hPlatform;
		if (platform == NULL) {
			return;
		}
		// Clear it up front so a concurrent create/release can't double-release,
		// and so tick/interface getters stop handing out the dying handle.
		hPlatform = NULL;
	}

	using EOS_Platform_Release = void(EOS_CALL*)(EOS_HPlatform);
	static auto eos_platform_release = reinterpret_cast<EOS_Platform_Release>(
		eos_utils::get_eos_proc_addr("EOS_Platform_Release"));
	if (!eos_platform_release) {
		PLOGF.printf("Could not resolve EOS_Platform_Release");
		// Put the still-live handle back so tick/interface lookups keep working.
		{
			std::lock_guard lock(platform_mutex);
			hPlatform = platform;
		}
		platform_created_cv.notify_all();
		return;
	}

	// Called outside the lock: EOS_Platform_Release can synchronously run
	// callbacks that re-enter tick()/get_connect_interface().
	eos_platform_release(platform);
	PLOGD.printf("Platform released");
}

void eos_platform::tick() {
	using EOS_Platform_Tick = void(EOS_CALL*)(EOS_HPlatform);
	static auto eos_platform_tick = reinterpret_cast<EOS_Platform_Tick>(
		eos_utils::get_eos_proc_addr("EOS_Platform_Tick"));
	if (!eos_platform_tick) {
		PLOGF.printf("Could not resolve EOS_Platform_Tick");
		return;
	}

	const auto platform = current_platform();
	if (platform == NULL) {
		return;
	}

	eos_platform_tick(platform);
}

EOS_HConnect eos_platform::get_connect_interface() {
	using EOS_Platform_GetConnectInterface = EOS_HConnect(EOS_CALL*)(EOS_HPlatform);
	static auto eos_platform_get_connect_interface = reinterpret_cast<EOS_Platform_GetConnectInterface>(
		eos_utils::get_eos_proc_addr("EOS_Platform_GetConnectInterface"));
	if (!eos_platform_get_connect_interface) {
		PLOGF.printf("Could not resolve EOS_Platform_GetConnectInterface");
		return 0;
	}

	const auto platform = current_platform();
	if (platform == NULL) {
		// Login polls this while the create packet is still in flight; a warning per
		// poll was noise.
		PLOGD.printf("EOS_Platform_GetConnectInterface requested before platform creation");
		return 0;
	}

	const auto connect_interface = eos_platform_get_connect_interface(platform);
	if (!connect_interface) {
		PLOGE.printf("Failed to call EOS_Platform_GetConnectInterface!");
		return 0;
	}

	return connect_interface;
}

EOS_HAntiCheatClient eos_platform::get_anticheat_client_interface() {
	using EOS_Platform_GetAntiCheatClientInterface = EOS_HAntiCheatClient(EOS_CALL*)(EOS_HPlatform);
	static auto eos_platform_get_anticheat_client_interface = reinterpret_cast<EOS_Platform_GetAntiCheatClientInterface>(
		eos_utils::get_eos_proc_addr("EOS_Platform_GetAntiCheatClientInterface"));
	if (!eos_platform_get_anticheat_client_interface) {
		PLOGF.printf("Could not resolve EOS_Platform_GetAntiCheatClientInterface");
		return 0;
	}

	const auto platform = current_platform();
	if (platform == NULL) {
		if (!anticheat_before_platform_warned.exchange(true)) {
			PLOGW.printf("EOS_Platform_GetAntiCheatClientInterface requested before platform creation");
		}
		return 0;
	}

	return eos_platform_get_anticheat_client_interface(platform);
}

bool eos_platform::is_platform_created() {
	std::lock_guard lock(platform_mutex);
	return hPlatform != NULL;
}

void eos_platform::wait_for_platform_created() {
	std::unique_lock lock(platform_mutex);
	platform_created_cv.wait(lock, []() {
		return hPlatform != NULL;
	});
}

bool eos_platform::wait_for_platform_created(std::chrono::milliseconds timeout) {
	std::unique_lock lock(platform_mutex);
	return platform_created_cv.wait_for(lock, timeout, []() {
		return hPlatform != NULL;
	});
}