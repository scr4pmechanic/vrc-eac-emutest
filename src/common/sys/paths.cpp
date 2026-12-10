#include "paths.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <fstream>

#include "text.h"

namespace {
	// Unique per call: both listeners publish the TLS state at the same instant and a
	// fixed ".tmp" failed the second one on a sharing violation.
	std::atomic<uint32_t> counter = 0;

	std::wstring game_directory() {
		wchar_t path[MAX_PATH]{};
		const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0) {
			return {};
		}

		// length == MAX_PATH means the path may have been cut short; a MAX_PATH buffer
		// cannot tell, so the truncation is accepted.
		std::wstring dir(path, length);
		const auto slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos) {
			dir.erase(slash);
		}
		return dir;
	}
}

std::string paths::executable_directory() {
	return text::as_utf8(game_directory());
}

std::optional<std::string> paths::read_file(const std::string& path) {
	std::ifstream stream(path, std::ios::binary | std::ios::ate);
	if (!stream) {
		return std::nullopt;
	}

	// tellg() answers -1 for things that open without a size, a directory being the usual
	// one. Cast straight to size_t and that becomes SIZE_MAX, which no string can hold.
	const auto end = stream.tellg();
	if (end < 0) {
		return std::nullopt;
	}

	const auto size = static_cast<size_t>(end);
	std::string content(size, '\0');
	if (size > 0) {
		stream.seekg(0);
		stream.read(content.data(), static_cast<std::streamsize>(size));

		// Short read: keep what actually arrived rather than a buffer of NULs.
		const auto got = static_cast<size_t>(stream.gcount());
		if (got != size) {
			content.resize(got);
		}
	}
	return content;
}

bool paths::write_file(const std::string& path, const std::string& content) {
	const std::string temporary = path + "." + std::to_string(GetCurrentProcessId()) + "."
		+ std::to_string(counter.fetch_add(1)) + ".tmp";
	const auto wide_temporary = text::as_wide(temporary);
	const auto wide_path = text::as_wide(path);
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
	for (size_t done = 0; done < content.size();) {
		const auto left = content.size() - done;
		const auto chunk = static_cast<DWORD>(left > 0xFFFFFFFF ? 0xFFFFFFFF : left);

		DWORD written = 0;
		if (!WriteFile(file, content.data() + done, chunk, &written, nullptr) || written == 0) {
			ok = false;
			break;
		}
		done += written;
	}

	if (ok) {
		ok = FlushFileBuffers(file) != 0;
	}
	CloseHandle(file);

	// WRITE_THROUGH so the rename is on disk before the next launch can read it.
	if (ok && MoveFileExW(wide_temporary.c_str(), wide_path.c_str(),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		return true;
	}

	DeleteFileW(wide_temporary.c_str());
	return false;
}