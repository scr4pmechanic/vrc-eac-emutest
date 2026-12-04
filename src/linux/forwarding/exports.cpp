#include <Windows.h>

#include <plog/Log.h>

#include "forwarder.h"

namespace {
	// One line per export so the null check does not have to be repeated by hand.
	bool missing(const char* name) {
		PLOGE.printf("version.dll export was not resolved: %s", name);
		return true;
	}
}

extern "C" __declspec( dllexport ) BOOL DummyGetFileVersionInfoA(LPCSTR lptstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
	using fn = BOOL(__stdcall*)(LPCSTR, DWORD, DWORD, LPVOID);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoA);
	if (original == nullptr && missing("GetFileVersionInfoA")) {
		return FALSE;
	}
	return original(lptstrFilename, dwHandle, dwLen, lpData);
}

extern "C" __declspec( dllexport ) BOOL DummyGetFileVersionInfoByHandle(DWORD dwFlags, HANDLE hFile, LPVOID* lplpData, PDWORD pdwLen) {
	using fn = BOOL(__stdcall*)(DWORD, HANDLE, LPVOID*, PDWORD);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoByHandle);
	if (original == nullptr && missing("GetFileVersionInfoByHandle")) {
		return FALSE;
	}
	return original(dwFlags, hFile, lplpData, pdwLen);
}

extern "C" __declspec( dllexport ) BOOL DummyGetFileVersionInfoExA(DWORD dwFlags, LPCSTR lpwstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
	using fn = BOOL(__stdcall*)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoExA);
	if (original == nullptr && missing("GetFileVersionInfoExA")) {
		return FALSE;
	}
	return original(dwFlags, lpwstrFilename, dwHandle, dwLen, lpData);
}

extern "C" __declspec( dllexport ) BOOL DummyGetFileVersionInfoExW(DWORD dwFlags, LPCWSTR lpwstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
	using fn = BOOL(__stdcall*)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoExW);
	if (original == nullptr && missing("GetFileVersionInfoExW")) {
		return FALSE;
	}
	return original(dwFlags, lpwstrFilename, dwHandle, dwLen, lpData);
}

extern "C" __declspec( dllexport ) DWORD DummyGetFileVersionInfoSizeA(LPCSTR lptstrFilename, LPDWORD lpdwHandle) {
	using fn = DWORD(__stdcall*)(LPCSTR, LPDWORD);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoSizeA);
	if (original == nullptr && missing("GetFileVersionInfoSizeA")) {
		return 0;
	}
	return original(lptstrFilename, lpdwHandle);
}

extern "C" __declspec( dllexport ) DWORD DummyGetFileVersionInfoSizeExA(DWORD dwFlags, LPCSTR lpwstrFilename, LPDWORD lpdwHandle) {
	using fn = DWORD(__stdcall*)(DWORD, LPCSTR, LPDWORD);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoSizeExA);
	if (original == nullptr && missing("GetFileVersionInfoSizeExA")) {
		return 0;
	}
	return original(dwFlags, lpwstrFilename, lpdwHandle);
}

extern "C" __declspec( dllexport ) DWORD DummyGetFileVersionInfoSizeExW(DWORD dwFlags, LPCWSTR lpwstrFilename, LPDWORD lpdwHandle) {
	using fn = DWORD(__stdcall*)(DWORD, LPCWSTR, LPDWORD);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoSizeExW);
	if (original == nullptr && missing("GetFileVersionInfoSizeExW")) {
		return 0;
	}
	return original(dwFlags, lpwstrFilename, lpdwHandle);
}

extern "C" __declspec( dllexport ) DWORD DummyGetFileVersionInfoSizeW(LPCWSTR lptstrFilename, LPDWORD lpdwHandle) {
	using fn = DWORD(__stdcall*)(LPCWSTR, LPDWORD);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoSizeW);
	if (original == nullptr && missing("GetFileVersionInfoSizeW")) {
		return 0;
	}
	return original(lptstrFilename, lpdwHandle);
}

extern "C" __declspec( dllexport ) BOOL DummyGetFileVersionInfoW(LPCWSTR lptstrFilename, DWORD dwHandle, DWORD dwLen, LPVOID lpData) {
	using fn = BOOL(__stdcall*)(LPCWSTR, DWORD, DWORD, LPVOID);
	const auto original = reinterpret_cast<fn>(originalGetFileVersionInfoW);
	if (original == nullptr && missing("GetFileVersionInfoW")) {
		return FALSE;
	}
	return original(lptstrFilename, dwHandle, dwLen, lpData);
}

extern "C" __declspec( dllexport ) DWORD DummyVerFindFileA(DWORD uFlags, LPCSTR szFileName, LPCSTR szWinDir, LPCSTR szAppDir, LPSTR szCurDir, PUINT puCurDirLen, LPSTR szDestDir, PUINT puDestDirLen) {
	using fn = DWORD(__stdcall*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerFindFileA);
	if (original == nullptr && missing("VerFindFileA")) {
		return 0;
	}
	return original(uFlags, szFileName, szWinDir, szAppDir, szCurDir, puCurDirLen, szDestDir, puDestDirLen);
}

extern "C" __declspec( dllexport ) DWORD DummyVerFindFileW(DWORD uFlags, LPCWSTR szFileName, LPCWSTR szWinDir, LPCWSTR szAppDir, LPWSTR szCurDir, PUINT puCurDirLen, LPWSTR szDestDir, PUINT puDestDirLen) {
	using fn = DWORD(__stdcall*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerFindFileW);
	if (original == nullptr && missing("VerFindFileW")) {
		return 0;
	}
	return original(uFlags, szFileName, szWinDir, szAppDir, szCurDir, puCurDirLen, szDestDir, puDestDirLen);
}

extern "C" __declspec( dllexport ) DWORD DummyVerInstallFileA(DWORD uFlags, LPCSTR szSrcFileName, LPCSTR szDestFileName, LPCSTR szSrcDir, LPCSTR szDestDir, LPCSTR szCurDir, LPSTR szTmpFile, PUINT puTmpFileLen) {
	using fn = DWORD(__stdcall*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerInstallFileA);
	if (original == nullptr && missing("VerInstallFileA")) {
		return 0;
	}
	return original(uFlags, szSrcFileName, szDestFileName, szSrcDir, szDestDir, szCurDir, szTmpFile, puTmpFileLen);
}

extern "C" __declspec( dllexport ) DWORD DummyVerInstallFileW(DWORD uFlags, LPCWSTR szSrcFileName, LPCWSTR szDestFileName, LPCWSTR szSrcDir, LPCWSTR szDestDir, LPCWSTR szCurDir, LPWSTR szTmpFile, PUINT puTmpFileLen) {
	using fn = DWORD(__stdcall*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerInstallFileW);
	if (original == nullptr && missing("VerInstallFileW")) {
		return 0;
	}
	return original(uFlags, szSrcFileName, szDestFileName, szSrcDir, szDestDir, szCurDir, szTmpFile, puTmpFileLen);
}

extern "C" __declspec( dllexport ) DWORD DummyVerLanguageNameA(DWORD wLang, LPSTR szLang, DWORD cchLang) {
	using fn = DWORD(__stdcall*)(DWORD, LPSTR, DWORD);
	const auto original = reinterpret_cast<fn>(originalVerLanguageNameA);
	if (original == nullptr && missing("VerLanguageNameA")) {
		return 0;
	}
	return original(wLang, szLang, cchLang);
}

extern "C" __declspec( dllexport ) DWORD DummyVerLanguageNameW(DWORD wLang, LPWSTR szLang, DWORD cchLang) {
	using fn = DWORD(__stdcall*)(DWORD, LPWSTR, DWORD);
	const auto original = reinterpret_cast<fn>(originalVerLanguageNameW);
	if (original == nullptr && missing("VerLanguageNameW")) {
		return 0;
	}
	return original(wLang, szLang, cchLang);
}

extern "C" __declspec( dllexport ) BOOL DummyVerQueryValueA(LPCVOID pBlock, LPCSTR lpSubBlock, LPVOID* lplpBuffer, PUINT puLen) {
	using fn = BOOL(__stdcall*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerQueryValueA);
	if (original == nullptr && missing("VerQueryValueA")) {
		return FALSE;
	}
	return original(pBlock, lpSubBlock, lplpBuffer, puLen);
}

extern "C" __declspec( dllexport ) BOOL DummyVerQueryValueW(LPCVOID pBlock, LPCWSTR lpSubBlock, LPVOID* lplpBuffer, PUINT puLen) {
	using fn = BOOL(__stdcall*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
	const auto original = reinterpret_cast<fn>(originalVerQueryValueW);
	if (original == nullptr && missing("VerQueryValueW")) {
		return FALSE;
	}
	return original(pBlock, lpSubBlock, lplpBuffer, puLen);
}