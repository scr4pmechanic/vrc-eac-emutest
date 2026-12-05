#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <common/utils.h>
#include <plog/Log.h>
#include <shlwapi.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "api/api_handler_registry.h"
#include "common/crypto/sha256.h"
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
	// Dummy_WinMain never returns on its own, so a console close had no way to let the
	// game exit. Clearing this makes the loop fall out, which is the only path that lets
	// the process end at all.
	std::atomic<bool> running = true;

	// Set once the loop is behind us, so the shutdown thread can tell a real unwind from
	// a stuck loop instead of guessing at a sleep.
	std::atomic<bool> stopped = false;

	// hook_winmain is declared void in the header, so the outcome is left here for main
	// to read rather than changing the signature. Set from member scope, where the
	// private Dummy_WinMain is reachable unqualified.
	bool hook_installed = false;

	// 30 fps. Integer division truncates 33.33 to 33, which is the frame the loop wants.
	constexpr DWORD FRAME_MS = 1000 / 30;

	// Held on a fatal startup error so the message can be read.
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;

	// How long the session and platform are kept after the client disappears. Tearing
	// down on the first frame of an outage was the single biggest source of churn: a
	// stutter stalled the transport, the close tore down the platform, and the reconnect
	// 250 ms later found a fresh platform with no login on it, so every BeginSession
	// failed with InvalidUser and kicked the player. Ten seconds rides out a hitch, and a
	// relaunch is still caught by the handshake's instance id.
	constexpr auto CLIENT_GRACE = std::chrono::seconds(10);

	// Hex characters. 32 of them is 128 bits; the stored secret is checked against this,
	// so a shorter hand-written value is replaced rather than trusted.
	constexpr size_t SECRET_LENGTH = 32;

	// A teardown that is waiting out CLIENT_GRACE.
	bool teardown_pending = false;
	std::chrono::steady_clock::time_point disconnected_at{};

	// One byte of OS entropy per two hex characters, rather than one call per character.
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

	// The secret and the effective TLS mode live in their own files. Both halves need
	// them, and neither half should be writing the other's config.
	std::string secret_path(const std::string& directory) {
		return directory + "\\eac-emu.secret";
	}

	std::string tls_state_path(const std::string& directory) {
		return directory + "\\eac-emu.tls";
	}

	void publish_tls_state(const std::string& directory, const bool active) {
		if (!utils::write_file(tls_state_path(directory), active ? "1\n" : "0\n")) {
			PLOGE.printf("Could not write %s", tls_state_path(directory).c_str());
		}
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

void bootstrapper::prepare_identity(const std::string& directory) {
	bootstrapper::directory = directory;

	const auto path = server_config_path(directory);
	const auto text = utils::read_file(path);

	nlohmann::json config = nlohmann::json::object();
	if (text.has_value()) {
		try {
			config = nlohmann::json::parse(text.value());
		} catch (const std::exception& error) {
			// dllmain already rejected a malformed file, so this is a read that raced a
			// write. Leave the file alone rather than overwrite it with a fragment.
			PLOGE.printf("server.json is not valid JSON: %s", error.what());
			return;
		}
		if (!config.is_object()) {
			return;
		}
	}

	bool dirty = false;

	// bind wins, then ip, then loopback. The client dials ip, so binding loopback while ip
	// points at a Tailscale or LAN address left the listener unreachable from the only
	// peer that ever connects to it.
	std::string bind;
	if (config.contains("bind") && config["bind"].is_string()) {
		bind = trim(config["bind"].get<std::string>());
	}
	if (bind.empty() && config.contains("ip") && config["ip"].is_string()) {
		bind = trim(config["ip"].get<std::string>());
	}
	if (bind.empty() || bind == "192.168.XXX.XXX") {
		bind = "127.0.0.1";
	}
	bootstrapper::bind_address = bind;

	if (!config.contains("bind")) {
		config["bind"] = bind;
		dirty = true;
	}

	// The secret has its own file, so a client-side config edit cannot drop it.
	const auto stored = utils::read_file(secret_path(directory));
	const auto existing_secret = stored.has_value() ? trim(stored.value()) : std::string();
	if (existing_secret.size() >= SECRET_LENGTH) {
		bootstrapper::secret = existing_secret;
	} else {
		bootstrapper::secret = generate_secret();
		utils::write_file(secret_path(directory), bootstrapper::secret + "\n");
		PLOGI.printf("Generated a shared secret for this install");
	}

	// tls is the operator's switch. It is only defaulted here and never cleared, so
	// turning it on is not undone by the next launch just because the runtime cannot
	// serve it right then; the effective mode is published separately.
	if (!config.contains("tls") || !config["tls"].is_boolean()) {
		config["tls"] = false;
		dirty = true;
	}
	bootstrapper::tls_requested = config["tls"].get<bool>();

	// Read-only check only: a pair from an earlier launch is adopted as is. Minting one
	// needs RSA keygen, which is why that part is not here.
	std::string existing;
	const bool have_pair = bootstrapper::tls_requested && tls::openssl_available() &&
		tls::certificate_available(directory, existing) &&
		utils::read_file(tls::key_path(directory)).has_value();

	if (have_pair) {
		bootstrapper::cert_file = existing;
		bootstrapper::key_file = tls::key_path(directory);
	} else {
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
	}

	if (!bootstrapper::tls_requested) {
		publish_tls_state(directory, false);
	}

	if (dirty) {
		if (!utils::write_file(path, config.dump(4))) {
			PLOGE.printf("Could not write %s", path.c_str());
		}
	}

	PLOGI.printf("Server identity ready: bind=%s secret=%s",
		bootstrapper::bind_address.c_str(),
		bootstrapper::secret.empty() ? "none" : "set");
}

void bootstrapper::ensure_certificate(const std::string& directory) {
	static std::mutex mutex;
	static bool done = false;

	// Both listeners call this, from their own threads. Whoever arrives first does the
	// work; the other waits and then finds it finished.
	std::lock_guard lock(mutex);
	if (done) {
		return;
	}
	done = true;

	if (!bootstrapper::tls_requested) {
		PLOGI.printf("TLS is off in server.json, the transport will run in plaintext");
		publish_tls_state(directory, false);
		return;
	}

	if (!tls::openssl_available()) {
		PLOGW.printf("The OpenSSL runtime is not present, the transport will run in plaintext");
		PLOGW.printf("Copy libssl-3-x64.dll and libcrypto-3-x64.dll next to version.dll to use TLS");
		publish_tls_state(directory, false);
		return;
	}

	const std::vector<std::string> hosts{bootstrapper::bind_address, "localhost", "127.0.0.1"};
	if (!tls::ensure_certificate(directory, hosts, bootstrapper::cert_file, bootstrapper::key_file)) {
		PLOGW.printf("TLS is unavailable, the transport will run in plaintext");
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
		publish_tls_state(directory, false);
		return;
	}

	publish_tls_state(directory, true);
}

void bootstrapper::teardown_eos() {
	if (!eos_platform::is_platform_created()) {
		// The first connection of a launch often drops before Create has been
		// dispatched. There is nothing bound or created yet, so this is not a failure.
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
	PLOGI.printf("Client gone, AntiCheat session and platform released");
}

int bootstrapper::Dummy_WinMain() {
	handler_registry::init();
	api_handler_registry::init();

	// libhv may reinstate its own file logger while starting up; take it back so the
	// session stays in one file.
	utils::bind_libhv_logging();

	// HTTP first: launch() blocks in wait_for_connection(), so starting it afterwards
	// left the login endpoint down until the first websocket client showed up.
	http_server::run(http_port);
	websocket_server::launch(tcp_port);

	bool was_connected = false;

	while (running.load()) {
		const bool connected = websocket_server::has_connection();

		// Only transitions are logged. The state is spelled out on connect rather than
		// sampled every frame, and the begin/end lines already carry the session moves.
		if (was_connected && !connected) {
			// Start the grace clock instead of tearing down immediately.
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

		// Grace expired with nobody back: only now is the session really gone.
		if (teardown_pending && !connected &&
			std::chrono::steady_clock::now() - disconnected_at >= CLIENT_GRACE) {
			teardown_pending = false;
			teardown_eos();
		}

		Sleep(FRAME_MS);  // emulate 30 fps

		if (connected) {
			websocket_server::tick();
		}

		// The platform is kept ticking during the grace window so the session stays warm
		// and its timers stay sane; after a teardown it is idle.
		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}
	}

	stopped = true;
	PLOGI.printf("Main loop stopped, exiting");

	// ExitProcess rather than returning: it runs the atexit handlers and the DLL detach,
	// and it does not depend on Unity unwinding from a WinMain it never called itself.
	ExitProcess(0);
	return 0;
}

void bootstrapper::hook_winmain() {
	hook_installed = false;

	const auto init_result = MH_Initialize();
	if (init_result != MH_OK) {
		PLOGF.printf("MH_Initialize failed: %d", static_cast<int>(init_result));
		return;
	}

	const HMODULE unity_player = GetModuleHandleA("UnityPlayer.dll");
	if (unity_player == nullptr) {
		PLOGF.printf("Could not find UnityPlayer.dll");
		return;
	}

	void* unity_main = GetProcAddress(unity_player, "UnityMain");
	if (unity_main == nullptr) {
		PLOGF.printf("Could not resolve UnityMain");
		return;
	}
	PLOGD.printf("UnityPlayer.dll WinMain=%llx", reinterpret_cast<unsigned long long>(unity_main));

	void* original = nullptr;
	if (MH_CreateHook(unity_main, &Dummy_WinMain, &original) != MH_OK || MH_EnableHook(unity_main) != MH_OK) {
		PLOGF.printf("Failed to create hook of UnityMain");
		return;
	}

	PLOGI.printf("Created WinMain function hook");
	hook_installed = true;
}

void bootstrapper::main(int tcp_port, int http_port) {
	// The parameters shadow the statics, so this has to run before they are read.
	bootstrapper::tcp_port = tcp_port;
	bootstrapper::http_port = http_port;

	const auto directory = utils::executable_directory();
	if (directory.empty()) {
		PLOGF.printf("Could not resolve the executable directory, cannot load the SDK");
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}

	// LoadLibraryA resolves a relative path against the working directory. Under Proton
	// and Steam that is frequently not the game folder, so the old bare literal silently
	// failed to load anything.
	const std::string sdk_path = directory + "\\" + EOS_SDK_RELATIVE_PATH;
	if (LoadLibraryA(sdk_path.c_str()) == nullptr) {
		PLOGF.printf("Failed to load %s (error %lu)", sdk_path.c_str(), GetLastError());
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		return;
	}
	PLOGD.printf("EOSSDK-Win64-Shipping.dll loaded");

	hook_winmain();

	// Runs whether or not the hook took, because the client half needs the secret either
	// way.
	prepare_identity(directory);

	// Returning used to leave the game running with no emulator and no explanation.
	if (!hook_installed) {
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
	}
}