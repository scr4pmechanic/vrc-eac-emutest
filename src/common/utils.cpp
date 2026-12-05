#include "utils.h"

#include <Windows.h>
#include <plog/Init.h>
#include <plog/Log.h>
#include <plog/Util.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

// hlog and plog both define LOGD/LOGI/LOGW/LOGE/LOGF with different bodies. Only the
// PLOG* forms are used here, so the redefinition is harmless and the warning is scoped
// to this inclusion.
#pragma warning(push)
#pragma warning(disable : 4005)
#include <hv/hlog.h>
#pragma warning(pop)

#include "log_bridge.h"

namespace {
	// Bright green, kept distinct from the tag.
	constexpr WORD TIME_ATTRIBUTE = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
	// Every bracket and the function name. MelonLoader writes its text in LightGray,
	// which is the console's plain white - no intensity bit.
	constexpr WORD BRACKET_ATTRIBUTE = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
	// The tag is light blue. Bright blue alone is the dark blue slot in Wine's palette.
	constexpr WORD TAG_ATTRIBUTE = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
	constexpr WORD WARNING_ATTRIBUTE = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
	constexpr WORD ERROR_ATTRIBUTE = FOREGROUND_RED | FOREGROUND_INTENSITY;

	// A sink that cannot open retries at this cadence instead of once per record.
	constexpr ULONGLONG OPEN_RETRY_MS = 1000;

	// Names the temporary files in write_file. Atomic because two server threads publish
	// the same state file at the same moment.
	std::atomic<uint32_t> write_counter = 0;

	enum class host_mode {
		// No loader in play. Own window, own file.
		standalone,
		// Loader present, no plugin yet. The bridge buffers; the file is optional.
		loader_file,
		// Loader present and the plugin is connected. Plugin only.
		loader_plugin,
	};

	std::atomic<host_mode> mode{ host_mode::standalone };
	std::atomic<bool> initialised{ false };

	// False where the standalone file must never be made.
	bool file_enabled = true;

	// The standalone copy. Only meaningful when file_enabled.
	std::string log_path;

	std::wstring game_directory() {
		wchar_t path[MAX_PATH]{};
		const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0) {
			return {};
		}

		std::wstring dir(path, length);
		const auto slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos) {
			dir.erase(slash);
		}
		return dir;
	}

	std::string to_utf8(const std::wstring& wide) {
		if (wide.empty()) {
			return {};
		}

		const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
			nullptr, 0, nullptr, nullptr);
		if (size <= 0) {
			return {};
		}

		std::string narrow(static_cast<size_t>(size), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
			narrow.data(), size, nullptr, nullptr);
		return narrow;
	}

	std::wstring to_wide(const std::string& narrow) {
		if (narrow.empty()) {
			return {};
		}

		const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
			nullptr, 0);
		if (size <= 0) {
			return {};
		}

		std::wstring wide(static_cast<size_t>(size), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()),
			wide.data(), size);
		return wide;
	}

	// plog keeps getFunc() narrow and only widens getMessage() through nchar, so the two
	// need different wrapping. Both overloads exist for that reason, not for portability.
	std::wstring as_wide(const char* text) {
		return text != nullptr ? to_wide(std::string(text)) : std::wstring();
	}

	std::wstring as_wide(const wchar_t* text) {
		return text != nullptr ? std::wstring(text) : std::wstring();
	}

	// MSVC's __FUNCTION__, which plog uses, adds two decorations with no informational
	// value: an anonymous namespace is spelled "`anonymous-namespace'::" and a lambda body
	// is suffixed "::<lambda_N>::operator ()". Both are stripped here rather than moving
	// every helper into a named namespace or wrapping every lambda.
	std::string clean_function(const char* function) {
		if (function == nullptr) {
			return {};
		}

		std::string name(function);

		const auto lambda = name.find("::<lambda_");
		if (lambda != std::string::npos) {
			name.erase(lambda);
		}

		constexpr char decoration[] = "`anonymous-namespace'::";
		constexpr size_t decoration_length = sizeof(decoration) - 1;

		if (name.size() > decoration_length && name.compare(0, decoration_length, decoration) == 0) {
			name.erase(0, decoration_length);
		}
		return name;
	}

	void ensure_console() {
		// A valid stdout handle does not mean a console exists: under Proton the game
		// inherits one from the launcher while having no window at all. Only a real
		// console satisfies this.
		if (GetConsoleWindow() != nullptr) {
			return;
		}

		// Own window. AttachConsole is skipped on purpose: the parent is the Proton or
		// Wine wrapper, whose console is not the one on the user's desktop.
		if (!AllocConsole()) {
			return;
		}
		SetConsoleTitleA("EAC Emulator");

		FILE* reopened = nullptr;
		freopen_s(&reopened, "CONOUT$", "w", stdout);
		freopen_s(&reopened, "CONOUT$", "w", stderr);
		freopen_s(&reopened, "CONIN$", "r", stdin);
	}

	// Only consulted when the caller allows a loader at all. The loader's native bootstrap
	// is dobby.dll in 0.7 and MelonLoader.dll before it, and the modules may not be mapped
	// yet, so the filesystem answers as well.
	bool loader_present() {
		if (GetModuleHandleA("MelonLoader.dll") != nullptr || GetModuleHandleA("dobby.dll") != nullptr) {
			return true;
		}

		const auto dir = game_directory();
		if (dir.empty()) {
			return false;
		}

		const auto marker = dir + L"\\MelonLoader";
		const auto attributes = GetFileAttributesW(marker.c_str());
		if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			return true;
		}

		for (const wchar_t* bootstrap : { L"\\dobby.dll", L"\\MelonLoader.dll" }) {
			const auto path = dir + bootstrap;
			if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
				return true;
			}
		}
		return false;
	}

	// EACEMU_LOG_MODE forces a mode, which is the only way to test the plugin branch on a
	// machine with no plugin installed. Unknown values fall through to detection.
	std::optional<host_mode> forced_mode() {
		wchar_t buffer[16]{};
		if (GetEnvironmentVariableW(L"EACEMU_LOG_MODE", buffer, 16) == 0) {
			return std::nullopt;
		}

		const std::wstring value(buffer);
		if (_wcsicmp(value.c_str(), L"console") == 0) {
			return host_mode::standalone;
		}
		if (_wcsicmp(value.c_str(), L"file") == 0) {
			return host_mode::loader_file;
		}
		if (_wcsicmp(value.c_str(), L"plugin") == 0) {
			return host_mode::loader_plugin;
		}
		return std::nullopt;
	}

	std::wstring time_digits() {
		SYSTEMTIME now{};
		GetLocalTime(&now);

		std::wostringstream ss;
		ss << std::setfill(L'0')
			<< std::setw(2) << now.wHour << L":"
			<< std::setw(2) << now.wMinute << L":"
			<< std::setw(2) << now.wSecond << L"."
			<< std::setw(3) << now.wMilliseconds;
		return ss.str();
	}

	// Same line shape MelonLoader writes, so a record reads the same in either place.
	std::wstring prefix(const char* function) {
		return L"[" + time_digits() + L"] [eac-emu] [" + as_wide(function) + L"] ";
	}

	void write_segment(HANDLE out, WORD attribute, const std::wstring& text) {
		if (text.empty()) {
			return;
		}

		SetConsoleTextAttribute(out, attribute);
		DWORD written = 0;
		WriteConsoleW(out, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
	}

	class ConsoleSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			write_line(record.getSeverity(), record.getFunc(), as_wide(record.getMessage()));
		}

		bool write_line(const plog::Severity severity, const char* function, const std::wstring& message) {
			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return false;
			}

			// Written in pieces so each run of text can carry its own attribute: white
			// brackets, green time, white function, light blue tag.
			write_segment(m_out, BRACKET_ATTRIBUTE, L"[");
			write_segment(m_out, TIME_ATTRIBUTE, time_digits());
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] [");
			write_segment(m_out, TAG_ATTRIBUTE, L"eac-emu");
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] [");
			write_segment(m_out, BRACKET_ATTRIBUTE, as_wide(function));
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] ");

			WORD body_attribute = BRACKET_ATTRIBUTE;
			switch (severity) {
			case plog::warning:
				body_attribute = WARNING_ATTRIBUTE;
				break;
			case plog::error:
			case plog::fatal:
				body_attribute = ERROR_ATTRIBUTE;
				break;
			default:
				break;
			}

			write_segment(m_out, body_attribute, message + L"\n");
			SetConsoleTextAttribute(m_out, BRACKET_ATTRIBUTE);
			return true;
		}

	private:
		bool ensure() {
			if (m_out != nullptr) {
				return true;
			}

			m_out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_WRITE | FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, 0, nullptr);
			if (m_out == INVALID_HANDLE_VALUE) {
				m_out = nullptr;
				return false;
			}
			return true;
		}

		plog::util::Mutex m_mutex;
		HANDLE m_out = nullptr;
	};

	// Append-only, and it gives up quietly rather than dropping the record when the path
	// cannot be opened. Nothing rotates this file, so there is no identity check: our own
	// log beside the executable is never moved out from under the handle.
	class FileSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			write_line(record.getSeverity(), record.getFunc(), as_wide(record.getMessage()));
		}

		// Only called during init_logging, before any record is written.
		void set_path(std::string path) {
			m_path = std::move(path);
		}

		// Used when the bridge takes over, and on detach.
		void close() {
			plog::util::MutexLock lock(m_mutex);
			if (m_file != INVALID_HANDLE_VALUE) {
				FlushFileBuffers(m_file);
				CloseHandle(m_file);
				m_file = INVALID_HANDLE_VALUE;
			}
		}

		// For a process that is about to end without a detach.
		void flush() {
			plog::util::MutexLock lock(m_mutex);
			if (m_file != INVALID_HANDLE_VALUE) {
				FlushFileBuffers(m_file);
			}
		}

		// Severity is unused; every line carries the tag and the function instead.
		bool write_line(plog::Severity, const char* function, const std::wstring& message) {
			const std::wstring line = prefix(function) + message + L"\n";
			const auto utf8 = to_utf8(line);
			if (utf8.empty()) {
				return false;
			}

			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return false;
			}

			DWORD written = 0;
			if (WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr)) {
				return true;
			}

			// The handle went stale between the check and the write. Reopen once and drop
			// the record if that fails too.
			CloseHandle(m_file);
			m_file = INVALID_HANDLE_VALUE;
			if (!ensure()) {
				return false;
			}
			return WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != 0;
		}

	private:
		bool ensure() {
			if (m_file != INVALID_HANDLE_VALUE) {
				return true;
			}

			const auto now = GetTickCount64();
			if (now < m_retry_after) {
				return false;
			}
			m_retry_after = now + OPEN_RETRY_MS;

			if (m_path.empty()) {
				return false;
			}

			const auto wide = to_wide(m_path);
			if (wide.empty()) {
				return false;
			}

			// FILE_APPEND_DATA puts every write at the true end of file, so a reader can
			// hold the same file open and neither side has to seek.
			m_file = CreateFileW(wide.c_str(), FILE_APPEND_DATA,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			return m_file != INVALID_HANDLE_VALUE;
		}

		plog::util::Mutex m_mutex;
		std::string m_path;
		HANDLE m_file = INVALID_HANDLE_VALUE;
		ULONGLONG m_retry_after = 0;
	};

	ConsoleSink* console_sink() {
		static ConsoleSink sink;
		return &sink;
	}

	FileSink* file_sink() {
		static FileSink sink;
		return &sink;
	}

	// Writes a mode line to whichever sink is live. In a loader mode it is buffered so it
	// still shows up in the loader's log once the plugin connects, which is the only
	// destination when the file is off.
	void note(const char* function, const std::wstring& message) {
		if (mode == host_mode::standalone) {
			console_sink()->write_line(plog::info, function, message);
			file_sink()->write_line(plog::info, function, message);
			return;
		}

		log_bridge::write(plog::info, function, message);
		if (file_enabled) {
			file_sink()->write_line(plog::info, function, message);
		}
	}

	// Called by the bridge on every transition, on the bridge's own thread. Only the
	// failures are worth a line; a successful connect is implied by the mode line and by
	// the records that follow.
	void on_bridge_transition(const bool connected, const char* reason) {
		if (connected) {
			// Set the mode first so no record can still land in the file after the note.
			mode = host_mode::loader_plugin;

			if (file_enabled) {
				file_sink()->close();
			}
			return;
		}

		// Failures only matter while the file is the destination; once promoted, a drop
		// would be lost in the noise.
		if (mode != host_mode::loader_file) {
			return;
		}

		const std::wstring line = L"Log plugin not connected: " + to_wide(reason)
			+ (file_enabled ? L"; writing to the file until it is" : L"; records are buffered");
		if (file_enabled) {
			file_sink()->write_line(plog::warning, "utils::init_logging", line);
		}
	}

	class Router : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			const std::wstring message = as_wide(record.getMessage());
			const std::string function = clean_function(record.getFunc());

			switch (mode.load()) {
			case host_mode::standalone:
				// Only this mode may allocate a window. A loader host already has one, and
				// a second on top of the game's is what made this feel broken.
				ensure_console();
				console_sink()->write_line(record.getSeverity(), function.c_str(), message);
				file_sink()->write_line(record.getSeverity(), function.c_str(), message);
				break;

			case host_mode::loader_file:
				if (file_enabled) {
					file_sink()->write_line(record.getSeverity(), function.c_str(), message);
				}
				log_bridge::write(record.getSeverity(), function.c_str(), message);
				break;

			case host_mode::loader_plugin:
				log_bridge::write(record.getSeverity(), function.c_str(), message);
				break;
			}
		}
	};

	Router* router() {
		static Router instance;
		return &instance;
	}

	// libhv's own handler signature: the whole formatted line, newline included.
	void forward_libhv(const int level, const char* buffer, const int length) {
		if (buffer == nullptr || length <= 0) {
			return;
		}

		std::string line(buffer, static_cast<size_t>(length));
		while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
			line.pop_back();
		}
		if (line.empty()) {
			return;
		}

		switch (level) {
		case LOG_LEVEL_VERBOSE:
			PLOGV.printf("[hv] %s", line.c_str());
			break;
		case LOG_LEVEL_DEBUG:
			PLOGD.printf("[hv] %s", line.c_str());
			break;
		case LOG_LEVEL_WARN:
			PLOGW.printf("[hv] %s", line.c_str());
			break;
		case LOG_LEVEL_ERROR:
		case LOG_LEVEL_FATAL:
			PLOGE.printf("[hv] %s", line.c_str());
			break;
		default:
			PLOGI.printf("[hv] %s", line.c_str());
			break;
		}
	}

	int libhv_level_for(const plog::Severity severity) {
		switch (severity) {
		case plog::verbose:
			return LOG_LEVEL_VERBOSE;
		case plog::debug:
			return LOG_LEVEL_DEBUG;
		case plog::info:
			return LOG_LEVEL_INFO;
		case plog::warning:
			return LOG_LEVEL_WARN;
		case plog::error:
			return LOG_LEVEL_ERROR;
		default:
			return LOG_LEVEL_FATAL;
		}
	}
}

bool utils::has_console() {
	return GetConsoleWindow() != nullptr;
}

std::string utils::executable_directory() {
	return to_utf8(game_directory());
}

void utils::bind_libhv_logging() {
	// Replacing the handler also stops libhv writing its own libhv.YYYYMMDD.log: the file
	// sink is the handler. That is the point - two files with different clocks and no
	// shared ordering make a session unreadable. Idempotent, and safe to call again after
	// anything that reinstates the file logger.
	static std::atomic<bool> bound = false;
	if (bound.exchange(true)) {
		hlog_set_level(LOG_LEVEL_INFO);
		return;
	}

	hlog_set_handler(forward_libhv);
	hlog_set_level(LOG_LEVEL_INFO);

	if (const auto* logger = plog::get(); logger != nullptr) {
		hlog_set_level(libhv_level_for(logger->getMaxSeverity()));
	}
}

void utils::init_logging(const char* app_name, const bool allow_loader, const bool file_with_loader) {
	if (initialised.exchange(true)) {
		return;
	}

	// forced_mode() wins over everything: an explicit request is the only way to exercise
	// the plugin branch on a machine with no plugin.
	const auto forced = forced_mode();
	const bool loader = allow_loader && loader_present();
	const auto chosen = forced.value_or(loader ? host_mode::loader_file : host_mode::standalone);

	// Standalone always writes a file. A loader host writes one only where the caller
	// asked, which is nowhere on Windows: the plugin carries the records instead.
	file_enabled = chosen == host_mode::standalone || file_with_loader;

	const auto dir = game_directory();
	if (!dir.empty()) {
		const std::wstring name(app_name, app_name + std::strlen(app_name));
		const auto full = dir + L"\\" + name + L".log";

		// Fresh per launch, and removed even when it will not be rewritten so a file left
		// by an earlier run cannot be mistaken for the current one.
		DeleteFileW(full.c_str());

		log_path = to_utf8(full);
	} else {
		log_path = std::string(app_name) + ".log";
	}

	if (file_enabled) {
		file_sink()->set_path(log_path);
	}

	// A standalone host has no console yet, so it is created here for the plain printf
	// calls that follow and for the user to watch.
	if (chosen == host_mode::standalone) {
		ensure_console();
		SetConsoleTitleA("EAC Emulator");
	}

	auto& logger = plog::init(plog::debug, nullptr);
	logger.addAppender(router());

	// After the sinks exist, so the first libhv line has somewhere to land.
	bind_libhv_logging();

	// Only started in a loader mode. Nothing here touches Il2Cpp otherwise, which is what
	// used to burn a thread on the Linux side for a loader it never had.
	if (chosen != host_mode::standalone) {
		mode = host_mode::loader_file;
		log_bridge::set_reporter(&on_bridge_transition);
		log_bridge::start();
	}

	// Only reached once the sinks exist, so it lands in the right place.
	if (chosen == host_mode::standalone) {
		note("utils::init_logging", L"Standalone host, console and file logging");
		return;
	}

	if (file_enabled) {
		note("utils::init_logging",
			L"MelonLoader detected, no console window; log file is " + to_wide(log_path));
	} else {
		note("utils::init_logging",
			L"MelonLoader detected, no console window and no standalone log; waiting for the plugin");
	}

	if (forced.has_value() && *forced == host_mode::loader_plugin) {
		note("utils::init_logging", L"EACEMU_LOG_MODE=plugin, waiting for the log plugin");
	}
}

void utils::flush_logging() {
	file_sink()->flush();
}

void utils::shutdown_logging() {
	log_bridge::stop();
	file_sink()->close();
}

void utils::bind_log_bridge() {
	if (mode == host_mode::loader_file) {
		log_bridge::connect_now();
	}
}

void utils::set_log_level(const plog::Severity severity) {
	auto* logger = plog::get();
	if (logger != nullptr) {
		logger->setMaxSeverity(severity);
	}
	hlog_set_level(libhv_level_for(severity));
}

void utils::sleep(const unsigned int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void utils::wait_for_acknowledge(const unsigned int seconds, const bool terminate) {
	// Detached because both exit() and system("pause") run under the loader lock when
	// reached from DllMain. The process ends when the wait is over, unless the caller
	// wants to carry on.
	std::thread([seconds, terminate] {
		if (has_console()) {
			std::getchar();
		} else {
			std::this_thread::sleep_for(std::chrono::seconds(seconds));
		}

		// Anything still buffered is part of the explanation.
		flush_logging();
		if (terminate) {
			TerminateProcess(GetCurrentProcess(), 1);
		}
	}).detach();
}

std::optional<std::string> utils::read_file(const std::string& path) {
	std::ifstream stream(path, std::ios::binary);
	if (!stream) {
		return std::nullopt;
	}

	const std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	return std::optional{content};
}

bool utils::write_file(const std::string& path, const std::string& content) {
	// Temporary file plus rename. Truncating the target in place left a window in which a
	// crash, or the other half reading at the wrong moment, saw a fragment.
	//
	// The temporary name is unique per call. Both listeners publish the TLS state at the
	// same instant and the fixed ".tmp" made the second CreateFileW fail on a sharing
	// violation, which read as "could not write eac-emu.tls" and cost the client its
	// whole state wait. The share mode below covers the overlap as well.
	const std::string temporary = path + "." + std::to_string(GetCurrentProcessId()) + "."
		+ std::to_string(write_counter.fetch_add(1)) + ".tmp";
	const auto wide_temporary = to_wide(temporary);
	const auto wide_path = to_wide(path);
	if (wide_temporary.empty() || wide_path.empty()) {
		return false;
	}

	const HANDLE file = CreateFileW(wide_temporary.c_str(), GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
		CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}

	bool ok = true;
	size_t written_total = 0;
	while (written_total < content.size()) {
		const auto remaining = content.size() - written_total;
		const DWORD chunk = static_cast<DWORD>(
			remaining > 0x10000 ? 0x10000 : remaining);

		DWORD written = 0;
		if (!WriteFile(file, content.data() + written_total, chunk, &written, nullptr) || written == 0) {
			ok = false;
			break;
		}
		written_total += written;
	}

	if (ok) {
		ok = FlushFileBuffers(file) != 0;
	}
	CloseHandle(file);

	if (!ok) {
		DeleteFileW(wide_temporary.c_str());
		return false;
	}

	// WRITE_THROUGH so the rename itself is on disk before the next launch can read it.
	if (!MoveFileExW(wide_temporary.c_str(), wide_path.c_str(),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(wide_temporary.c_str());
		return false;
	}
	return true;
}