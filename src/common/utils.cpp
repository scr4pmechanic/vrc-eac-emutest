#include "utils.h"

#include <Windows.h>
#include <plog/Init.h>
#include <plog/Log.h>
#include <plog/Util.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>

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

	std::string melon_log_path;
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

	// MelonLoader's shape: [time] [section] message.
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

	bool is_melon_loader() {
		if (GetModuleHandleA("MelonLoader.dll") != nullptr) {
			return true;
		}

		const auto dir = game_directory();
		if (dir.empty()) {
			return false;
		}

		// The Logs directory only exists once MelonLoader has started, which makes it the
		// reliable signal from a late first write.
		for (const auto* candidate : { L"\\MelonLoader", L"\\MelonLoader\\Logs" }) {
			const auto path = dir + candidate;
			const auto attributes = GetFileAttributesW(path.c_str());
			if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
				return true;
			}
		}
		return false;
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

	class FileSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			const std::wstring line = prefix(record.getFunc()) + plog::util::toWide(record.getMessage()) + L"\n";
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

			// MelonLoader rotates the file at startup; the handle goes stale when it
			// recreates it. Reopen once and drop the record if that fails too.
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

			// MelonLoader's own file first so the record lands in Latest.log, then the
			// standalone file if that one cannot be shared.
			for (const auto* candidate : { &melon_log_path, &fallback_path }) {
				if (candidate->empty()) {
					continue;
				}

				const auto wide = to_wide(*candidate);
				if (wide.empty()) {
					continue;
				}

				// FILE_APPEND_DATA puts every write at the true end of file, so the
				// loader's handle and ours can share it without seeking.
				m_file = CreateFileW(wide.c_str(), FILE_APPEND_DATA,
					FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
					nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (m_file != INVALID_HANDLE_VALUE) {
					return true;
				}
			}
			return false;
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

	// Console and file are both written directly. MelonLogger would format the line
	// itself and decide the colours, which leaves the timestamp, brackets and section
	// unchangeable, so the loader is only used to locate its log file.
	class Router : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			ensure_console();
			console_sink()->write(record);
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

	const auto dir = game_directory();
	if (!dir.empty()) {
		const std::wstring name(app_name, app_name + std::strlen(app_name));
		fallback_path = to_utf8(dir + L"\\" + name + L".log");

		if (allow_melon_loader && is_melon_loader()) {
			const auto logs = dir + L"\\MelonLoader";
			// Fails when it already exists, which is the normal case.
			CreateDirectoryW(logs.c_str(), nullptr);
			melon_log_path = to_utf8(logs + L"\\Latest.log");
		}
	} else {
		fallback_path = std::string(app_name) + ".log";
	}

	// A standalone host has no console yet, so it is created here for the plain printf
	// calls that follow. On the loader side the record path allocates it lazily.
	if (!allow_melon_loader) {
		ensure_console();
	}

	auto& logger = plog::init(plog::debug, nullptr);
	logger.addAppender(router());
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