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
#include <sstream>
#include <thread>

#include "melon_log.h"

namespace {
	constexpr WORD TAG_ATTRIBUTE = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
	constexpr WORD WARNING_ATTRIBUTE = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
	constexpr WORD ERROR_ATTRIBUTE = FOREGROUND_RED | FOREGROUND_INTENSITY;

	std::string fallback_path;

	std::wstring timestamp() {
		SYSTEMTIME now{};
		GetLocalTime(&now);

		std::wostringstream ss;
		ss << L"[" << std::setfill(L'0')
			<< std::setw(2) << now.wHour << L":"
			<< std::setw(2) << now.wMinute << L":"
			<< std::setw(2) << now.wSecond << L"."
			<< std::setw(3) << now.wMilliseconds << L"] ";
		return ss.str();
	}

	// MelonLoader's shape: [time] [section] message. The function name replaces the
	// free-text part so a record still says where it came from.
	std::wstring prefix(const char* function) {
		return timestamp() + L"[eac-emu] [" + plog::util::toWide(function != nullptr ? function : "") + L"] ";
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

	bool stdout_is_usable() {
		const auto handle = GetStdHandle(STD_OUTPUT_HANDLE);
		return handle != nullptr && handle != INVALID_HANDLE_VALUE;
	}

	void ensure_console() {
		if (stdout_is_usable()) {
			return;
		}

		if (GetConsoleWindow() == nullptr) {
			if (!AttachConsole(GetCurrentProcessId())) {
				AllocConsole();
			}
		}

		FILE* reopened = nullptr;
		freopen_s(&reopened, "CONOUT$", "w", stdout);
		freopen_s(&reopened, "CONOUT$", "w", stderr);
		freopen_s(&reopened, "CONIN$", "r", stdin);
	}

	class ConsoleSink : public plog::IAppender {
	public:
		void write(const plog::Record& record) override {
			const std::wstring lead = prefix(record.getFunc());
			const std::wstring body = plog::util::toWide(record.getMessage()) + L"\n";

			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return;
			}

			CONSOLE_SCREEN_BUFFER_INFO info{};
			const WORD original = GetConsoleScreenBufferInfo(m_out, &info) ? info.wAttributes : TAG_ATTRIBUTE;

			WORD body_attribute = original;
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

			DWORD written = 0;
			SetConsoleTextAttribute(m_out, TAG_ATTRIBUTE);
			WriteConsoleW(m_out, lead.c_str(), static_cast<DWORD>(lead.size()), &written, nullptr);
			SetConsoleTextAttribute(m_out, body_attribute);
			WriteConsoleW(m_out, body.c_str(), static_cast<DWORD>(body.size()), &written, nullptr);
			SetConsoleTextAttribute(m_out, original);
		}

	private:
		bool ensure() {
			if (m_out != nullptr) {
				return true;
			}

			m_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE | FILE_SHARE_READ,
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

			plog::util::MutexLock lock(m_mutex);
			if (!ensure()) {
				return;
			}

			const auto utf8 = to_utf8(line);
			DWORD written = 0;
			WriteFile(m_file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
		}

	private:
		bool ensure() {
			if (m_tried) {
				return m_file != INVALID_HANDLE_VALUE;
			}
			m_tried = true;

			const auto wide = to_wide(fallback_path);
			if (wide.empty()) {
				return false;
			}

			// FILE_APPEND_DATA puts every write at the true end of file, so several
			// writers can share the handle without seeking.
			m_file = CreateFileW(wide.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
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

	// Routes to MelonLoader when it is the host and the host allows it, and to the
	// console and file sinks otherwise. The MelonLoader decision is taken on the first
	// record because the loader is not mapped yet when this DLL attaches.
	class Router : public plog::IAppender {
	public:
		explicit Router(bool allow_melon_loader) : m_allow_melon_loader(allow_melon_loader) {
		}

		void write(const plog::Record& record) override {
			if (!m_resolved) {
				m_resolved = true;
				m_use_melon = m_allow_melon_loader && is_melon_loader() && melon_log::bind();
			}

			if (m_use_melon && melon_log::is_bound()) {
				melon_log::write(record.getSeverity(), record.getFunc(), plog::util::toWide(record.getMessage()));
				return;
			}

			ensure_console();
			console_sink()->write(record);
			file_sink()->write(record);
		}

	private:
		bool m_allow_melon_loader;
		bool m_resolved = false;
		bool m_use_melon = false;
	};

	Router* router(bool allow_melon_loader) {
		static Router instance(allow_melon_loader);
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
	} else {
		fallback_path = std::string(app_name) + ".log";
	}

	// The MelonLoader path resolves its console on the first record, once the loader is
	// mapped. A standalone host has no console yet, so it is created here for the plain
	// printf calls that follow.
	if (!allow_melon_loader) {
		ensure_console();
	}

	auto& logger = plog::init(plog::debug, nullptr);
	logger.addAppender(router(allow_melon_loader));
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
	std::ifstream stream = std::ifstream(path);
	if (!stream) {
		stream.close();
		return std::nullopt;
	}

	std::string content = std::string(std::istreambuf_iterator(stream), std::istreambuf_iterator<char>());
	stream.close();
	return std::optional{content};
}

void utils::write_file(const std::string& path, const std::string& content) {
	std::ofstream stream = std::ofstream(path);
	stream << content;
	stream.close();
}