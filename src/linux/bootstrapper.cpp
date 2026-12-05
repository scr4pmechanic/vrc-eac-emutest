#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <common/utils.h>
#include <plog/Log.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "api/api_handler_registry.h"
#include "common/eos/eos_anticheat_types.h"
#include "common/tls/self_signed_cert.h"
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

	constexpr auto CLIENT_GRACE = std::chrono::seconds(10);

	// Hex characters. 32 of them is 128 bits.
	constexpr size_t SECRET_LENGTH = 32;

	std::mutex publish_mutex;
	std::mutex secret_mutex;

	bool teardown_pending = false;
	std::chrono::steady_clock::time_point disconnected_at{};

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

	std::string trim(const std::string& value) {
		const auto first = value.find_first_not_of(" \t\r\n");
		if (first == std::string::npos) {
			return {};
		}
		const auto last = value.find_last_not_of(" \t\r\n");
		return value.substr(first, last - first + 1);
	}

	std::string server_config_path(const std::string& directory) {
		return directory + "\\server.json";
	}

	std::string tls_state_path(const std::string& directory) {
		return directory + "\\eac-emu.tls";
	}

	std::wstring to_wide(const std::string& narrow) {
		if (narrow.empty()) {
			return {};
		}

		const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(),
			static_cast<int>(narrow.size()), nullptr, 0);
		if (size <= 0) {
			return {};
		}

		std::wstring wide(static_cast<size_t>(size), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
			wide.data(), size);
		return wide;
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

void bootstrapper::publish_tls_state(const std::string& directory, const bool active) {
	// Kept for the record and for a single-machine install. A client on another host has
	// its own copy and decides from its own client.json instead.
	std::lock_guard lock(publish_mutex);
	if (!utils::write_file(tls_state_path(directory), active ? "1\n" : "0\n")) {
		PLOGE.printf("Could not write %s", tls_state_path(directory).c_str());
	}
}

void bootstrapper::prepare_identity(const std::string& directory) {
	bootstrapper::directory = directory;

	DeleteFileW(to_wide(tls_state_path(directory)).c_str());

	const auto path = server_config_path(directory);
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
		bind = trim(config["bind"].get<std::string>());
	}
	if (bind.empty() && config.contains("ip") && config["ip"].is_string()) {
		bind = trim(config["ip"].get<std::string>());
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
		const auto name = trim(entry.get<std::string>());
		if (!name.empty()) {
			bootstrapper::cert_names.push_back(name);
		}
	}

	// Memory only. The handshake issues it to the client and rotates it per client
	// process, so nothing has to be copied between machines and no file can go stale.
	rotate_secret();

	if (!config.contains("tls") || !config["tls"].is_boolean()) {
		config["tls"] = false;
		dirty = true;
	}
	bootstrapper::tls_requested = config["tls"].get<bool>();

	if (!config.contains("require_tls") || !config["require_tls"].is_boolean()) {
		config["require_tls"] = false;
		dirty = true;
	}
	bootstrapper::require_tls = config["require_tls"].get<bool>();

	// Requiring TLS without asking for it is a contradiction, so the request wins.
	if (bootstrapper::require_tls && !bootstrapper::tls_requested) {
		PLOGW.printf("require_tls is on but tls is off, turning tls on");
		bootstrapper::tls_requested = true;
		config["tls"] = true;
		dirty = true;
	}

	if (!config.contains("strict_hook") || !config["strict_hook"].is_boolean()) {
		config["strict_hook"] = true;
		dirty = true;
	}
	bootstrapper::strict_hook = config["strict_hook"].get<bool>();

	std::string existing;
	const bool have_pair = bootstrapper::tls_requested &&
		tls::certificate_available(directory, existing) &&
		utils::read_file(tls::key_path(directory)).has_value();

	if (have_pair) {
		bootstrapper::cert_file = existing;
		bootstrapper::key_file = tls::key_path(directory);
	} else {
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
	}

	// Only written when the answer is already known. With TLS on and no pair the listener
	// generates one first, and only it knows whether that worked.
	if (!bootstrapper::tls_requested) {
		publish_tls_state(directory, false);
	} else if (have_pair) {
		publish_tls_state(directory, true);
	}

	if (dirty) {
		if (!utils::write_file(path, config.dump(4))) {
			PLOGE.printf("Could not write %s", path.c_str());
		}
	}

	PLOGI.printf("Server identity ready: bind=%s names=%zu tls=%d require_tls=%d strict=%d",
		bootstrapper::bind_address.c_str(),
		bootstrapper::cert_names.size(),
		bootstrapper::tls_requested ? 1 : 0,
		bootstrapper::require_tls ? 1 : 0,
		bootstrapper::strict_hook ? 1 : 0);
}

void bootstrapper::ensure_certificate(const std::string& directory) {
	static std::mutex mutex;
	static bool done = false;

	std::lock_guard lock(mutex);
	if (done) {
		return;
	}
	done = true;

	if (!bootstrapper::tls_requested) {
		PLOGI.printf("TLS is off in server.json, the transport will run in plaintext");
		return;
	}

	if (!tls::openssl_available()) {
		if (bootstrapper::require_tls) {
			PLOGF.printf("TLS is required but the OpenSSL runtime is not present");
			PLOGF.printf("Put libssl-4-x64.dll and libcrypto-4-x64.dll next to version.dll, or turn require_tls off");
		} else {
			PLOGW.printf("The OpenSSL runtime is not present, the transport will run in plaintext");
			PLOGW.printf("Put libssl-4-x64.dll and libcrypto-4-x64.dll next to version.dll to use TLS");
		}
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
		publish_tls_state(directory, false);
		return;
	}

	std::vector<std::string> hosts;
	if (!bootstrapper::bind_address.empty() && bootstrapper::bind_address != "0.0.0.0") {
		hosts.push_back(bootstrapper::bind_address);
	}
	for (const auto& name : bootstrapper::cert_names) {
		hosts.push_back(name);
	}
	hosts.push_back("localhost");
	hosts.push_back("127.0.0.1");

	if (!tls::ensure_certificate(directory, hosts, bootstrapper::cert_file, bootstrapper::key_file)) {
		if (bootstrapper::require_tls) {
			PLOGF.printf("TLS is required but the certificate could not be produced");
		} else {
			PLOGW.printf("TLS is unavailable, the transport will run in plaintext");
		}
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
		publish_tls_state(directory, false);
	}
}

void bootstrapper::teardown_eos() {
	if (!eos_platform::is_platform_created()) {
		PLOGD.printf("Client dropped before the platform was created, nothing to tear down");
		return;
	}

	anticheat_notification::clear_message_to_server_bound();

	const auto anticheat_interface = eos_platform::get_anticheat_client_interface();
	if (anticheat_interface != 0 && eos_anticheat::is_session_active()) {
		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		const auto result = eos_anticheat::end_session(anticheat_interface, options);
		if (result != EOS_Success) {
			PLOGD.printf("Teardown EndSession returned %d", result);
		}
	}

	eos_platform::release_platform();

	// The session is over, so the secret that belonged to it goes too.
	clear_secret();

	PLOGI.printf("Client gone, AntiCheat session and platform released");
}

int bootstrapper::Dummy_WinMain() {
	PLOGI.printf("UnityMain parked, starting the emulator");
	emulator_loop();
	return 0;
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
			if (teardown_pending) {
				teardown_pending = false;
				PLOGI.printf("Client reconnected inside the grace window, keeping the session (platform=%d session=%d)",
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
		}

		if (connected) {
			websocket_server::tick();
		}

		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}

		Sleep(FRAME_MS);
	}

	stopped = true;
	PLOGI.printf("Main loop stopped, exiting");
	utils::flush_logging();

	ExitProcess(0);
}

bool bootstrapper::hook_winmain() {
	if (MH_Initialize() != MH_OK) {
		PLOGF.printf("MH_Initialize failed");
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

void bootstrapper::main(int tcp_port, int http_port) {
	bootstrapper::tcp_port = tcp_port;
	bootstrapper::http_port = http_port;

	const auto directory = utils::executable_directory();
	if (directory.empty()) {
		PLOGF.printf("Could not resolve the executable directory, cannot load the SDK");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}

	prepare_identity(directory);

	const std::string sdk_path = directory + "\\" + EOS_SDK_RELATIVE_PATH;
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