#include "melon_log.h"

#include <Windows.h>

#include <cstddef>
#include <cstring>
#include <string>

namespace {
	using domain_get_fn = void* (*)();
	using thread_attach_fn = void* (*)(void*);
	using domain_get_assemblies_fn = const void** (*)(const void*, size_t*);
	using assembly_get_image_fn = const void* (*)(const void*);
	using image_get_name_fn = const char* (*)(const void*);
	using class_from_name_fn = void* (*)(const void*, const char*, const char*);
	using class_get_method_fn = const void* (*)(void*, const char*, int);
	using string_new_fn = void* (*)(const char*);
	using runtime_invoke_fn = void* (*)(const void*, void*, void**, void**);
	using array_new_fn = void* (*)(void*, size_t);
	using get_corlib_fn = const void* (*)();

	struct api_table {
		domain_get_fn domain_get{};
		thread_attach_fn thread_attach{};
		domain_get_assemblies_fn domain_get_assemblies{};
		assembly_get_image_fn assembly_get_image{};
		image_get_name_fn image_get_name{};
		class_from_name_fn class_from_name{};
		class_get_method_fn class_get_method_from_name{};
		string_new_fn string_new{};
		runtime_invoke_fn runtime_invoke{};
		array_new_fn array_new{};
		get_corlib_fn get_corlib{};
	};

	api_table api;
	void* domain = nullptr;
	const void* msg_method = nullptr;
	const void* warning_method = nullptr;
	const void* error_method = nullptr;
	void* empty_args = nullptr;
	bool bound = false;

	template <typename T>
	bool resolve(HMODULE module, T& target, const char* name) {
		target = reinterpret_cast<T>(GetProcAddress(module, name));
		return target != nullptr;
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

	std::wstring to_wide(const char* narrow) {
		if (narrow == nullptr || *narrow == '\0') {
			return {};
		}

		const int size = MultiByteToWideChar(CP_UTF8, 0, narrow, -1, nullptr, 0);
		if (size <= 0) {
			return {};
		}

		// size includes the terminator; the string buffer is null-terminated past its
		// size, so writing all of it fits exactly.
		std::wstring wide(static_cast<size_t>(size - 1), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, narrow, -1, wide.data(), size);
		return wide;
	}

	// MelonLogger takes (string, params object[]), so both arities are tried rather than
	// assuming the current one. Returns the arity through param_count.
	const void* find_method(void* klass, const char* name, int& param_count) {
		const void* method = api.class_get_method_from_name(klass, name, 1);
		if (method != nullptr) {
			param_count = 1;
			return method;
		}

		method = api.class_get_method_from_name(klass, name, 2);
		if (method != nullptr) {
			param_count = 2;
		}
		return method;
	}
}

bool melon_log::is_bound() {
	return bound;
}

bool melon_log::bind() {
	if (bound) {
		return true;
	}

	const auto game_assembly = GetModuleHandleA("GameAssembly.dll");
	if (game_assembly == nullptr) {
		return false;
	}

	if (!resolve(game_assembly, api.domain_get, "il2cpp_domain_get")
		|| !resolve(game_assembly, api.thread_attach, "il2cpp_thread_attach")
		|| !resolve(game_assembly, api.domain_get_assemblies, "il2cpp_domain_get_assemblies")
		|| !resolve(game_assembly, api.assembly_get_image, "il2cpp_assembly_get_image")
		|| !resolve(game_assembly, api.image_get_name, "il2cpp_image_get_name")
		|| !resolve(game_assembly, api.class_from_name, "il2cpp_class_from_name")
		|| !resolve(game_assembly, api.class_get_method_from_name, "il2cpp_class_get_method_from_name")
		|| !resolve(game_assembly, api.string_new, "il2cpp_string_new")
		|| !resolve(game_assembly, api.runtime_invoke, "il2cpp_runtime_invoke")
		|| !resolve(game_assembly, api.array_new, "il2cpp_array_new")
		|| !resolve(game_assembly, api.get_corlib, "il2cpp_get_corlib")) {
		return false;
	}

	domain = api.domain_get();
	if (domain == nullptr) {
		return false;
	}

	// MelonLoader.dll sits outside the managed folder, so it is looked up among the
	// assemblies already in the domain instead of being opened from disk.
	size_t count = 0;
	const auto assemblies = api.domain_get_assemblies(domain, &count);
	if (assemblies == nullptr || count == 0) {
		return false;
	}

	void* melon_logger = nullptr;
	for (size_t i = 0; i < count; ++i) {
		const auto image = api.assembly_get_image(assemblies[i]);
		if (image == nullptr) {
			continue;
		}

		const auto name = api.image_get_name(image);
		if (name == nullptr || _stricmp(name, "MelonLoader.dll") != 0) {
			continue;
		}

		auto* klass = api.class_from_name(image, "MelonLoader", "MelonLogger");
		if (klass != nullptr) {
			melon_logger = klass;
			break;
		}
	}

	if (melon_logger == nullptr) {
		return false;
	}

	int arity = 0;
	msg_method = find_method(melon_logger, "Msg", arity);
	warning_method = find_method(melon_logger, "Warning", arity);
	error_method = find_method(melon_logger, "Error", arity);
	if (msg_method == nullptr || warning_method == nullptr || error_method == nullptr) {
		return false;
	}

	if (arity == 2) {
		// The params array has to exist; a null one makes string.Format throw.
		const auto corlib = api.get_corlib();
		if (corlib == nullptr) {
			return false;
		}

		auto* object_class = api.class_from_name(corlib, "System", "Object");
		if (object_class == nullptr) {
			return false;
		}

		empty_args = api.array_new(object_class, 0);
		if (empty_args == nullptr) {
			return false;
		}
	}

	bound = true;
	return true;
}

void melon_log::write(plog::Severity severity, const char* function, const std::wstring& message) {
	if (!bound) {
		return;
	}

	const void* method = msg_method;
	if (severity == plog::warning) {
		method = warning_method;
	} else if (severity == plog::error || severity == plog::fatal) {
		method = error_method;
	}

	std::wstring line = L"[eac-emu] [";
	line += to_wide(function);
	line += L"] ";
	line += message;

	const auto utf8 = to_utf8(line);

	api.thread_attach(domain);

	void* text = api.string_new(utf8.c_str());
	if (text == nullptr) {
		return;
	}

	void* args[2] = { text, empty_args };
	void* exception = nullptr;
	api.runtime_invoke(method, nullptr, args, &exception);

	if (exception != nullptr) {
		// A throw means the signature moved; stop trying rather than raising one per line.
		bound = false;
	}
}