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
	using image_get_class_count_fn = size_t (*)(const void*);
	using image_get_class_fn = const void* (*)(const void*, size_t);
	using class_get_name_fn = const char* (*)(void*);
	using class_get_methods_fn = const void* (*)(void*, void**);
	using method_get_name_fn = const char* (*)(const void*);
	using method_get_param_count_fn = unsigned int (*)(const void*);
	using method_get_param_fn = const void* (*)(const void*, unsigned int);
	using type_get_name_fn = const char* (*)(const void*);
	using string_new_fn = void* (*)(const char*);
	using runtime_invoke_fn = void* (*)(const void*, void*, void**, void**);
	using free_fn = void (*)(void*);

	struct api_table {
		domain_get_fn domain_get{};
		thread_attach_fn thread_attach{};
		domain_get_assemblies_fn domain_get_assemblies{};
		assembly_get_image_fn assembly_get_image{};
		image_get_name_fn image_get_name{};
		image_get_class_count_fn image_get_class_count{};
		image_get_class_fn image_get_class{};
		class_get_name_fn class_get_name{};
		class_get_methods_fn class_get_methods{};
		method_get_name_fn method_get_name{};
		method_get_param_count_fn method_get_param_count{};
		method_get_param_fn method_get_param{};
		type_get_name_fn type_get_name{};
		string_new_fn string_new{};
		runtime_invoke_fn runtime_invoke{};
		// Optional: releases the type names, which are the only allocated ones here.
		free_fn free_{};
	};

	api_table api;
	void* domain = nullptr;
	const void* msg_method = nullptr;
	const void* warning_method = nullptr;
	const void* error_method = nullptr;
	bool bound = false;

	const char* failure = "not attempted";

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

	// Only il2cpp_type_get_name allocates. il2cpp_image_get_name and
	// il2cpp_method_get_name hand back pointers straight into image and method
	// metadata, and freeing those with il2cpp_free corrupts the Il2Cpp heap - the
	// crash lands inside il2cpp_free on the next allocation.
	void release_type_name(const char* name) {
		if (name != nullptr && api.free_ != nullptr) {
			api.free_(const_cast<char*>(name));
		}
	}

	// The loader's native bootstrap is dobby.dll in 0.7 and MelonLoader.dll before it.
	// Its managed assembly only reaches the domain once that bootstrap has run, so this
	// separates "has not started yet" from "the class was renamed".
	bool loader_module_mapped() {
		return GetModuleHandleA("MelonLoader.dll") != nullptr
			|| GetModuleHandleA("dobby.dll") != nullptr;
	}

	// Only a hint for search order: in 0.7 MelonLoader.dll is the native bootstrap and
	// the managed assembly carries a different image name, so the name cannot decide
	// anything. A loose substring match just gets the likely image looked at first.
	bool is_loader_hint(const char* name) {
		return name != nullptr && _strnicmp(name, "MelonLoader", 11) == 0;
	}

	// Arity alone is ambiguous: Msg has both (string) and (object) overloads, and a
	// ColorARGB/ConsoleColor overload would misread a string argument. Match the
	// parameter type, preferring string and falling back to object.
	const void* find_method(void* klass, const char* name) {
		for (const char* wanted : { "System.String", "System.Object" }) {
			void* iter = nullptr;
			while (const void* method = api.class_get_methods(klass, &iter)) {
				if (api.method_get_param_count(method) != 1) {
					continue;
				}

				// Metadata string: compare only, never free.
				const char* method_name = api.method_get_name(method);
				if (method_name == nullptr || std::strcmp(method_name, name) != 0) {
					continue;
				}

				const void* param = api.method_get_param(method, 0);
				if (param == nullptr) {
					continue;
				}

				const char* type_name = api.type_get_name(param);
				const bool type_matches = type_name != nullptr && std::strcmp(type_name, wanted) == 0;
				release_type_name(type_name);
				if (type_matches) {
					return method;
				}
			}
		}
		return nullptr;
	}

	struct logger_lookup {
		void* klass = nullptr;
		const void* msg = nullptr;
		const void* warning = nullptr;
		const void* error = nullptr;
	};

	// Matched by class name across the whole image, with the namespace ignored: it has
	// already moved once (MelonLoader.MelonLogger in 0.6, MelonLoader.Core in 0.7), so
	// assuming either one breaks on the other version. A same-named unrelated class is
	// rejected by requiring all three log methods to resolve.
	bool find_logger_in_image(const void* image, logger_lookup& out) {
		if (api.image_get_class_count == nullptr || api.image_get_class == nullptr) {
			return false;
		}

		const auto class_count = api.image_get_class_count(image);
		for (size_t i = 0; i < class_count; ++i) {
			void* klass = const_cast<void*>(api.image_get_class(image, i));
			if (klass == nullptr) {
				continue;
			}

			// Metadata string: read only.
			const char* name = api.class_get_name(klass);
			if (name == nullptr || std::strcmp(name, "MelonLogger") != 0) {
				continue;
			}

			const void* msg = find_method(klass, "Msg");
			const void* warning = find_method(klass, "Warning");
			const void* error = find_method(klass, "Error");
			if (msg == nullptr || warning == nullptr || error == nullptr) {
				continue;
			}

			out.klass = klass;
			out.msg = msg;
			out.warning = warning;
			out.error = error;
			return true;
		}
		return false;
	}

	bool resolve_api() {
		const auto game_assembly = GetModuleHandleA("GameAssembly.dll");
		if (game_assembly == nullptr) {
			failure = "GameAssembly.dll not mapped";
			return false;
		}

		const bool resolved = resolve(game_assembly, api.domain_get, "il2cpp_domain_get")
			&& resolve(game_assembly, api.thread_attach, "il2cpp_thread_attach")
			&& resolve(game_assembly, api.domain_get_assemblies, "il2cpp_domain_get_assemblies")
			&& resolve(game_assembly, api.assembly_get_image, "il2cpp_assembly_get_image")
			&& resolve(game_assembly, api.image_get_name, "il2cpp_image_get_name")
			&& resolve(game_assembly, api.image_get_class_count, "il2cpp_image_get_class_count")
			&& resolve(game_assembly, api.image_get_class, "il2cpp_image_get_class")
			&& resolve(game_assembly, api.class_get_name, "il2cpp_class_get_name")
			&& resolve(game_assembly, api.class_get_methods, "il2cpp_class_get_methods")
			&& resolve(game_assembly, api.method_get_name, "il2cpp_method_get_name")
			&& resolve(game_assembly, api.method_get_param_count, "il2cpp_method_get_param_count")
			&& resolve(game_assembly, api.method_get_param, "il2cpp_method_get_param")
			&& resolve(game_assembly, api.type_get_name, "il2cpp_type_get_name")
			&& resolve(game_assembly, api.string_new, "il2cpp_string_new")
			&& resolve(game_assembly, api.runtime_invoke, "il2cpp_runtime_invoke");

		// Optional: only the type-name release uses it.
		resolve(game_assembly, api.free_, "il2cpp_free");

		if (!resolved) {
			failure = "il2cpp exports missing from GameAssembly.dll";
		}
		return resolved;
	}
}

bool melon_log::is_bound() {
	return bound;
}

const char* melon_log::last_failure() {
	return failure;
}

bool melon_log::bind() {
	if (bound) {
		return true;
	}

	msg_method = warning_method = error_method = nullptr;
	failure = "unset";

	if (!resolve_api()) {
		return false;
	}

	domain = api.domain_get();
	if (domain == nullptr) {
		failure = "Il2Cpp domain not initialised yet";
		return false;
	}

	api.thread_attach(domain);

	size_t count = 0;
	const auto assemblies = api.domain_get_assemblies(domain, &count);
	if (assemblies == nullptr || count == 0) {
		failure = "domain has no assemblies";
		return false;
	}

	// Two passes: images whose name looks like the loader first, then everything else.
	// The second pass is what actually finds it on 0.7, where the managed assembly is
	// not named after the module that is mapped.
	for (int pass = 0; pass < 2; ++pass) {
		for (size_t i = 0; i < count; ++i) {
			const auto image = api.assembly_get_image(assemblies[i]);
			if (image == nullptr) {
				continue;
			}

			// Metadata string: read only, no free.
			const bool hinted = is_loader_hint(api.image_get_name(image));
			if ((pass == 0) != hinted) {
				continue;
			}

			logger_lookup found;
			if (!find_logger_in_image(image, found)) {
				continue;
			}

			msg_method = found.msg;
			warning_method = found.warning;
			error_method = found.error;
			bound = true;
			failure = "bound";
			return true;
		}
	}

	failure = loader_module_mapped()
		? "no MelonLogger type with Msg/Warning/Error in any domain assembly"
		: "MelonLoader is not running (no bootstrap module mapped)";
	return false;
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

	// Msg is static, so the tag has to stay in the body: there is no instance to carry
	// the section.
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

	void* args[1] = { text };
	void* exception = nullptr;
	// Static method: obj is ignored, so null is correct.
	api.runtime_invoke(method, nullptr, args, &exception);

	if (exception != nullptr) {
		// The signature moved. Drop the binding; the caller retries and rebinds.
		bound = false;
		failure = "runtime_invoke threw";
	}
}