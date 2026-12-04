#include "eos.h"

#include <plog/Log.h>

#include "common/eos/eos_api.h"
#include "eos_utils.h"

// Reconnecting replays EOS_Initialize against a live SDK. That returns this, which
// is a normal condition rather than a failure.
constexpr int EOS_ALREADY_INITIALIZED = 15;

namespace {
	bool initialized = false;
}

bool eos::is_eos_initialized() {
	return initialized;
}

void eos::initialize(EOS_InitializeOptions const& options) {
	using EOS_Initialize = EOS_EResult(EOS_CALL*)(EOS_InitializeOptions const*);
	static auto eos_initialize = reinterpret_cast<EOS_Initialize>(eos_utils::get_eos_proc_addr("EOS_Initialize"));
	if (!eos_initialize) {
		PLOGF.printf("Could not resolve EOS_Initialize");
		return;
	}

	const auto status_code = eos_initialize(&options);
	if (status_code == EOS_ALREADY_INITIALIZED) {
		PLOGD.printf("EOS already initialized, reusing the existing instance");
		initialized = true;
		return;
	}
	if (status_code != EOS_Success) {
		PLOGE.printf("Failed to initialize eos: %d", status_code);
		return;
	}
	PLOGI.printf("EOS has been initialized successfully: productName=%s", options.ProductName);
	initialized = true;
}

void eos::set_logging_callback(EOS_LogMessageFunc callback) {
	using EOS_Logging_SetCallback = EOS_EResult(EOS_CALL*)(EOS_LogMessageFunc);
	static auto eos_logging_set_callback = reinterpret_cast<EOS_Logging_SetCallback>(
		eos_utils::get_eos_proc_addr("EOS_Logging_SetCallback"));
	if (!eos_logging_set_callback) {
		PLOGF.printf("Could not resolve EOS_Logging_SetCallback");
		return;
	}

	const auto status_code = eos_logging_set_callback(callback);
	if (status_code != EOS_Success) {
		PLOGE.printf("Failed to set logging callback: %d", status_code);
		return;
	}
	PLOGD.printf("Logging callback has been set successfully");
}

void eos::set_log_level(int category, EOS_ELogLevel level) {
	using EOS_Logging_SetLogLevel = EOS_EResult(EOS_CALL*)(int, EOS_ELogLevel);
	static auto eos_logging_set_log_level = reinterpret_cast<EOS_Logging_SetLogLevel>(
		eos_utils::get_eos_proc_addr("EOS_Logging_SetLogLevel"));
	if (!eos_logging_set_log_level) {
		PLOGF.printf("Could not resolve EOS_Logging_SetLogLevel");
		return;
	}

	const auto status_code = eos_logging_set_log_level(category, level);
	if (status_code != EOS_Success) {
		PLOGE.printf("Failed to set log level: %d", status_code);
		return;
	}
	PLOGD.printf("Log level has been set successfully: category=%d, level=%d", category, level);
}

EOS_EResult eos::product_user_id_to_string(EOS_ProductUserId user_id, char* out_buffer, int32_t* in_out_buffer_length) {
	using EOS_ProductUserId_ToString = EOS_EResult(EOS_CALL*)(EOS_ProductUserId, char*, int32_t*);
	static auto eos_product_user_id_to_string = reinterpret_cast<EOS_ProductUserId_ToString>(
		eos_utils::get_eos_proc_addr("EOS_ProductUserId_ToString"));
	if (!eos_product_user_id_to_string) {
		PLOGF.printf("Could not resolve EOS_ProductUserId_ToString");
		return static_cast<EOS_EResult>(0x7FFFFFFF);
	}

	return eos_product_user_id_to_string(user_id, out_buffer, in_out_buffer_length);
}