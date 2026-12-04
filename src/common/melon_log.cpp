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
	using class_get_methods_fn = const void* (*)(void*, void**);
	using method_get_name_fn = const char* (*)(const void*);
	using method_get_param_count_fn = unsigned int (*)(const void*);
	using method_get_param_fn = const void* (*)(const void*, unsigned int);
	using type_get_name_fn = const char* (*)(const void*);
	using string_new_fn = void* (*)(const char*);
	using object_new_fn = void* (*)(void*);
	using runtime_invoke_fn = void* (*)(const void*, void*, void**, void**);

	struct api_table {
		domain_get_fn domain_get{};
		thread_attach_fn thread_attach{};
		domain_get_assemblies_fn domain_get_assemblies{};
		assembly_get_image_fn assembly_get_image{};
		image_get_name_fn image_get_name{};
		class_from_name_fn class_from_name{};
		class_get_method_fn class_get_method_from_name{};
		class_get_methods_fn class_get_methods{};
		method_get_name_fn method_get_name{};
		method_get_param_count_fn method_get_param_count{};
		method_get_param_fn method_get_param{};
		type_get_name_fn type_get_name{};
		string_new_fn string_new{};
		object_new_fn object_new{};
		runtime_invoke_fn runtime_invoke{};
	};

	api_table api;
	void* domain = nullptr;
	void* instance = nullptr;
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

				const char* method_name = api.method_get_name(method);
				if (method_name == nullptr || std::strcmp(method_name, name) != 0) {
					continue;
				}

				const void* param = api.method_get_param(method, 0);
				if (param == nullptr) {
					continue;
				}

				const char* type_name = api.type_get_name(param);
				if (type_name != nullptr && std::strcmp(type_name, wanted) == 0) {
					return method;
				}
			}
		}
		return nullptr;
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
			&& resolve(game_assembly, api.class_from_name, "il2cpp_class_from_name")
			&& resolve(game_assembly, api.class_get_method_from_name, "il2cpp_class_get_method_from_name")
			&& resolve(game_assembly, api.class_get_methods, "il2cpp_class_get_methods")
			&& resolve(game_assembly, api.method_get_name, "il2cpp_method_get_name")
			&& resolve(game_assembly, api.method_get_param_count, "il2cpp_method_get_param_count")
			&& resolve(game_assembly, api.method_get_param, "il2cpp_method_get_param")
			&& resolve(game_assembly, api.type_get_name, "il2cpp_type_get_name")
			&& resolve(game_assembly, api.string_new, "il2cpp_string_new")
			&& resolve(game_assembly, api.object_new, "il2cpp_object_new")
			&& resolve(game_assembly, api.runtime_invoke, "il2cpp_runtime_invoke");

		if (!resolved) {
			failure = "il2cpp exports missing from GameAssembly.dll";
		}
		return resolved;
	}

	// The managed assembly is only ever named MelonLoader.dll; matching loosely covers a
	// suffix or a case change without picking up an unrelated image.
	bool is_loader_image(const char* name) {
		if (name == nullptr) {
			return false;
		}

		const auto length = std::strlen(name);
		if (length < 15) {
			return false;
		}

		return _strnicmp(name, "MelonLoader", 11) == 0
			&& _stricmp(name + length - 4, ".dll") == 0;
	}

	// MelonLogger.Instance(string) - the loader then prints its own [eac-emu] section
	// in the mod colour and keeps Warning/Error on their own colours.
	void* make_instance(void* instance_class) {
		const void* ctor = api.class_get_method_from_name(instance_class, ".ctor", 1);
		if (ctor == nullptr) {
			return nullptr;
		}

		void* name = api.string_new("eac-emu");
		if (name == nullptr) {
			return nullptr;
		}

		void* object = api.object_new(instance_class);
		if (object == nullptr) {
			return nullptr;
		}

		void* args[1] = { name };
		void* exception = nullptr;
		api.runtime_invoke(ctor, object, args, &exception);
		return exception == nullptr ? object : nullptr;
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

	instance = nullptr;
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

	// MelonLoader.dll is a managed assembly, so it is looked up among the assemblies
	// already in the domain rather than as a module.
	size_t count = 0;
	const auto assemblies = api.domain_get_assemblies(domain, &count);
	if (assemblies == nullptr || count == 0) {
		failure = "domain has no assemblies";
		return false;
	}

	void* logger_class = nullptr;
	void* instance_class = nullptr;
	for (size_t i = 0; i < count; ++i) {
		const auto image = api.assembly_get_image(assemblies[i]);
		if (image == nullptr) {
			continue;
		}

		if (!is_loader_image(api.image_get_name(image))) {
			continue;
		}

		logger_class = api.class_from_name(image, "MelonLoader", "MelonLogger");

		// Nested types are addressed by their metadata name, which keeps the enclosing
		// type as a slash-separated prefix. Only "Instance" was tried before, so this
		// never resolved and every record went through the static class with no section.
		instance_class = api.class_from_name(image, "MelonLoader", "MelonLogger/Instance");
		if (instance_class == nullptr) {
			instance_class = api.class_from_name(image, "MelonLoader", "Instance");
		}
		break;
	}

	if (logger_class == nullptr) {
		failure = "MelonLoader.MelonLogger not found";
		return false;
	}

	void* klass = logger_class;
	if (instance_class != nullptr) {
		instance = make_instance(instance_class);
		if (instance != nullptr) {
			klass = instance_class;
		}
	}

	msg_method = find_method(klass, "Msg");
	warning_method = find_method(klass, "Warning");
	error_method = find_method(klass, "Error");

	if (msg_method == nullptr || warning_method == nullptr || error_method == nullptr) {
		if (instance != nullptr) {
			instance = nullptr;
			klass = logger_class;
			msg_method = find_method(klass, "Msg");
			warning_method = find_method(klass, "Warning");
			error_method = find_method(klass, "Error");
		}
	}

	if (msg_method == nullptr || warning_method == nullptr || error_method == nullptr) {
		failure = "Msg/Warning/Error signature changed";
		return false;
	}

	bound = true;
	failure = "bound";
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

	std::wstring line;
	if (instance == nullptr) {
		// Static Msg has no section, so the tag has to stay in the body.
		line += L"[eac-emu] ";
	}
	line += L"[";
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
	api.runtime_invoke(method, instance, args, &exception);

	if (exception != nullptr) {
		// The signature moved. Drop the binding; the caller retries and rebinds.
		bound = false;
		instance = nullptr;
		failure = "runtime_invoke threw";
	}
}