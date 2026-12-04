#include "forwarder.h"

#include <Windows.h>
#include <plog/Log.h>

namespace {
	FARPROC resolve(HMODULE module, const char* name) {
		const auto address = GetProcAddress(module, name);
		if (address == nullptr) {
			PLOGE.printf("version.dll export missing: %s", name);
		}
		return address;
	}
}

void forwarder::setup() {
	TCHAR tzPath[MAX_PATH]{};
	HMODULE sysdll;

	// Get original DLL path and Load it
	if (GetSystemDirectory(tzPath, MAX_PATH) == 0) {
		PLOGF.printf("GetSystemDirectory failed: %lu", static_cast<unsigned long>(GetLastError()));
		return;
	}

	// GetSystemDirectory does not guarantee a trailing separator or room for the name.
	const auto length = lstrlen(tzPath);
	if (length + 9 >= MAX_PATH) {
		PLOGF.printf("System directory path does not fit MAX_PATH");
		return;
	}
	lstrcat(tzPath, TEXT("\\version"));

	sysdll = LoadLibrary(tzPath);
	if (sysdll == NULL) {
		PLOGF.printf("Could not load the original version.dll");
		return;
	}

	// Correct self export address
	originalGetFileVersionInfoA = resolve(sysdll, "GetFileVersionInfoA");
	originalGetFileVersionInfoByHandle = resolve(sysdll, "GetFileVersionInfoByHandle");
	originalGetFileVersionInfoExA = resolve(sysdll, "GetFileVersionInfoExA");
	originalGetFileVersionInfoExW = resolve(sysdll, "GetFileVersionInfoExW");
	originalGetFileVersionInfoSizeA = resolve(sysdll, "GetFileVersionInfoSizeA");
	originalGetFileVersionInfoSizeExA = resolve(sysdll, "GetFileVersionInfoSizeExA");
	originalGetFileVersionInfoSizeExW = resolve(sysdll, "GetFileVersionInfoSizeExW");
	originalGetFileVersionInfoSizeW = resolve(sysdll, "GetFileVersionInfoSizeW");
	originalGetFileVersionInfoW = resolve(sysdll, "GetFileVersionInfoW");
	originalVerFindFileA = resolve(sysdll, "VerFindFileA");
	originalVerFindFileW = resolve(sysdll, "VerFindFileW");
	originalVerInstallFileA = resolve(sysdll, "VerInstallFileA");
	originalVerInstallFileW = resolve(sysdll, "VerInstallFileW");
	originalVerLanguageNameA = resolve(sysdll, "VerLanguageNameA");
	originalVerLanguageNameW = resolve(sysdll, "VerLanguageNameW");
	originalVerQueryValueA = resolve(sysdll, "VerQueryValueA");
	originalVerQueryValueW = resolve(sysdll, "VerQueryValueW");
}