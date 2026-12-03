#include "logging.h"

#include <Windows.h>

#include <plog/Appenders/ConsoleAppender.h>
#include <plog/Appenders/RollingFileAppender.h>
#include <plog/Formatters/TxtFormatter.h>
#include <plog/Log.h>

#include <string>

namespace {
	constexpr size_t MAX_LOG_BYTES = 5 * 1024 * 1024;
	constexpr int MAX_LOG_FILES = 3;

	// Prefixes every record so our lines stay identifiable in MelonLoader's console,
	// which is shared with the loader's own output.
	class MelonFormatter : public plog::TxtFormatter {
	public:
		static plog::util::nstring format(const plog::Record& record) {
			plog::util::nstring line = plog::TxtFormatter::format(record);
			line.insert(0, PLOG_STR_LITERAL("[EAC-Emu] "));
			return line;
		}
	};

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

	bool stdout_is_usable() {
		const auto handle = GetStdHandle(STD_OUTPUT_HANDLE);
		return handle != nullptr && handle != INVALID_HANDLE_VALUE;
	}

	// Function-local statics so the appenders outlive the logger without needing a
	// global constructor, and can still take the computed path.
	plog::RollingFileAppender<plog::TxtFormatter>* plain_file(const std::string& path) {
		static plog::RollingFileAppender<plog::TxtFormatter> appender(path.c_str(), MAX_LOG_BYTES, MAX_LOG_FILES);
		return &appender;
	}

	plog::RollingFileAppender<MelonFormatter>* melon_file(const std::string& path) {
		static plog::RollingFileAppender<MelonFormatter> appender(path.c_str(), MAX_LOG_BYTES, MAX_LOG_FILES);
		return &appender;
	}

	plog::ConsoleAppender<MelonFormatter>* melon_console() {
		static plog::ConsoleAppender<MelonFormatter> appender;
		return &appender;
	}

	plog::ConsoleAppender<plog::TxtFormatter>* plain_console() {
		static plog::ConsoleAppender<plog::TxtFormatter> appender;
		return &appender;
	}
}

namespace win_logging {
	bool is_melon_loader() {
		// A loaded module is the direct signal.
		if (GetModuleHandleA("MelonLoader.dll") != nullptr) {
			return true;
		}

		// Fall back to the install directory, which also covers a renamed loader.
		const auto dir = game_directory();
		if (dir.empty()) {
			return false;
		}

		const auto folder = dir + L"\\MelonLoader";
		const auto attributes = GetFileAttributesW(folder.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}

	void init(const char* app_name) {
		static bool initialised = false;
		if (initialised) {
			return;
		}
		initialised = true;

		std::string log_path;

		if (is_melon_loader()) {
			const auto dir = game_directory();
			if (!dir.empty()) {
				const auto logs_dir = dir + L"\\MelonLoader\\Logs";
				// Fails when it already exists, which is the normal case.
				CreateDirectoryW(logs_dir.c_str(), nullptr);

				const auto log_file = logs_dir + L"\\eac-emulator.log";
				log_path = to_utf8(log_file);
			}
		}

		if (log_path.empty()) {
			// Either no MelonLoader, or its directory is unusable. Own window, own file.
			if (GetConsoleWindow() == nullptr) {
				AllocConsole();
				SetConsoleTitleA(app_name);

				// The std handles are bound at process start, so they have to be
				// reopened onto the new console before anything writes to them.
				FILE* reopened = nullptr;
				freopen_s(&reopened, "CONOUT$", "w", stdout);
				freopen_s(&reopened, "CONOUT$", "w", stderr);
				freopen_s(&reopened, "CONIN$", "r", stdin);
			}

			log_path = std::string(app_name) + ".log";

			plog::init(plog::verbose, plain_file(log_path));
			if (stdout_is_usable()) {
				plog::get()->addAppender(plain_console());
			}
			return;
		}

		plog::init(plog::verbose, melon_file(log_path));

		// MelonLoader can be started with the console suppressed; then there is no
		// stdout to mirror to and the file is the only sink.
		if (stdout_is_usable()) {
			plog::get()->addAppender(melon_console());
		}
	}
}