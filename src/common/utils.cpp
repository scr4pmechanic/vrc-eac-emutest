#include "utils.h"

#include <Windows.h>
#include <plog/Init.h>
#include <plog/Log.h>
#include <plog/Util.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#include "melon_log.h"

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

	// The loader DLL is loaded during DllMain, and Il2Cpp is not up until the runtime has
	// started, so the binding cannot succeed on the first record. The first attempt is
	// pushed past DllMain, then retried on a timer until it takes.
	constexpr ULONGLONG FIRST_BIND_DELAY_MS = 150;
	constexpr ULONGLONG BIND_RETRY_MS = 250;

	// After this long the retry drops to a slow cadence.
	constexpr ULONGLONG BIND_SLOW_AFTER_MS = 5000;
	constexpr ULONGLONG BIND_SLOW_RETRY_MS = 3000;

	// Stop trying to reach MelonLogger through Il2Cpp after this. Latest.log is written
	// directly the whole time, so this only ends the API attempts.
	constexpr ULONGLONG BIND_ABANDON_MS = 300000;

	// Only the pre-bind burst is held, and only for replay into the loader. The cap
	// stops a runaway from growing unbounded.
	constexpr size_t MAX_HELD_RECORDS = 2000;

	// Bind failures are reported once a minute: a 250 ms retry would repeat the same line
	// four times a second, and the direct append already carries the records themselves.
	constexpr ULONGLONG REPORT_INTERVAL_MS = 60000;

	// A sink that cannot open retries at this cadence instead of once per record.
	constexpr ULONGLONG OPEN_RETRY_MS = 1000;

	// How often a rotating sink checks that its handle still points at its path.
	constexpr ULONGLONG IDENTITY_CHECK_MS = 2000;

	// Set when the host allows the loader. The Linux side passes false.
	bool melon_enabled = false;

	// The standalone copy, always written.
	std::string log_path;

	// MelonLoader's own current log. Written directly while MelonLogger is unreachable.
	std::string melon_log_path;

	// Digits only: the brackets around them are written in the bracket colour so they
	// do not inherit the green.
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

	std::wstring timestamp() {
		return L"[" + time_digits() + L"]";
	}

	// MelonLoader's own line shape, so a directly appended line is indistinguishable from
	// one the loader wrote.
	std::wstring prefix(const char* function) {
		return timestamp() + L" [eac-emu] [" + plog::util::toWide(function != nullptr ? function : "") + L"] ";
	}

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

		const int size = MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()), nullptr, 0);
		if (size <= 0) {
			return {};
		}

		std::wstring wide(static_cast<size_t>(size), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, narrow.c_str(), static_cast<int>(narrow.size()), wide.data(), size);
		return wide;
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
			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return;
			}

			// Written in pieces so each run of text can carry its own attribute: white
			// brackets, green time, white function, light blue tag.
			write_segment(m_out, BRACKET_ATTRIBUTE, L"[");
			write_segment(m_out, TIME_ATTRIBUTE, time_digits());
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] [");
			write_segment(m_out, TAG_ATTRIBUTE, L"eac-emu");
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] [");
			write_segment(m_out, BRACKET_ATTRIBUTE, plog::util::toWide(record.getFunc() != nullptr ? record.getFunc() : ""));
			write_segment(m_out, BRACKET_ATTRIBUTE, L"] ");

			WORD body_attribute = BRACKET_ATTRIBUTE;
			switch (record.getSeverity()) {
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

			write_segment(m_out, body_attribute, plog::util::toWide(record.getMessage()) + L"\n");
			SetConsoleTextAttribute(m_out, BRACKET_ATTRIBUTE);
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

	// One instance per destination. Append-only, reopened after a rotation, and it gives
	// up quietly rather than dropping the record when the path cannot be opened.
	//
	// Append-only also makes truncation self-healing: FILE_APPEND_DATA always writes at
	// the current end of file, so a truncate needs no action here. Only a rotation, where
	// the handle keeps following the moved file and the path grows a new one, needs the
	// handle replaced - hence the identity check.
	class FileSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			write_line(record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()));
		}

		// Only called during init_logging, before any record is written.
		void set_path(std::string path) {
			m_path = std::move(path);
		}

		// For a file the host rotates. Costs one attribute-only open every two seconds.
		void set_track_rotation() {
			m_track_rotation = true;
		}

		// Severity is unused; every line carries the tag and the function instead.
		bool write_line(plog::Severity, const char* function, const std::wstring& message) {
			const std::wstring line = prefix(function) + message + L"\n";
			const auto utf8 = to_utf8(line);
			if (utf8.empty()) {
				return false;
			}

			plog::util::MutexLock lock(m_mutex);

			if (m_track_rotation && m_file != INVALID_HANDLE_VALUE && !still_ours()) {
				// The loader moved the log. The handle is now appending to the archive and
				// the new Latest.log is going without, so drop it and reopen the path.
				CloseHandle(m_file);
				m_file = INVALID_HANDLE_VALUE;
			}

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
		// True when the path still resolves to the file this handle holds open.
		bool still_ours() {
			const auto now = GetTickCount64();
			if (now < m_next_identity_check) {
				return true;
			}
			m_next_identity_check = now + IDENTITY_CHECK_MS;

			BY_HANDLE_FILE_INFORMATION ours{};
			if (!GetFileInformationByHandle(m_file, &ours)) {
				return false;
			}

			const auto wide = to_wide(m_path);
			if (wide.empty()) {
				return true;
			}

			const HANDLE probe = CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (probe == INVALID_HANDLE_VALUE) {
				// Gone for the moment; reopening recreates it.
				return false;
			}

			BY_HANDLE_FILE_INFORMATION theirs{};
			const bool read = GetFileInformationByHandle(probe, &theirs) != 0;
			CloseHandle(probe);

			return read
				&& theirs.dwVolumeSerialNumber == ours.dwVolumeSerialNumber
				&& theirs.nFileIndexHigh == ours.nFileIndexHigh
				&& theirs.nFileIndexLow == ours.nFileIndexLow;
		}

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

			// FILE_APPEND_DATA puts every write at the true end of file, so the loader can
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
		ULONGLONG m_next_identity_check = 0;
		bool m_track_rotation = false;
	};

	ConsoleSink* console_sink() {
		static ConsoleSink sink;
		return &sink;
	}

	FileSink* file_sink() {
		static FileSink sink;
		return &sink;
	}

	FileSink* melon_file_sink() {
		static FileSink sink;
		return &sink;
	}

	// The loader destination. Two ways to reach it, in order of preference:
	//
	// 1. MelonLogger over Il2Cpp - gives the loader's own timestamp, section and colours.
	// 2. MelonLoader/Latest.log appended directly - needs no Il2Cpp at all.
	//
	// (2) is what runs in practice: MelonLoader 0.7 hosts its managed side itself, so its
	// assembly does not appear in the Il2Cpp domain and there is no MelonLogger type to
	// invoke. (2) is used whenever (1) is not bound, and (1) takes over if it ever binds.
	class MelonSink : public plog::IAppender {
	public:
		MelonSink() {
			m_next_attempt = GetTickCount64() + FIRST_BIND_DELAY_MS;
			m_thread = std::thread([this] { bind_loop(); });
		}

		~MelonSink() {
			{
				std::lock_guard lock(m_mutex);
				m_shutdown = true;
			}
			m_cv.notify_all();
			if (m_thread.joinable()) {
				m_thread.join();
			}
		}

		void write(const plog::Record& record) override {
			std::lock_guard lock(m_mutex);

			if (m_bound) {
				emit(record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()));

				// write() drops the binding when the invoke throws. Mirror that so the
				// direct append resumes instead of the record going nowhere.
				if (!melon_log::is_bound()) {
					m_bound = false;
					m_replayed = false;
					m_first_attempt = 0;
					m_next_attempt = 0;
					m_cv.notify_one();
				}
				return;
			}

			// Direct append: this is the copy that lands in Latest.log.
			if (m_melon_file != nullptr && !m_melon_file->write_line(
					record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()))) {
				if (!m_reported_file && m_file != nullptr) {
					m_reported_file = true;
					m_file->write_line(plog::warning, "utils::init_logging",
						L"could not append to " + to_wide(melon_log_path)
							+ L", only the standalone file is being written");
				}
			}

			if (m_stopped || m_replayed) {
				return;
			}

			hold(record);
		}

		// Forces an attempt now. Called from EOS_Initialize, which runs after the runtime
		// is up, so it outranks both the backoff and an abandonment.
		void bind_now() {
			std::lock_guard lock(m_mutex);
			if (m_bound) {
				return;
			}

			m_stopped = false;
			m_first_attempt = 0;
			m_next_attempt = 0;
			m_cv.notify_one();
		}

		bool active() const {
			return m_bound;
		}

		void set_file(FileSink* file) {
			m_file = file;
		}

		void set_melon_file(FileSink* file) {
			m_melon_file = file;
		}

	private:
		void hold(const plog::Record& record) {
			m_held.push_back({record.getSeverity(),
				record.getFunc() != nullptr ? record.getFunc() : "",
				plog::util::toWide(record.getMessage())});

			if (m_held.size() > MAX_HELD_RECORDS) {
				m_held.pop_front();
			}
		}

		void flush() {
			if (m_held.empty()) {
				m_replayed = true;
				return;
			}

			PLOGD.printf("Replaying %zu held record(s) into MelonLogger", m_held.size());
			for (const auto& held : m_held) {
				emit(held.severity, held.function.c_str(), held.message);
			}
			m_held.clear();
			m_replayed = true;
		}

		void emit(plog::Severity severity, const char* function, const std::wstring& message) {
			melon_log::write(severity, function, message);
		}

		// Says which stage the bind stopped at, in both logs, at most once a minute. Only
		// the first one and a reason change are interesting; the records themselves are
		// already flowing through the direct append.
		void report(const char* reason) {
			const auto now = GetTickCount64();
			if (m_reported_reason == reason && now - m_last_report < REPORT_INTERVAL_MS) {
				return;
			}

			m_reported_reason = reason;
			m_last_report = now;

			const std::wstring line = L"MelonLogger not bound: " + to_wide(reason);
			if (m_melon_file != nullptr) {
				m_melon_file->write_line(plog::warning, "utils::init_logging", line);
			}
			if (m_file != nullptr) {
				m_file->write_line(plog::warning, "utils::init_logging", line);
			}
		}

		void bind_loop() {
			std::unique_lock lock(m_mutex);

			while (!m_shutdown) {
				if (m_bound || m_stopped) {
					m_cv.wait(lock);
					continue;
				}

				const auto now = GetTickCount64();
				if (m_next_attempt > now) {
					m_cv.wait_for(lock, std::chrono::milliseconds(m_next_attempt - now));
					continue;
				}

				if (m_first_attempt == 0) {
					m_first_attempt = now;
				}

				if (melon_log::bind()) {
					m_bound = true;
					m_reported_reason.clear();
					PLOGI.printf("MelonLogger bound, records go through the loader from here");
					flush();
					continue;
				}

				report(melon_log::last_failure());

				const auto elapsed = now - m_first_attempt;
				if (elapsed >= BIND_ABANDON_MS) {
					m_stopped = true;
					const std::wstring line = L"Giving up on MelonLogger after "
						+ std::to_wstring(elapsed / 1000) + L"s (" + to_wide(melon_log::last_failure())
						+ L"); Latest.log is written directly instead";
					if (m_melon_file != nullptr) {
						m_melon_file->write_line(plog::warning, "utils::init_logging", line);
					}
					if (m_file != nullptr) {
						m_file->write_line(plog::warning, "utils::init_logging", line);
					}
					continue;
				}

				m_next_attempt = now + (elapsed >= BIND_SLOW_AFTER_MS ? BIND_SLOW_RETRY_MS : BIND_RETRY_MS);
			}
		}

		struct held_record {
			plog::Severity severity;
			std::string function;
			std::wstring message;
		};

		// Recursive because the bind thread logs through plog while holding it, and plog
		// comes straight back into write(). condition_variable_any because plog::Mutex is
		// a CRITICAL_SECTION wrapper and not usable with std::condition_variable.
		std::recursive_mutex m_mutex;
		std::condition_variable_any m_cv;
		std::thread m_thread;
		std::deque<held_record> m_held;
		FileSink* m_file = nullptr;
		FileSink* m_melon_file = nullptr;
		std::string m_reported_reason;
		bool m_reported_file = false;
		bool m_bound = false;
		bool m_replayed = false;
		bool m_stopped = false;
		bool m_shutdown = false;
		ULONGLONG m_next_attempt = 0;
		ULONGLONG m_first_attempt = 0;
		ULONGLONG m_last_report = 0;
	};

	MelonSink* melon_sink() {
		static MelonSink sink;
		return &sink;
	}

	class Router : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			ensure_console();
			console_sink()->write(record);

			// Always. The loader copies are additive and must never be able to swallow a
			// record, so no sink can veto this one.
			file_sink()->write(record);

			if (melon_enabled) {
				melon_sink()->write(record);
			}
		}
	};

	Router* router() {
		static Router instance;
		return &instance;
	}
}

void utils::create_console() {
	ensure_console();
	SetConsoleTitleA("EAC Emulator");
}

std::string utils::executable_directory() {
	return to_utf8(game_directory());
}

void utils::init_logging(const char* app_name, bool allow_melon_loader) {
	static bool initialised = false;
	if (initialised) {
		return;
	}
	initialised = true;

	melon_enabled = allow_melon_loader;

	const auto dir = game_directory();
	if (!dir.empty()) {
		const std::wstring name(app_name, app_name + std::strlen(app_name));
		log_path = to_utf8(dir + L"\\" + name + L".log");

		if (melon_enabled) {
			// Normally present already; creating them keeps the first write from racing
			// the loader's own setup.
			const auto root = dir + L"\\MelonLoader";
			CreateDirectoryW(root.c_str(), nullptr);
			const auto logs = root + L"\\Logs";
			CreateDirectoryW(logs.c_str(), nullptr);

			// Latest.log sits in MelonLoader/ on current versions and in MelonLoader/Logs/
			// on some builds. Follow whichever one the loader already made.
			const auto nested = logs + L"\\Latest.log";
			const auto flat = root + L"\\Latest.log";
			const bool use_nested = GetFileAttributesW(nested.c_str()) != INVALID_FILE_ATTRIBUTES;
			melon_log_path = to_utf8(use_nested ? nested : flat);
		}
	} else {
		log_path = std::string(app_name) + ".log";
	}

	file_sink()->set_path(log_path);
	melon_file_sink()->set_path(melon_log_path);
	// The loader rotates this one out into Logs/, so the handle has to keep up.
	melon_file_sink()->set_track_rotation();
	melon_sink()->set_file(file_sink());
	melon_sink()->set_melon_file(melon_file_sink());

	// A standalone host has no console yet, so it is created here for the plain printf
	// calls that follow. On the loader side the record path allocates it lazily.
	if (!allow_melon_loader) {
		ensure_console();
	}

	auto& logger = plog::init(plog::debug, nullptr);
	logger.addAppender(router());
}

void utils::bind_melon_logger() {
	if (!melon_enabled) {
		return;
	}

	melon_sink()->bind_now();
}

void utils::set_log_level(plog::Severity severity) {
	auto* logger = plog::get();
	if (logger != nullptr) {
		logger->setMaxSeverity(severity);
	}
}

void utils::sleep(unsigned int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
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
	std::ofstream stream(path, std::ios::binary | std::ios::trunc);
	if (!stream) {
		return false;
	}

	stream.write(content.data(), static_cast<std::streamsize>(content.size()));
	stream.flush();
	return static_cast<bool>(stream);
}