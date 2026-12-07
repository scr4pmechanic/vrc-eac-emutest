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

	static void onCrashCallback(crashlog::CrashEvent event, void*) noexcept {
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

		// Through plog, not printf: a loader host has no console to print to, and the
		// file or the plugin is where this has to land.
		PLOGF.printf("%s", stream.str().c_str());

		// Kept as well. Under Proton it may not surface, which is why it is no longer the
		// only destination.
		MessageBoxA(nullptr, stream.str().c_str(), "Crashed!", MB_OK | MB_ICONERROR);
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