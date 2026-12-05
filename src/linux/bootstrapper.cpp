#include "bootstrapper.h"

#include <MinHook.h>
#include <common/constants.h>
#include <common/utils.h>
#include <plog/Log.h>
#include <shlwapi.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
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
	// The emulator loop runs on its own thread, so a console close still has a way to let
	// the process end. Clearing this makes the loop fall out.
	std::atomic<bool> running = true;

	// Set once the loop is behind us, so the shutdown thread can tell a real unwind from
	// a stuck loop instead of guessing at a sleep.
	std::atomic<bool> stopped = false;

	// Which takeover path fired. Either is a success; both mean the game is parked.
	std::atomic<bool> unity_main_entered = false;
	std::atomic<bool> player_loop_entered = false;

	// Targets and trampolines, so the watchdog can re-arm without re-resolving.
	void* unity_main_target = nullptr;
	void* player_loop_target = nullptr;
	void* get_proc_address_target = nullptr;
	void* get_proc_address_original = nullptr;

	// 30 fps, as a duration so the loop can sleep the remainder of a frame instead of a
	// fixed amount and drift a little further behind on every hitch.
	constexpr auto FRAME_TIME = std::chrono::milliseconds(1000 / 30);

	// UnityPlayer.dll is not guaranteed to be mapped when this DLL is injected. EAC's
	// loader can get here first, and a single GetModuleHandleA probe then failed silently.
	constexpr ULONGLONG UNITY_RESOLVE_TIMEOUT_MS = 10000;
	constexpr DWORD UNITY_RESOLVE_STEP_MS = 10;

	// How long to wait for a takeover to actually happen before calling it a failure.
	// The player-loop path only needs one frame, so this is generous.
	constexpr ULONGLONG HOOK_CONFIRM_TIMEOUT_MS = 5000;

	// Re-arm cadence for the watchdog. Fast enough that a restore is invisible to the
	// game, slow enough to cost nothing.
	constexpr DWORD HOOK_WATCH_STEP_MS = 250;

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

	// Both listeners publish the TLS state, from their own threads.
	std::mutex publish_mutex;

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

	// The wide APIs need UTF-16 and every path here is narrow. CP_UTF8 matches what
	// utils::write_file uses for the same files, so a delete and a write always agree on
	// the name even on a non-ASCII install path.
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

	// Sleeps out the rest of the current frame. A loop that is already late resets its
	// baseline instead of trying to catch up, which would only make the next frame late
	// as well.
	void sleep_until(const std::chrono::steady_clock::time_point deadline) {
		const auto now = std::chrono::steady_clock::now();
		if (deadline <= now) {
			return;
		}
		Sleep(static_cast<DWORD>(
			std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
	}

	// Points every import slot named UnityMain in the exe at the detour. VRChat resolves
	// it dynamically, so this usually finds nothing; it is kept because a statically
	// linked build would, and it costs one pass.
	size_t repoint_imports(void* replacement) {
		const auto module = reinterpret_cast<uint8_t*>(GetModuleHandleA(nullptr));
		if (module == nullptr) {
			return 0;
		}

		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
			return 0;
		}

		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(module + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE) {
			return 0;
		}

		static constexpr char wanted[] = "UnityMain";
		size_t patched = 0;

		const auto fix = [&](const IMAGE_THUNK_DATA* lookup, IMAGE_THUNK_DATA* address) {
			for (; lookup->u1.Function != 0; ++lookup, ++address) {
				if ((lookup->u1.Ordinal & IMAGE_ORDINAL_FLAG) != 0) {
					continue;
				}

				const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
					module + lookup->u1.AddressOfData);
				if (std::strcmp(reinterpret_cast<const char*>(import->Name), wanted) != 0) {
					continue;
				}

				if (address->u1.Function == reinterpret_cast<ULONG_PTR>(replacement)) {
					continue;
				}

				DWORD previous = 0;
				if (!VirtualProtect(&address->u1.Function, sizeof(void*), PAGE_READWRITE, &previous)) {
					continue;
				}
				address->u1.Function = reinterpret_cast<ULONG_PTR>(replacement);
				VirtualProtect(&address->u1.Function, sizeof(void*), previous, &previous);
				++patched;
			}
		};

		const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
		if (imports.VirtualAddress != 0 && imports.Size != 0) {
			auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(module + imports.VirtualAddress);
			for (; descriptor->Name != 0; ++descriptor) {
				if (descriptor->OriginalFirstThunk == 0) {
					continue;
				}
				fix(reinterpret_cast<const IMAGE_THUNK_DATA*>(module + descriptor->OriginalFirstThunk),
					reinterpret_cast<IMAGE_THUNK_DATA*>(module + descriptor->FirstThunk));
			}
		}

		const auto& delay = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
		if (delay.VirtualAddress != 0 && delay.Size != 0) {
			auto* descriptor = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(module + delay.VirtualAddress);
			for (; descriptor->DllNameRVA != 0; ++descriptor) {
				if (descriptor->ImportNameTableRVA == 0) {
					continue;
				}
				fix(reinterpret_cast<const IMAGE_THUNK_DATA*>(module + descriptor->ImportNameTableRVA),
					reinterpret_cast<IMAGE_THUNK_DATA*>(module + descriptor->ImportAddressTableRVA));
			}
		}

		return patched;
	}

	// Hands back the UnityMain detour to anything that asks kernel32 for it.
	//
	// This is the path that actually matters: VRChat resolves UnityMain dynamically
	// during WinMain, and version.dll is loaded by Wine somewhere inside that same
	// window. Hooking the code bytes loses the race whenever the lookup already
	// happened, and an import-table patch finds nothing because there is no static
	// import. Answering the lookup from here wins it from the inside.
	FARPROC WINAPI detour_get_proc_address(HMODULE module, LPCSTR name) {
		using get_proc_address_fn = FARPROC(WINAPI*)(HMODULE, LPCSTR);
		const auto original = reinterpret_cast<get_proc_address_fn>(get_proc_address_original);

		const FARPROC result = original != nullptr ? original(module, name) : nullptr;
		if (result == nullptr || name == nullptr) {
			return result;
		}

		// Cheap pre-filter: every export VRChat looks up starts with a capital letter, but
		// only UnityMain matters, so compare the length before the bytes.
		if (name[0] != 'U' || std::strcmp(name, "UnityMain") != 0) {
			return result;
		}

		if (module != GetModuleHandleA("UnityPlayer.dll")) {
			return result;
		}

		return reinterpret_cast<FARPROC>(&bootstrapper::Dummy_WinMain);
	}

	// Parks a hooked target. 0xE9 is MinHook's relative jump, 0xFF its absolute form.
	void rearm(void* target) {
		if (target == nullptr) {
			return;
		}

		const auto first = *static_cast<volatile uint8_t*>(target);
		if (first == 0xE9 || first == 0xFF) {
			return;
		}

		if (MH_EnableHook(target) == MH_OK) {
			PLOGW.printf("A takeover hook had been reverted, re-armed");
		}
	}

	// Keeps every path armed for the life of the process, because EAC maps and verifies
	// the game's modules and a restore of those pages silently undoes a hook.
	void start_hook_watchdog() {
		std::thread([] {
			for (;;) {
				Sleep(HOOK_WATCH_STEP_MS);
				if (!running.load()) {
					return;
				}

				rearm(unity_main_target);
				rearm(player_loop_target);
				rearm(get_proc_address_target);
				repoint_imports(reinterpret_cast<void*>(&bootstrapper::Dummy_WinMain));
			}
		}).detach();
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

void bootstrapper::publish_tls_state(const std::string& directory, const bool active) {
	std::lock_guard lock(publish_mutex);
	if (!utils::write_file(tls_state_path(directory), active ? "1\n" : "0\n")) {
		PLOGE.printf("Could not write %s", tls_state_path(directory).c_str());
	}
}

void bootstrapper::prepare_identity(const std::string& directory) {
	bootstrapper::directory = directory;

	// Cleared first, before anything can be decided. A value left by the previous launch
	// is then never read against this one, which is what the client waits on.
	DeleteFileW(to_wide(tls_state_path(directory)).c_str());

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

	// bind wins, then ip, then every interface. The client dials one specific address and
	// the common setup has the halves on different machines, so the old loopback default
	// left a correct client config dialling a socket nothing was listening on. 127.0.0.1
	// is still honoured when it is set explicitly.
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

	// Extra SAN names. A wildcard bind says nothing about the address the client dials,
	// so a remote TLS install lists it here.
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

	// The secret has its own file, so a client-side config edit cannot drop it. A value
	// of the wrong length or with non-hex characters is replaced: it would otherwise
	// only show up as a proof mismatch on every handshake.
	const auto stored = utils::read_file(secret_path(directory));
	const auto existing_secret = stored.has_value() ? trim(stored.value()) : std::string();
	if (crypto::is_hex(existing_secret, SECRET_LENGTH)) {
		bootstrapper::secret = existing_secret;
	} else {
		bootstrapper::secret = generate_secret();
		if (!utils::write_file(secret_path(directory), bootstrapper::secret + "\n")) {
			PLOGE.printf("Could not write %s", secret_path(directory).c_str());
		}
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

	// With a takeover in place the game never runs. When no path fires, this decides
	// whether to sit on the console or let the game run.
	if (!config.contains("strict_hook") || !config["strict_hook"].is_boolean()) {
		config["strict_hook"] = true;
		dirty = true;
	}
	bootstrapper::strict_hook = config["strict_hook"].get<bool>();

	// Read-only check only: a pair from an earlier launch is adopted as is. Minting one
	// needs RSA keygen, which is why that part is not here, and the OpenSSL probe that
	// used to run here is deferred to the listener thread that already has to ask.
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

	// Published now, so the client has an answer even if a listener never gets to its
	// own. The listener republishes the truth once it knows whether its context worked.
	if (!have_pair) {
		publish_tls_state(directory, false);
	}

	if (dirty) {
		if (!utils::write_file(path, config.dump(4))) {
			PLOGE.printf("Could not write %s", path.c_str());
		}
	}

	PLOGI.printf("Server identity ready: bind=%s names=%zu secret=%s tls=%d strict=%d",
		bootstrapper::bind_address.c_str(),
		bootstrapper::cert_names.size(),
		bootstrapper::secret.empty() ? "none" : "set",
		bootstrapper::tls_requested ? 1 : 0,
		bootstrapper::strict_hook ? 1 : 0);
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
		return;
	}

	if (!tls::openssl_available()) {
		PLOGW.printf("The OpenSSL runtime is not present, the transport will run in plaintext");
		PLOGW.printf("Copy libssl-3-x64.dll and libcrypto-3-x64.dll next to version.dll to use TLS");
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
		return;
	}

	// A wildcard bind is not an address a client can verify against, so it is left out of
	// the SAN and the configured names carry the reachable one instead.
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
		PLOGW.printf("TLS is unavailable, the transport will run in plaintext");
		bootstrapper::cert_file.clear();
		bootstrapper::key_file.clear();
	}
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
	unity_main_entered = true;

	// Parked, never returned. Unity's WinMain never proceeds, so nothing of the game is
	// initialized; the emulator runs on its own thread.
	Sleep(INFINITE);
	return 0;
}

void bootstrapper::Dummy_PlayerLoop() {
	// Only reached when UnityMain was already entered before this DLL loaded. One frame
	// is all it takes to stop the simulation from here.
	if (!player_loop_entered.exchange(true)) {
		PLOGI.printf("Unity was already running, parked it in the player loop");
	}

	Sleep(INFINITE);
}

void bootstrapper::emulator_loop() {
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
	auto next_frame = std::chrono::steady_clock::now();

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

		if (connected) {
			websocket_server::tick();
		}

		// The platform is kept ticking during the grace window so the session stays warm
		// and its timers stay sane; after a teardown it is idle.
		if (eos::is_eos_initialized() && eos_platform::is_platform_created()) {
			eos_platform::tick();
		}

		next_frame += FRAME_TIME;
		sleep_until(next_frame);
		if (std::chrono::steady_clock::now() > next_frame) {
			next_frame = std::chrono::steady_clock::now();
		}
	}

	stopped = true;
	PLOGI.printf("Main loop stopped, exiting");
	utils::flush_logging();

	// ExitProcess rather than returning: it runs the atexit handlers and the DLL detach,
	// and it does not depend on Unity unwinding from a WinMain it never called itself.
	ExitProcess(0);
}

void bootstrapper::hook_winmain() {
	const auto init_result = MH_Initialize();
	if (init_result != MH_OK && init_result != MH_ERROR_ALREADY_INITIALIZED) {
		PLOGF.printf("MH_Initialize failed: %d", static_cast<int>(init_result));
		return;
	}

	// GetProcAddress first. It has to be armed before the game can ask, and it is the one
	// path that does not care whether UnityPlayer is mapped yet.
	if (void* original = nullptr;
		MH_CreateHook(reinterpret_cast<void*>(&GetProcAddress),
			reinterpret_cast<void*>(&detour_get_proc_address), &original) == MH_OK
		&& MH_EnableHook(reinterpret_cast<void*>(&GetProcAddress)) == MH_OK) {
		get_proc_address_target = reinterpret_cast<void*>(&GetProcAddress);
		get_proc_address_original = original;
		PLOGD.printf("GetProcAddress hooked for the UnityMain lookup");
	} else {
		PLOGW.printf("Could not hook GetProcAddress, relying on the code hooks");
	}

	// UnityPlayer.dll is not guaranteed to be mapped yet, so this is retried rather than
	// probed once.
	void* unity_main = nullptr;
	const auto deadline = GetTickCount64() + UNITY_RESOLVE_TIMEOUT_MS;
	for (;;) {
		if (const HMODULE unity_player = GetModuleHandleA("UnityPlayer.dll"); unity_player != nullptr) {
			unity_main = GetProcAddress(unity_player, "UnityMain");
			if (unity_main != nullptr) {
				break;
			}
		}
		if (GetTickCount64() >= deadline) {
			PLOGF.printf("UnityMain did not resolve within %llu ms",
				static_cast<unsigned long long>(UNITY_RESOLVE_TIMEOUT_MS));
			return;
		}
		Sleep(UNITY_RESOLVE_STEP_MS);
	}

	// The player loop is the fallback for having loaded after UnityMain was entered. Its
	// absence is not fatal: without it the code hook below is simply the only path.
	const HMODULE unity_player = GetModuleHandleA("UnityPlayer.dll");
	void* player_loop = unity_player != nullptr
		? GetProcAddress(unity_player, "UnityPlayerLoop")
		: nullptr;

	if (player_loop != nullptr) {
		void* player_loop_original = nullptr;
		if (MH_CreateHook(player_loop, reinterpret_cast<void*>(&bootstrapper::Dummy_PlayerLoop),
				&player_loop_original) == MH_OK
			&& MH_EnableHook(player_loop) == MH_OK) {
			player_loop_target = player_loop;
			PLOGD.printf("UnityPlayerLoop hooked as the fallback");
		} else {
			PLOGW.printf("Could not hook UnityPlayerLoop, no fallback if the game is already running");
		}
	} else {
		PLOGW.printf("UnityPlayerLoop not exported, no fallback if the game is already running");
	}

	void* original = nullptr;
	if (MH_CreateHook(unity_main, reinterpret_cast<void*>(&bootstrapper::Dummy_WinMain), &original) != MH_OK
		|| MH_EnableHook(unity_main) != MH_OK) {
		PLOGF.printf("Failed to hook UnityMain at %p", unity_main);
		return;
	}
	unity_main_target = unity_main;

	// Harmless when it finds nothing, and correct if the exe ever links statically.
	const auto slots = repoint_imports(reinterpret_cast<void*>(&bootstrapper::Dummy_WinMain));
	if (slots > 0) {
		PLOGD.printf("Repointed %zu UnityMain import slot(s)", slots);
	}

	start_hook_watchdog();
	PLOGI.printf("Takeover armed");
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

	// Identity first: it loads nothing, and its failures are its own.
	prepare_identity(directory);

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

	// The emulator gets its own thread before anything is parked, because whichever path
	// fires will leave its caller blocked for the life of the process.
	std::thread([] { emulator_loop(); }).detach();

	hook_winmain();

	// Both paths are confirmed rather than assumed: MH_EnableHook returning MH_OK only
	// says the jmp was written, and a hook nobody reaches is a running game with no
	// emulator behind it.
	const auto confirm_deadline = GetTickCount64() + HOOK_CONFIRM_TIMEOUT_MS;
	while (!unity_main_entered.load() && !player_loop_entered.load()
		&& GetTickCount64() < confirm_deadline) {
		Sleep(UNITY_RESOLVE_STEP_MS);
	}

	if (!unity_main_entered.load() && !player_loop_entered.load()) {
		PLOGF.printf("No takeover path fired, the game is running without the emulator");
		utils::flush_logging();

		if (bootstrapper::strict_hook) {
			PLOGI.printf("strict_hook is on, ending the process");
			ExitProcess(1);
		}
		return;
	}

	PLOGI.printf("Takeover confirmed (%s), the game will not run",
		unity_main_entered.load() ? "UnityMain parked" : "player loop parked");
}