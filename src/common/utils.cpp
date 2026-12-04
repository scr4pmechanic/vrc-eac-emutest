#include "utils.h"

#include <Windows.h>
#include <plog/Init.h>
#include <plog/Log.h>
#include <plog/Util.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iterator>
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
	constexpr ULONGLONG BIND_RETRY_MS = 200;

	// EOS_Initialize normally lands within a second or two of the first record and forces
	// a bind through bind_now(), so this only has to cover the case where the loader is
	// genuinely absent. Five seconds keeps the fallback useful instead of starting a
	// minute of silence.
	constexpr ULONGLONG BIND_GIVE_UP_MS = 5000;

	// Only a startup burst is held; the cap stops a runaway from growing unbounded.
	constexpr size_t MAX_HELD_RECORDS = 2000;

	// Set when the host allows the loader. The Linux side passes false.
	bool melon_enabled = false;

	// Only used when the loader is absent or its logger cannot be reached.
	std::string fallback_path;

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

	// The shape the standalone file uses. MelonLogger applies its own timestamp and
	// section, so this is only for the fallback.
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

	// Standalone file. Only reached when there is no loader to log through.
	class FileSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			write_line(record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()));
		}

		// Severity is unused; every line carries the tag and the function instead.
		void write_line(plog::Severity, const char* function, const std::wstring& message) {
			const std::wstring line = prefix(function) + message + L"\n";
			const auto utf8 = to_utf8(line);
			if (utf8.empty()) {
				return;
			}

			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return;
			}

			DWORD written = 0;
			if (WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr)) {
				return;
			}

			// A previous instance or a rotation invalidated the handle. Reopen once and
			// drop the record if that fails too.
			CloseHandle(m_file);
			m_file = INVALID_HANDLE_VALUE;
			m_tried = false;
			if (ensure()) {
				WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
			}
		}

	private:
		bool ensure() {
			if (m_tried) {
				return m_file != INVALID_HANDLE_VALUE;
			}
			m_tried = true;

			if (fallback_path.empty()) {
				return false;
			}

			const auto wide = to_wide(fallback_path);
			if (wide.empty()) {
				return false;
			}

			// FILE_APPEND_DATA puts every write at the true end of file, so another
			// handle can share it without seeking.
			m_file = CreateFileW(wide.c_str(), FILE_APPEND_DATA,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			return m_file != INVALID_HANDLE_VALUE;
		}

		plog::util::Mutex m_mutex;
		bool m_tried = false;
		HANDLE m_file = INVALID_HANDLE_VALUE;
	};

	ConsoleSink* console_sink() {
		static ConsoleSink sink;
		return &sink;
	}

	FileSink* file_sink() {
		static FileSink sink;
		return &sink;
	}

	// Everything the loader host writes goes through MelonLogger: its timestamp, its
	// section, its colours, its Latest.log and its own rotation into Logs/. No second
	// file is opened while the binding is live.
	//
	// bind() needs GameAssembly and the Il2Cpp domain, and the SDK DLL initialises during
	// DllMain long before either is ready, so early records are held and replayed through
	// the loader once it takes. The timer is only the backstop; EOS_Initialize calls
	// bind_now(), which is the attempt that is expected to land.
	class MelonSink : public plog::IAppender {
	public:
		MelonSink() {
			m_next_attempt = GetTickCount64() + FIRST_BIND_DELAY_MS;
		}

		void write(const plog::Record& record) override {
			plog::util::MutexLock lock(m_mutex);

			if (!m_bound) {
				if (m_gave_up) {
					return;
				}

				hold(record);
				try_bind();
				if (!m_bound) {
					return;
				}

				// The binding just took; everything held, this record included, goes out.
				flush();
				return;
			}

			emit(record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()));

			// write() drops the binding when the invoke throws. Mirror that so the next
			// record rebinds instead of silently going nowhere.
			if (!melon_log::is_bound()) {
				m_bound = false;
			}
		}

		// Forces an attempt now and flushes the held burst if it takes. Called from
		// EOS_Initialize, which runs well after the runtime is up.
		void bind_now() {
			plog::util::MutexLock lock(m_mutex);
			if (m_bound || m_gave_up) {
				return;
			}

			m_next_attempt = 0;
			try_bind();
			if (m_bound) {
				flush();
			}
		}

		// True once the loader has been reached at least once.
		bool active() const {
			return m_bound;
		}

		// True when the loader never turned up; the router then uses the file.
		bool gave_up() const {
			return m_gave_up;
		}

		void set_fallback(FileSink* fallback) {
			m_fallback = fallback;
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
			for (const auto& held : m_held) {
				emit(held.severity, held.function.c_str(), held.message);
			}
			m_held.clear();
		}

		void emit(plog::Severity severity, const char* function, const std::wstring& message) {
			melon_log::write(severity, function, message);
		}

		void try_bind() {
			const auto now = GetTickCount64();
			if (now < m_next_attempt) {
				return;
			}

			if (m_first_attempt == 0) {
				m_first_attempt = now;
			}

			m_bound = melon_log::bind();
			if (m_bound) {
				return;
			}

			m_next_attempt = now + BIND_RETRY_MS;

			if (now - m_first_attempt < BIND_GIVE_UP_MS) {
				return;
			}

			m_gave_up = true;

			if (m_fallback == nullptr) {
				m_held.clear();
				return;
			}

			// Say why, with the count, before falling back. Without this the next log is
			// just silence and the stage is gone.
			m_fallback->write_line(plog::warning, "utils::init_logging",
				L"MelonLogger binding failed after 5s (" + to_wide(melon_log::last_failure())
					+ L"), handing " + std::to_wstring(m_held.size())
					+ L" held record(s) to the file");

			for (const auto& held : m_held) {
				m_fallback->write_line(held.severity, held.function.c_str(), held.message);
			}
			m_held.clear();
		}

		struct held_record {
			plog::Severity severity;
			std::string function;
			std::wstring message;
		};

		mutable plog::util::Mutex m_mutex;
		std::deque<held_record> m_held;
		FileSink* m_fallback = nullptr;
		bool m_bound = false;
		bool m_gave_up = false;
		ULONGLONG m_next_attempt = 0;
		ULONGLONG m_first_attempt = 0;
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

			if (melon_enabled) {
				melon_sink()->write(record);
				// Held or already delivered through the loader; the file is only a last
				// resort for a host that never answers.
				if (!melon_sink()->gave_up()) {
					return;
				}
			}

			file_sink()->write(record);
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
		fallback_path = to_utf8(dir + L"\\" + name + L".log");

		if (melon_enabled) {
			// Normally present already; creating them keeps the first write from racing
			// the loader's own setup.
			const auto root = dir + L"\\MelonLoader";
			CreateDirectoryW(root.c_str(), nullptr);
			const auto logs = root + L"\\Logs";
			CreateDirectoryW(logs.c_str(), nullptr);
		}
	} else {
		fallback_path = std::string(app_name) + ".log";
	}

	melon_sink()->set_fallback(file_sink());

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