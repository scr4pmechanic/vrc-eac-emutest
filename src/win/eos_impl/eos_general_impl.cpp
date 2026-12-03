#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <intrin.h>

#include <future>
#include <mutex>

#include "../emulator_client.h"
#include "../emulator_initializer.h"
#include "common/api/requests/id2string_request.h"
#include "common/api/response/id2string_response.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_general_types.h"
#include "common/protocol/packets/initialize_eos_packet.h"

namespace {
	std::mutex initialize_state_mutex;
	bool has_initialize_state = false;
	int32_t last_initialize_api_version = 0;
	nullable_string last_product_name;
	nullable_string last_product_version;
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
	auto status = emulator_initializer::init();
	if (status == EmulatorStauts::REQUIRED_CLOSE) {
		system("pause");
		exit(1);
	}

	auto packet = std::make_shared<initialize_eos_packet>();
	packet->api_version = options->ApiVersion;
	packet->product_name = nullable_string(options->ProductName);
	packet->product_version = nullable_string(options->ProductVersion);

	emulator_client::get_instance()->send_packet(packet);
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
DummyEOS_Platform_GetNetworkStatus(EOS_HPlatform handle) {
	return EOS_NS_Online;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Platform_SetApplicationStatus(EOS_HPlatform handle, int newStatus) {
	PLOG_INFO.printf("EOS_Platform_SetApplicationStatus called: newStatus=%d", newStatus);
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Platform_SetNetworkStatus(EOS_HPlatform handle, EOS_ENetworkStatus newStatus) {
	PLOG_INFO.printf("EOS_Platform_SetNetworkStatus called: newStatus=%d", newStatus);
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Logging_SetCallback(void* callback) {
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_Logging_SetLogLevel(int category, int level) {
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_ProductUserId_ToString(EOS_ProductUserId account_id, char* out_buffer, int32_t* in_out_buffer_length) {
	auto request = std::make_shared<id2string_request>();
	request->user_id = account_id;

	auto response = emulator_client::get_instance()->send_request<id2string_response>(request);
	auto buffer = response->buffer;
	auto buffer_size = response->buffer_size;
	if (buffer != nullptr) {
		ZeroMemory(out_buffer, *in_out_buffer_length);
		memcpy(out_buffer, buffer.c_str(), buffer_size + 1);
	}
	*in_out_buffer_length = buffer_size;
	PLOGI.printf("Writing: ProductUserId=%s len=%d", buffer.c_str(), buffer_size);

	return response->result;
}

EOS_DECLARE_FUNC(bool)
DummyEOS_EResult_IsOperationComplete(EOS_EResult result) {
	return true;
}