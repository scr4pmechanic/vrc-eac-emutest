#pragma once

#include <cstddef>
#include <cstdint>

#include "eos_api.h"

// Named, not anonymous: an unnamed namespace in a header merges with the one in
// every including translation unit, so a same-named constant in a .cpp is a
// redefinition.
namespace eos_result {
	inline constexpr EOS_EResult InvalidParameters = static_cast<EOS_EResult>(2);
	inline constexpr EOS_EResult UnexpectedError = static_cast<EOS_EResult>(0x7FFFFFFF);
}

#pragma pack(push, 8)

// Typedefs, not macros: these are the SDK's own shapes and the struct is handed to
// the real DLL.
typedef void* (EOS_CALL* EOS_AllocateMemoryFunc)(size_t SizeInBytes);
typedef void* (EOS_CALL* EOS_ReallocateMemoryFunc)(void* Pointer, size_t SizeInBytes);
typedef void (EOS_CALL* EOS_ReleaseMemoryFunc)(void* Pointer);

#define EOS_LC_ALL_CATEGORIES (0x7fffffff)

struct EOS_InitializeOptions {
	int32_t ApiVersion;
	EOS_AllocateMemoryFunc AllocateMemoryFunction;
	EOS_ReallocateMemoryFunc ReallocateMemoryFunction;
	EOS_ReleaseMemoryFunc ReleaseMemoryFunction;
	const char* ProductName;
	const char* ProductVersion;
	void* Reserved;
	void* SystemInitializeOptions;
	void* OverrideThreadAffinity;
};

enum EOS_ELogLevel {
	EOS_LOG_Off = 0,
	EOS_LOG_Fatal = 100,
	EOS_LOG_Error = 200,
	EOS_LOG_Warning = 300,
	EOS_LOG_Info = 400,
	EOS_LOG_Verbose = 500,
	EOS_LOG_VeryVerbose = 600
};

struct EOS_LogMessage {
	const char* category;
	const char* message;
	EOS_ELogLevel level;
};

EOS_DECLARE_CALLBACK(EOS_LogMessageFunc, const EOS_LogMessage*);

#pragma pack(pop)