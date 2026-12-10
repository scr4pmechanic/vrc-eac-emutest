#pragma once

#include <winuser.h>

#include <crashlog/address.hpp>
#include <crashlog/crashlog.hpp>
#include <crashlog/exception.hpp>

#include <plog/Log.h>

#include <sstream>
#include <string>
#include <type_traits>
#include <variant>

class exception_handler {
	// MessageBoxTimeoutA is undocumented, so there is no import library entry to link
	// against and it is resolved at runtime.
	using message_box_timeout = int(WINAPI*)(HWND, LPCSTR, LPCSTR, UINT, WORD, DWORD);

	static message_box_timeout box_timeout() {
		static const auto proc = reinterpret_cast<message_box_timeout>(
			GetProcAddress(GetModuleHandleA("user32.dll"), "MessageBoxTimeoutA"));
		return proc;
	}

	template <typename... Ts>
	static std::string format_variant(const std::variant<Ts...>& value) {
		if (value.valueless_by_exception()) {
			return "<valueless>";
		}

		return std::visit([](const auto& arg) -> std::string {
			using T = std::decay_t<decltype(arg)>;
			if constexpr (std::is_same_v<T, bool>) {
				return arg ? "true" : "false";
			} else if constexpr (std::is_pointer_v<T>) {
				std::ostringstream oss;
				oss << static_cast<const void*>(arg);
				return oss.str();
			} else if constexpr (requires(std::ostringstream& os, const T& value) { os << value; }) {
				std::ostringstream oss;
				oss << arg;
				return oss.str();
			} else {
				return "<unprintable>";
			}
		}, value);
	}

	// Both destinations are guarded separately. plog's printf allocates, and a bad_alloc
	// escaping a noexcept callback calls std::terminate before anything is written at all.
	static void report(const std::string& text) noexcept {
		try {
			PLOGF.printf("%s", text.c_str());
		} catch (...) {
		}

		// Timed, not modal. A plain MessageBox cannot be dismissed in a headless Proton
		// session, so it hung the process instead of letting it die.
		try {
			if (const auto box = box_timeout(); box != nullptr) {
				box(nullptr, text.c_str(), "Crashed!", MB_OK | MB_ICONERROR, 0, 20000);
			} else {
				MessageBoxA(nullptr, text.c_str(), "Crashed!", MB_OK | MB_ICONERROR);
			}
		} catch (...) {
		}
	}

	static void onCrashCallback(crashlog::CrashEvent event, void*) noexcept {
		try {
			const auto& info = event.data;
			const auto& metadata = info.exceptionMetadata;

			std::ostringstream stream;
			stream << "========= Exception Info ==========\n";
			stream << "Exception At: " << crashlog::addressToString(metadata.address) << "\n";
			stream << "Exception Code: " << std::hex << metadata.exceptionCode << std::dec
				<< " (" << metadata.exceptionName << ")\n";
			for (const auto& [key, value] : metadata.additionalInfo) {
				stream << "  " << key << ": " << format_variant(value) << "\n";
			}

			stream << "========= Stack Trace ===========\n";
			for (const auto& frame : info.stacktrace) {
				stream << crashlog::addressToString(frame) << "\n";
			}

			stream << "=========== Registers ================\n";
			for (const auto& [reg_name, reg_value] : info.registers) {
				stream << reg_name << ": " << std::hex << reg_value << std::dec << "\n";
			}

			report(stream.str());
		} catch (...) {
			// The crash is often an allocation failure, so the reporting path can fail for
			// the same reason. Say so rather than vanishing into std::terminate.
			report(std::string("========= Exception Info ==========\n"
				"The handler could not build a report (out of memory?)\n"));
		}
	}

public:
	static void init() {
		crashlog::initialize();

		crashlog::InstallOptions options;
		options.callback = &onCrashCallback;

		// Bypasses custom manual SEH filtering blocks.
		crashlog::install(options);
	}
};