#pragma once

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

class eos_utils {
public:
	static FARPROC get_eos_proc_addr(const LPCSTR func_name) {
		// GetProcAddress(NULL, ...) crashes rather than returning null, and every
		// resolver calls this before checking the module exists.
		const auto module = GetModuleHandleA("EOSSDK-Win64-Shipping.dll");
		if (module == nullptr) {
			return nullptr;
		}

		return GetProcAddress(module, func_name);
	}
};