#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <common/utils.h>
#include <plog/Log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "api/api_handler_registry.h"
#include "common/eos/eos_anticheat_types.h"
#include "eos/eos.h"
#include "eos/eos_anticheat.h"
#include "eos/eos_platform.h"
#include "handlers/handler_registry.h"
#include "handlers/notification/notify_message_to_server_handler.h"
#include "json.hpp"
#include "servers/http_server.h"
#include "servers/websocket_server.h"

namespace {
	std::atomic<bool> running = true;
	std::atomic<bool> stopped = false;

	constexpr DWORD FRAME_MS = 1000 / 30;
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;

	// Long enough to cover a relaunch, which measured 12 s from close to reconnect here.
	// Shorter than that released the platform and forced a full EOS re-create for nothing.
	//
	// A tunnel flap on a high-latency link measured 16 s from close to reconnect with the
	// 2 s connect timeout already in place, and that is the case this window is for, so 20 s
	// left no margin at all. The client's own detection is 10 s on top of that, which is why
	// the total budget has to be this large.
	constexpr auto CLIENT_GRACE = std::chrono::seconds(45);

	// A new client process handshakes milliseconds after the replay that already built the
	// platform; rebuilding it is a full EOS re-create per launch.
	constexpr auto FRESH_CLIENT_WINDOW = std::chrono::seconds(3);

	constexpr size_t SECRET_LENGTH = 32;

	std::mutex publish_mutex;
	std::mutex secret_mutex;

	bool teardown_pending = false;
	std::chrono::steady_clock::time_point disconnected_at{};
	std::chrono::steady_clock::time_point connected_at{};

	// When the platform appeared, sampled from the loop. The freshness guard used to read
	// connected_at, but a reconnect refreshes that, so a relaunch arriving just after one
	// looked like it had built the platform itself.
	std::chrono::steady_clock::time_point platform_created_at{};
	bool was_platform_created = false;

	// The disconnect path releases the platform's anticheat handle, so by the time the
	// grace window expires get_anticheat_client_interface() answers 0 and teardown has
	// nothing left to end the session with. Sampled while the session is live instead.
	EOS_HAntiCheatClient last_anticheat_interface = 0;

	std::string generate_secret() {
		std::random_device device;
		static constexpr char digits[] = "0123456789abcdef";

		std::string secret;
		secret.reserve(SECRET_LENGTH * 2);
		for (size_t i = 0; i < SECRET_LENGTH; ++i) {
			const auto byte = static_cast<unsigned int>(device() & 0xff);
			secret.push_back(digits[byte >> 4]);
			secret.push_back(digits[byte & 0x0f]);
		}
		return secret;
	}

	// The bind address is what the client dials, so a wildcard bind says nothing about which
	// name belongs in the SAN. The host's own IPv4s do.
	void add_local_addresses(std::vector<std::string>& hosts) {
		char name[256]{};
		if (gethostname(name, sizeof(name)) != 0) {
			return;
		}

		addrinfo* result = nullptr;
		if (getaddrinfo(name, nullptr, nullptr, &result) != 0) {
			return;
		}

		for (auto* entry = result; entry != nullptr; entry = entry->ai_next) {
			if (entry->ai_family != AF_INET) {
				continue;
			}

			char text[INET_ADDRSTRLEN]{};
			const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ai_addr);
			if (InetNtopA(AF_INET, &address->sin_addr, text, sizeof(text)) != nullptr) {
				hosts.emplace_back(text);
			}
		}

		freeaddrinfo(result);
	}
}

void bootstrapper::request_shutdown() {
	running = false;
}

bool bootstrapper::is_running() {
	return running.load();
}

bool bootstrapper::has_stopped() {
	return stopped.load();
}

void bootstrapper::rotate_secret() {
	std::lock_guard lock(secret_mutex);
	bootstrapper::secret = generate_secret();
	PLOGI.printf("Rotated the session secret");
}

void bootstrapper::clear_secret() {
	std::lock_guard lock(secret_mutex);
	bootstrapper::secret.clear();
}

std::string bootstrapper::current_secret() {
	std::lock_guard lock(secret_mutex);
	return bootstrapper::secret;
}

// Parameter is `dir`, not `directory`: bootstrapper::directory is a global, and /W4 flags
// the shadow.
void bootstrapper::prepare_identity(const std::string& dir) {
	bootstrapper::directory = dir;

	const auto path = dir + "\\server.json";
	const auto text = utils::read_file(path);

	nlohmann::json config = nlohmann::json::object();
	if (text.has_value()) {
		try {
			config = nlohmann::json::parse(text.value());
		} catch (const std::exception& error) {
			PLOGE.printf("server.json is not valid JSON: %s", error.what());
			return;
		}
		if (!config.is_object()) {
			return;
		}
	}

	bool dirty = false;

	std::string bind;
	if (config.contains("bind") && config["bind"].is_string()) {
		bind = utils::trim(config["bind"].get<std::string>());
	}
	if (bind.empty() && config.contains("ip") && config["ip"].is_string()) {
		bind = utils::trim(config["ip"].get<std::string>());
	}
	if (bind.empty() || bind == "192.168.XXX.XXX") {
		bind = "0.0.0.0";
	}
	bootstrapper::bind_address = bind;

	if (!config.contains("bind")) {
		config["bind"] = bind;
		dirty = true;
	}

	if (!config.contains("names") || !config["names"].is_array()) {
		config["names"] = nlohmann::json::array();
		dirty = true;
	}
	bootstrapper::cert_names.clear();
	for (const auto& entry : config["names"]) {
		if (!entry.is_string()) {
			continue;
		}
		const auto name = utils::trim(entry.get<std::string>());
		if (!name.empty()) {
			bootstrapper::cert_names.push_back(name);
		}
	}

	// Minted at the handshake instead of here: the client sends no proof on its first
	// connection, so rotating now only produced a secret the handshake immediately replaced.

	// The single TLS switch. An old require_tls is folded in once and then dropped.
	const bool legacy_require = config.contains("require_tls") && config["require_tls"].is_boolean()
		&& config["require_tls"].get<bool>();

	if (!config.contains("tls") || !config["tls"].is_boolean()) {
		config["tls"] = legacy_require;
		dirty = true;
	}
	bootstrapper::tls_requested = config["tls"].get<bool>();

	if (legacy_require && !bootstrapper::tls_requested) {
		PLOGW.printf("require_tls is set but tls is off, turning tls on");
		bootstrapper::tls_requested = true;
		config["tls"] = true;
		dirty = true;
	}

	if (config.contains("require_tls")) {
		config.erase("require_tls");
		dirty = true;
	}

	if (!config.contains("strict_hook") || !config["strict_hook"].is_boolean()) {
		config["strict_hook"] = true;
		dirty = true;
	}
	bootstrapper::strict_hook = config["strict_hook"].get<bool>();

	if (dirty && !utils::write_file(path, config.dump(4))) {
		PLOGE.printf("Could not write %s", path.c_str());
	}

	PLOGI.printf("Server identity ready: bind=%s names=%zu tls=%d strict=%d",
		bootstrapper::bind_address.c_str(),
		bootstrapper::cert_names.size(),
		bootstrapper::tls_requested ? 1 : 0,
		bootstrapper::strict_hook ? 1 : 0);
}

void bootstrapper::ensure_certificate() {
	static std::mutex mutex;
	static bool attempted = false;

	// Held across the work: the mutex is what makes a second caller wait rather than read
	// half-written material.
	std::lock_guard lock(mutex);
	if (attempted) {
		return;
	}
	attempted = true;

	if (!bootstrapper::tls_requested) {
		PLOGI.printf("tls is off in server.json, the transport will run in plaintext");
		return;
	}

	std::vector<std::string> hosts;
	if (!bootstrapper::bind_address.empty() && bootstrapper::bind_address != "0.0.0.0") {
		hosts.push_back(bootstrapper::bind_address);
	} else {
		add_local_addresses(hosts);
	}
	hosts.insert(hosts.end(), bootstrapper::cert_names.begin(), bootstrapper::cert_names.end());
	hosts.push_back("localhost");
	hosts.push_back("127.0.0.1");

	std::sort(hosts.begin(), hosts.end());
	hosts.erase(std::unique(hosts.begin(), hosts.end()), hosts.end());

	if (!tls::generate(hosts, bootstrapper::material)) {
		PLOGF.printf("The certificate could not be produced");
		bootstrapper::material.cert_pem.clear();
		bootstrapper::material.key_pem.clear();
		return;
	}

	// Printed so two machines can be compared by eye; nothing verifies the certificate.
	PLOGI.printf("Ephemeral certificate ready, %zu name(s), sha256=%s",
		hosts.size(), tls::fingerprint(bootstrapper::material).c_str());
}

// Ends the session and drops everything bound to it. Deliberately does not release the
// platform: a replaced client process replayed EOS_Initialize and EOS_Platform_Create
// already, and both skip while a platform exists, so releasing it here would leave nothing
// to rebuild it. The caller decides whether the platform also goes.
void bootstrapper::teardown_eos() {
	if (!eos_platform::is_platform_created()) {
		PLOGD.printf("Client dropped before the platform was created, nothing to tear down");
		last_anticheat_interface = 0;
		return;
	}

	// Sampled handle, not the live getter: the disconnect path has already released it by
	// the time the grace window expires. Ending first, then unbinding, is the order EOS
	// expects.
	if (last_anticheat_interface != 0) {
		PLOGD.printf("Ending the AntiCheat session before teardown");

		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		const auto result = eos_anticheat::end_session(last_anticheat_interface, options);
		if (result != EOS_Success) {
			PLOGD.printf("Teardown EndSession returned %d", result);
		}
	} else {
		// Worth seeing: it means the session is left for the platform release to imply.
		PLOGW.printf("No anticheat handle was ever sampled, the session is not ended explicitly");
	}

	anticheat_notification::clear_message_to_server_bound();
	last_anticheat_interface = 0;

	// The session is over, so the secret that belonged to it goes too.
	clear_secret();

	PLOGI.printf("AntiCheat session ended for the departing client");
}

int bootstrapper::Dummy_WinMain() {
	PLOGI.printf("UnityMain parked, starting the emulator");

	emulator_loop();

	// ExitProcess is declared __declspec(noreturn), so the compiler honours it with
	// optimization off as well as on. That is what satisfies C4716 at /Od without a
	// return statement that a Release build would then report as unreachable (C4702).
	ExitProcess(0);
}

void bootstrapper::emulator_loop() {
	handler_registry::init();
	api_handler_registry::init();

	http_server::run(http_port);
	websocket_server::launch(tcp_port);

	bool was_connected = false;

	while (running.load()) {
		const bool connected = websocket_server::has_connection();

		if (was_connected && !connected) {
			teardown_pending = eos_platform::is_platform_created();
			disconnected_at = std::chrono::steady_clock::now();
			if (teardown_pending) {
				PLOGI.printf("Client gone, holding the session for %llds",
					static_cast<long long>(CLIENT_GRACE.count()));
			}
		} else if (!was_connected && connected) {
			connected_at = std::chrono::steady_clock::now();
			if (teardown_pending) {
				teardown_pending = false;

				// Not "reconnected": a relaunch arrives here too, and only the handshake
				// that follows can tell the two apart.
				PLOGI.printf("Client connected inside the grace window, keeping the session (platform=%d session=%d)",
					eos_platform::is_platform_created() ? 1 : 0,
					eos_anticheat::is_session_active() ? 1 : 0);
			} else {
				PLOGI.printf("Client connected, resuming EOS loop (platform=%d session=%d)",
					eos_platform::is_platform_created() ? 1 : 0,
					eos_anticheat::is_session_active() ? 1 : 0);
			}
		}
		was_connected = connected;

		if (teardown_pending && !connected &&
			std::chrono::steady_clock::now() - disconnected_at >= CLIENT_GRACE) {
			teardown_pending = false;
			teardown_eos();

			// A platform built moments ago belongs to the replay the new client already
			// carried, so releasing it would cost a full EOS re-create per launch for
			// nothing. Keyed on when the platform appeared, not on connected_at: a
			// reconnect refreshes that, which made a relaunch look like it had built the
			// platform itself.
			if (platform_created_at.time_since_epoch().count() != 0
				&& std::chrono::steady_clock::now() - platform_created_at < FRESH_CLIENT_WINDOW) {
				PLOGD.printf("Platform is newer than the client process, keeping it");
			} else if (eos_platform::is_platform_created()) {
				eos_platform::release_platform();
				PLOGI.printf("Client gone, platform released");
			}
		}

		// Sampled here because the platform is built from a packet handler and nothing
		// stamps it at the source. The freshness guard above reads this.
		const bool platform_created = eos_platform::is_platform_created();
		if (platform_created && !was_platform_created) {
			platform_created_at = std::chrono::steady_clock::now();
		}
		was_platform_created = platform_created;

		if (connected) {
			websocket_server::tick();

			// Sampled every tick while the socket is up: once it closes, the disconnect
			// path takes the handle away and teardown could no longer reach it. Guarded on
			// the platform because the getter warns when asked before creation, and the
			// first packets arrive ahead of the create_platform replay.
			if (eos_platform::is_platform_created()) {
				const auto live_interface = eos_platform::get_anticheat_client_interface();
				if (live_interface != 0) {
					last_anticheat_interface = live_interface;
				}
			}
		}

		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}

		Sleep(FRAME_MS);
	}

	// The exit lives in Dummy_WinMain, the only caller.
	stopped = true;
	PLOGI.printf("Main loop stopped, exiting");
	utils::flush_logging();
}

bool bootstrapper::hook_winmain() {
	// A second EOS_Initialize reaches here again and MH_Initialize then reports
	// ALREADY_INITIALIZED, which is not a failure.
	const auto init = MH_Initialize();
	if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
		PLOGF.printf("MH_Initialize failed: %d", static_cast<int>(init));
		return false;
	}

	const HMODULE unity_player = GetModuleHandleA("UnityPlayer.dll");
	if (unity_player == nullptr) {
		PLOGF.printf("Could not find UnityPlayer.dll");
		return false;
	}

	void* unity_main = reinterpret_cast<void*>(GetProcAddress(unity_player, "UnityMain"));
	if (unity_main == nullptr) {
		PLOGF.printf("Could not resolve UnityMain");
		return false;
	}

	void* original = nullptr;
	if (MH_CreateHook(unity_main, reinterpret_cast<void*>(&bootstrapper::Dummy_WinMain), &original) != MH_OK
		|| MH_EnableHook(unity_main) != MH_OK) {
		PLOGF.printf("Failed to hook UnityMain at %p", unity_main);
		return false;
	}

	PLOGI.printf("Created WinMain function hook");
	return true;
}

// Parameters are `tcp` and `http`: bootstrapper::tcp_port and bootstrapper::http_port are
// globals, and /W4 flags the shadow.
void bootstrapper::main(int tcp, int http) {
	bootstrapper::tcp_port = tcp;
	bootstrapper::http_port = http;

	const auto dir = utils::executable_directory();
	if (dir.empty()) {
		PLOGF.printf("Could not resolve the executable directory, cannot load the SDK");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}

	prepare_identity(dir);

	const std::string sdk_path = dir + "\\" + EOS_SDK_RELATIVE_PATH;
	if (LoadLibraryA(sdk_path.c_str()) == nullptr) {
		PLOGF.printf("Failed to load %s (error %lu)", sdk_path.c_str(), GetLastError());
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}
	PLOGD.printf("EOSSDK-Win64-Shipping.dll loaded");

	if (!hook_winmain()) {
		PLOGF.printf("No takeover, the game is running without the emulator");
		utils::flush_logging();

		if (!bootstrapper::strict_hook) {
			return;
		}

		PLOGI.printf("strict_hook is on, ending the process");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
	}
}