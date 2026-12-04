#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>

#include <plog/Log.h>

#include "../emulator_client.h"
#include "../emulator_initializer.h"
#include "common/api/requests/id2string_request.h"
#include "common/api/response/id2string_response.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_general_types.h"
#include "common/protocol/packets/initialize_eos_packet.h"
#include "common/utils.h"

// Windows.h defines min() and max() as macros, which turn std::min( into std::(
// and fail to parse. Undefining them is cheaper than parenthesising every use.
#undef min
#undef max

namespace {
	std::mutex initialize_state_mutex;
	bool has_initialize_state = false;
	int32_t last_initialize_api_version = 0;
	nullable_string last_product_name;
	nullable_string last_product_version;

	// EOS_LimitExceeded in the SDK header; eos_general_types.h only carries the codes
	// this project uses elsewhere.
	constexpr EOS_EResult RESULT_LIMIT_EXCEEDED = static_cast<EOS_EResult>(22);

	// The incomplete shapes, likewise absent from the local header. Everything the
	// emulator answers synchronously is terminal; only these two mean "ask again".
	constexpr EOS_EResult RESULT_ALREADY_PENDING = static_cast<EOS_EResult>(16);
	constexpr EOS_EResult RESULT_OPERATION_PENDING = static_cast<EOS_EResult>(100);

	// Held on a fatal startup error. The console is the fast path; a loader-hosted
	// launch has none, so the wait has to be timed.
	constexpr unsigned int ACKNOWLEDGE_SECONDS = 25;
}

// Every unimplemented export lands here. Naming the caller is the only way to know
// which one the game actually wanted, since the export itself is anonymous.
EOS_DECLARE_FUNC(void)
dummy_func() {
	const auto return_address = reinterpret_cast<uintptr_t>(_ReturnAddress());

	HMODULE module = nullptr;
	GetModuleHandleExA(
		GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCSTR>(return_address),
		&module);

	// A call through a JIT or a detached page resolves to no module. Only compute the
	// offset when there is a base to subtract, otherwise the difference underflows.
	char module_path[MAX_PATH]{};
	uintptr_t module_offset = 0;
	if (module != nullptr) {
		GetModuleFileNameA(module, module_path, MAX_PATH);
		module_offset = return_address - reinterpret_cast<uintptr_t>(module);
	}

	PLOGW.printf("Unimplemented export called from %s+0x%llx",
		module != nullptr ? module_path : "<unknown>",
		static_cast<unsigned long long>(module_offset));
}

void replay_eos_initialize_if_needed() {
	int32_t api_version = 0;
	nullable_string product_name;
	nullable_string product_version;
	{
		std::lock_guard lock(initialize_state_mutex);
		if (!has_initialize_state) {
			return;
		}

		api_version = last_initialize_api_version;
		product_name = last_product_name;
		product_version = last_product_version;
	}

	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		return;
	}

	// Replayed on every connect. Re-initializing an already initialized SDK returns
	// EOS_AlreadyInitialized, which eos::initialize logs and ignores, so this is safe
	// and it covers the case where the first packet died with the previous transport.
	auto packet = std::make_shared<initialize_eos_packet>();
	packet->api_version = api_version;
	packet->product_name = product_name;
	packet->product_version = product_version;
	client->send_packet(packet);
	PLOGI.printf("Replayed EOS_Initialize state");
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Initialize(EOS_InitializeOptions* options) {
	if (options == nullptr) {
		PLOGE.printf("EOS_Initialize called without options");
		return eos_result::InvalidParameters;
	}

	auto status = emulator_initializer::init();
	if (status == EmulatorStauts::REQUIRED_CLOSE) {
		// Not DllMain, so the loader lock is not held here.
		utils::wait_for_acknowledge(ACKNOWLEDGE_SECONDS);
		exit(1);
	}

	// The game reaches here long after MelonLoader has loaded its plugins, so this is
	// where the log bridge gets its guaranteed retry.
	utils::bind_log_bridge();

	auto packet = std::make_shared<initialize_eos_packet>();
	packet->api_version = options->ApiVersion;
	packet->product_name = nullable_string(options->ProductName);
	packet->product_version = nullable_string(options->ProductVersion);

	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		PLOGF.printf("EOS_Initialize called before the emulator client was created");
		return eos_result::UnexpectedError;
	}
	client->send_packet(packet);

	{
		std::lock_guard lock(initialize_state_mutex);
		has_initialize_state = true;
		last_initialize_api_version = packet->api_version;
		last_product_name = packet->product_name;
		last_product_version = packet->product_version;
	}
	PLOGI.printf("EOS_Initialize handled");

	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_ENetworkStatus)
DummyEOS_Platform_GetNetworkStatus(EOS_HPlatform) {
	return EOS_NS_Online;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Platform_SetApplicationStatus(EOS_HPlatform, int newStatus) {
	PLOG_INFO.printf("EOS_Platform_SetApplicationStatus called: newStatus=%d", newStatus);
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Platform_SetNetworkStatus(EOS_HPlatform, EOS_ENetworkStatus newStatus) {
	PLOG_INFO.printf("EOS_Platform_SetNetworkStatus called: newStatus=%d", static_cast<int>(newStatus));
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Logging_SetCallback(void*) {
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Logging_SetLogLevel(int, int) {
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_ProductUserId_ToString(EOS_ProductUserId account_id, char* out_buffer, int32_t* in_out_buffer_length) {
	if (out_buffer == nullptr || in_out_buffer_length == nullptr) {
		PLOGE.printf("EOS_ProductUserId_ToString called without an output buffer");
		return eos_result::InvalidParameters;
	}

	const int32_t capacity_signed = *in_out_buffer_length;
	if (capacity_signed <= 0) {
		PLOGE.printf("EOS_ProductUserId_ToString called with zero capacity");
		return eos_result::InvalidParameters;
	}
	const auto capacity = static_cast<size_t>(capacity_signed);

	auto* client = emulator_client::get_instance();
	if (client == nullptr) {
		PLOGF.printf("EOS_ProductUserId_ToString called before EOS_Initialize");
		*in_out_buffer_length = 0;
		return eos_result::UnexpectedError;
	}

	auto request = std::make_shared<id2string_request>();
	request->user_id = account_id;

	auto response = client->send_request<id2string_response>(request);
	if (response == nullptr) {
		PLOGE.printf("ProductUserId to string request did not complete");
		*in_out_buffer_length = 0;
		return eos_result::UnexpectedError;
	}

	// A null buffer means the id could not be parsed; that is not an empty id.
	if (response->result != EOS_Success || response->buffer == nullptr) {
		*in_out_buffer_length = 0;
		return response->result;
	}

	// The length field is in/out and, per the SDK contract, always carries the size the
	// caller needs including the terminator - so a too-small buffer can be retried at
	// the right size instead of guessed at. Never write past capacity, and only
	// terminate when there is room for the terminator.
	const size_t needed = response->buffer.length();
	const size_t required = needed + 1;

	*in_out_buffer_length = static_cast<int32_t>(required);

	if (capacity < required) {
		const size_t writable = capacity - 1;
		memcpy(out_buffer, response->buffer.c_str(), writable);
		out_buffer[writable] = '\0';
		PLOGW.printf("ProductUserId string truncated: %zu of %zu bytes (needs %zu)", writable, needed, required);
		return RESULT_LIMIT_EXCEEDED;
	}

	memcpy(out_buffer, response->buffer.c_str(), needed);
	out_buffer[needed] = '\0';
	PLOGI.printf("Writing: ProductUserId=%s len=%zu", out_buffer, required);

	return response->result;
}

EOS_DECLARE_FUNC(bool)
DummyEOS_EResult_IsOperationComplete(const EOS_EResult result) {
	// Used to answer true for everything, which reported a still-pending call as done.
	// The emulator answers synchronously, so the pending family is the whole exception.
	return result != RESULT_ALREADY_PENDING && result != RESULT_OPERATION_PENDING;
}