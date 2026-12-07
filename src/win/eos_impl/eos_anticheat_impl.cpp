#include "eos_anticheat_impl.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/eos/eos_anticheat_notify_types.h"
#include "common/eos/eos_anticheat_types.h"
#include "common/eos/eos_api.h"
#include "common/eos/eos_general_types.h"
#include "common/protocol/packets/begin_session_packet.h"
#include "common/protocol/packets/end_session_packet.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"
#include "common/protocol/packets/receive_message_packet.h"

#include "../emulator_client.h"
#include "../handler/handlers/client_packet_handler.h"

namespace {
	// eos_general_types.h only carries the result codes this project uses. EOS_NotFound
	// is the documented "no violation" answer from PollStatus; EOS_LimitExceeded is the
	// documented answer when an output buffer is too small.
	constexpr EOS_EResult RESULT_NOT_FOUND = 12;
	constexpr EOS_EResult RESULT_LIMIT_EXCEEDED = static_cast<EOS_EResult>(22);

	std::mutex session_state_mutex;
	bool has_active_session = false;
	int32_t last_begin_api_version = 0;
	EOS_ProductUserId last_begin_user_id = 0;
	EOS_EAntiCheatClientMode last_begin_mode = 0;

	// Separate from has_active_session on purpose. has_active_session only describes the
	// current process, and a relaunch starts with it false while the Linux side is still
	// holding the session the previous process left behind. ever_begun survives EndSession
	// so a drop still has parameters to replay.
	std::atomic<bool> has_ever_begun = false;

	// AddNotifyMessageToServer used to answer a hardcoded 1 for every registration, so
	// two live registrations shared an id and a removal could not be told apart.
	std::atomic<EOS_NotificationId> next_message_to_server_id = 1;

	struct integrity_violation_registration {
		EOS_NotificationId id;
		void* client_data;
		EOS_AntiCheatClient_OnClientIntegrityViolatedCallback notification_fn;
	};

	std::mutex integrity_mutex;
	std::vector<integrity_violation_registration> integrity_registrations;
	std::atomic<EOS_NotificationId> next_integrity_id = 1;

	// ProtectMessage and UnprotectMessage take { ApiVersion, Data, DataLengthBytes,
	// OutBufferSizeBytes }. The SDK types are not mirrored here, so the offsets are read
	// as raw words rather than declared as a struct: a member order that differs by build
	// leaves a length where the pointer belongs, and that read faulted at an address of a
	// few hundred. memcpy is used so no offset has to be aligned or asserted.
	uint32_t word_at(const void* base, const size_t offset) {
		uint32_t value = 0;
		std::memcpy(&value, static_cast<const char*>(base) + offset, sizeof(value));
		return value;
	}

	uintptr_t pointer_at(const void* base, const size_t offset) {
		uintptr_t value = 0;
		std::memcpy(&value, static_cast<const char*>(base) + offset, sizeof(value));
		return value;
	}

	// Anything below the first 64 KiB page cannot be a mapped address on either the
	// Windows or the Wine side.
	constexpr uintptr_t MINIMUM_POINTER = 0x10000;

	struct message_view {
		const void* data = nullptr;
		uint32_t data_length = 0;
		uint32_t out_buffer_size = 0;
		const char* layout = "";
	};

	// Every shape keeps DataLengthBytes at or below OutBufferSizeBytes, which is what
	// separates a real reading from a misaligned one. The first shape is the documented
	// order; the others only win when the pointer at its offset is not pointer-shaped.
	bool read_message_options(const void* options, message_view& view) {
		if (options == nullptr) {
			return false;
		}

		struct shape {
			size_t data;
			size_t length;
			size_t out;
			const char* name;
		};
		static constexpr shape SHAPES[] = {
			{ 8, 16, 20, "data@8 len@16 out@20" },
			{ 8, 4, 16, "data@8 len@4 out@16" },
			{ 16, 8, 20, "data@16 len@8 out@20" },
		};

		// A plausible pointer plus a sane length wins outright. A plausible pointer with
		// an over-long length is still kept, so the caller can report LimitExceeded
		// instead of silently reinterpreting the struct.
		const shape* fallback = nullptr;
		for (const auto& candidate : SHAPES) {
			const auto pointer = pointer_at(options, candidate.data);
			if (pointer < MINIMUM_POINTER) {
				continue;
			}

			const auto length = word_at(options, candidate.length);
			const auto out = word_at(options, candidate.out);

			if (out == 0) {
				continue;
			}

			if (length <= out) {
				view.data = reinterpret_cast<const void*>(pointer);
				view.data_length = length;
				view.out_buffer_size = out;
				view.layout = candidate.name;
				return true;
			}

			if (fallback == nullptr) {
				fallback = &candidate;
				view.data = reinterpret_cast<const void*>(pointer);
				view.data_length = length;
				view.out_buffer_size = out;
				view.layout = candidate.name;
			}
		}

		if (fallback != nullptr) {
			return true;
		}

		// No word is pointer-shaped. Print all of them so the real layout can be read off
		// the log instead of guessed at again.
		PLOGW.printf("Message options match no known shape: w4=0x%08x w8=0x%08x w16=0x%08x w20=0x%08x",
			word_at(options, 4), word_at(options, 8), word_at(options, 16), word_at(options, 20));
		return false;
	}

	// One line per launch, and only when the shape is not the documented one.
	void report_layout(const message_view& view) {
		static std::atomic<bool> reported = false;
		if (std::strcmp(view.layout, "data@8 len@16 out@20") == 0 || reported.exchange(true)) {
			return;
		}
		PLOGW.printf("Message options use the %s layout; make it the only one", view.layout);
	}

	void send(const std::shared_ptr<packet>& packet) {
		if (auto* instance = emulator_client::get_instance()) {
			instance->send_packet(packet);
		}
	}
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_AntiCheatClient_AddNotifyMessageToServer(EOS_HAntiCheatClient, const EOS_AntiCheatClient_AddNotifyMessageToServerOptions* options, void* client_data, const EOS_AntiCheatClient_OnMessageToServerCallback notification_fn) {
	if (options == nullptr || notification_fn == nullptr) {
		PLOGE.printf("AddNotifyMessageToServer called without options or callback");
		return 0;
	}

	const auto id = next_message_to_server_id.fetch_add(1);

	notify_message_to_server_callback callback{};
	callback.id = id;
	callback.options = *options;
	callback.client_data = client_data;
	callback.notification_fn = notification_fn;
	client_packet_handler::add_notify_message_to_server(callback);

	// Ask the Linux side to arm the outbound transport for this registration.
	auto packet = std::make_shared<notify_message_to_server_packet>();
	packet->require_bind = true;
	packet->options.ApiVersion = options->ApiVersion;
	send(packet);

	PLOGD.printf("AddNotifyMessageToServer registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(EOS_NotificationId)
DummyEOS_AntiCheatClient_AddNotifyClientIntegrityViolated(EOS_HAntiCheatClient, const EOS_AntiCheatClient_AddNotifyClientIntegrityViolatedOptions*, void* client_data, const EOS_AntiCheatClient_OnClientIntegrityViolatedCallback notification_fn) {
	if (notification_fn == nullptr) {
		PLOGE.printf("AddNotifyClientIntegrityViolated called without a callback");
		return 0;
	}

	const auto id = next_integrity_id.fetch_add(1);
	{
		std::lock_guard lock(integrity_mutex);
		integrity_registrations.push_back({id, client_data, notification_fn});
	}

	PLOGD.printf("AddNotifyClientIntegrityViolated registered: id=%llu", static_cast<unsigned long long>(id));
	return id;
}

EOS_DECLARE_FUNC(void)
DummyEOS_AntiCheatClient_RemoveNotifyClientIntegrityViolated(EOS_HAntiCheatClient, EOS_NotificationId id) {
	std::lock_guard lock(integrity_mutex);
	for (auto it = integrity_registrations.begin(); it != integrity_registrations.end(); ++it) {
		if (it->id == id) {
			integrity_registrations.erase(it);
			return;
		}
	}
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_BeginSession(EOS_HAntiCheatClient, const EOS_AntiCheatClient_BeginSessionOptions* options) {
	if (options == nullptr) {
		PLOGE.printf("BeginSession called without options");
		return eos_result::InvalidParameters;
	}

	PLOGI.printf("Beginning session with mode: %d", options->Mode);
	auto packet = std::make_shared<begin_session_packet>();
	packet->api_version = options->ApiVersion;
	packet->user_id = options->LocalUserId;
	packet->mode = options->Mode;
	send(packet);

	{
		std::lock_guard lock(session_state_mutex);
		has_active_session = true;
		last_begin_api_version = options->ApiVersion;
		last_begin_user_id = options->LocalUserId;
		last_begin_mode = options->Mode;
	}
	has_ever_begun.store(true);

	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_EndSession(EOS_HAntiCheatClient, const EOS_AntiCheatClient_EndSessionOptions*) {
	PLOGI.printf("Ending session");
	auto packet = std::make_shared<end_session_packet>();
	packet->options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
	send(packet);

	{
		std::lock_guard lock(session_state_mutex);
		has_active_session = false;
	}

	// has_ever_begun stays set: if the transport drops between this EndSession and the
	// game's next BeginSession, the reconnect still has parameters to replay.
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_ReceiveMessageFromServer(EOS_HAntiCheatClient, const EOS_AntiCheatClient_ReceiveMessageFromServerOptions* options) {
	if (options == nullptr || options->Data == nullptr) {
		PLOGE.printf("ReceiveMessageFromServer called without data");
		return eos_result::InvalidParameters;
	}

	const auto* bytes = static_cast<const char*>(options->Data);
	const auto message_base64 = base64::encode_into<std::string>(bytes, bytes + options->DataLengthBytes);

	auto packet = std::make_shared<receive_message_packet>();
	packet->api_version = options->ApiVersion;
	packet->base64_message = nullable_string(message_base64);
	packet->data_length_bytes = options->DataLengthBytes;
	send(packet);

	return EOS_Success;
}

// PollStatus is how the game asks whether a violation has been recorded: EOS_Success
// when one has, EOS_NotFound otherwise. As a void stub it returned whatever was left in
// EAX, so the answer was effectively random and a healthy session was reported as
// "anticheat integrity could not be verified". Nothing feeds a violation in here yet,
// so the honest answer is always "none".
//
// The SDK types are not mirrored in this project, so the enum out-parameter is an int
// (identical ABI) and the options struct stays opaque.
EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_PollStatus(EOS_HAntiCheatClient, const void*, int* out_violation_type, char* out_message) {
	if (out_violation_type != nullptr) {
		*out_violation_type = 0;
	}
	if (out_message != nullptr) {
		out_message[0] = '\0';
	}
	return RESULT_NOT_FOUND;
}

// The real export is (handle, options, EOS_EAntiCheatClientSystemRequirementStatus*
// out_status) and returns EOS_EResult. This was declared with only two parameters and
// returned the status as the return code, so the out-parameter was never written and the
// game read uninitialized stack - which is how a healthy client got reported as
// NotSupported. Status 1 is EOS_ACSR_Required, the answer VRChat needs.
EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_GetSystemRequirementStatus(EOS_HAntiCheatClient, const void*, int* out_status) {
	if (out_status != nullptr) {
		*out_status = 1;
	}
	PLOGV.printf("GetSystemRequirementStatus -> Required");
	return EOS_Success;
}

EOS_DECLARE_FUNC(void)
DummyEOS_AntiCheatClient_RemoveNotifyMessageToServer(EOS_HAntiCheatClient, EOS_NotificationId id) {
	PLOGD.printf("RemoveNotifyMessageToServer: id=%llu", static_cast<unsigned long long>(id));
	// This used to ignore the id and clear every registration, so a single removal killed
	// all server-to-client routing.
	client_packet_handler::remove_notify_message_to_server(id);
}

EOS_DECLARE_FUNC(unsigned int)
DummyEOS_AntiCheatClient_GetProtectMessageOutputLength(EOS_HAntiCheatClient, const void* options) {
	// The export takes only (handle, options); the old third parameter was read out of a
	// register that does not carry it, so the fallback length was junk. The length is the
	// field after ApiVersion - at 4 in the documented order, at 8 when the pointer comes
	// first.
	if (options == nullptr) {
		return 0;
	}

	constexpr uint32_t MAXIMUM_MESSAGE = 16u * 1024 * 1024;

	unsigned int length = word_at(options, 4);
	if (length == 0 || length > MAXIMUM_MESSAGE) {
		const auto alternative = word_at(options, 8);
		if (alternative != 0 && alternative <= MAXIMUM_MESSAGE) {
			length = alternative;
		}
	}

	PLOGV.printf("GetProtectMessageOutputLength -> %u", length);
	return length;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_ProtectMessage(EOS_HAntiCheatClient, const void* options, void* out_buffer, unsigned int* out_bytes_written) {
	if (out_buffer == nullptr || out_bytes_written == nullptr) {
		return eos_result::InvalidParameters;
	}

	message_view view;
	if (!read_message_options(options, view) || view.data == nullptr) {
		return eos_result::InvalidParameters;
	}
	report_layout(view);

	// A short output buffer is EOS_LimitExceeded, not a parameter error: the caller is
	// expected to retry at the size GetProtectMessageOutputLength reported.
	if (view.data_length > view.out_buffer_size) {
		PLOGW.printf("ProtectMessage buffer too small: %u > %u", view.data_length, view.out_buffer_size);
		return RESULT_LIMIT_EXCEEDED;
	}

	// Passthrough: the protection layer is not emulated, so the payload is copied
	// verbatim and the written length matches the input.
	if (view.data_length > 0) {
		std::memcpy(out_buffer, view.data, view.data_length);
	}
	*out_bytes_written = view.data_length;
	PLOGV.printf("ProtectMessage passthrough: %u byte(s)", view.data_length);
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_UnprotectMessage(EOS_HAntiCheatClient, const void* options, void* out_buffer, unsigned int* out_bytes_written) {
	if (out_buffer == nullptr || out_bytes_written == nullptr) {
		return eos_result::InvalidParameters;
	}

	message_view view;
	if (!read_message_options(options, view) || view.data == nullptr) {
		return eos_result::InvalidParameters;
	}
	report_layout(view);

	if (view.data_length > view.out_buffer_size) {
		PLOGW.printf("UnprotectMessage buffer too small: %u > %u", view.data_length, view.out_buffer_size);
		return RESULT_LIMIT_EXCEEDED;
	}

	if (view.data_length > 0) {
		std::memcpy(out_buffer, view.data, view.data_length);
	}
	*out_bytes_written = view.data_length;
	PLOGV.printf("UnprotectMessage passthrough: %u byte(s)", view.data_length);
	return EOS_Success;
}

void anticheat_session_lost_on_disconnect() {
	if (!has_ever_begun.load()) {
		return;
	}

	PLOGD.printf("Transport dropped under a live AntiCheat session, awaiting the server's verdict");
}

bool anticheat_session_ever_begun() {
	return has_ever_begun.load();
}

void recreate_anticheat_session() {
	int32_t api_version;
	EOS_ProductUserId user_id;
	EOS_EAntiCheatClientMode mode;
	{
		std::lock_guard lock(session_state_mutex);
		if (!has_ever_begun.load()) {
			return;
		}
		api_version = last_begin_api_version;
		user_id = last_begin_user_id;
		mode = last_begin_mode;
	}

	if (emulator_client::get_instance() == nullptr) {
		return;
	}

	PLOGW.printf("Recreating AntiCheat session...");

	// End first. The EAC backend dropped the socket with us, so both halves are stale;
	// a bare BeginSession would leave the remote session and the local bookkeeping
	// disagreeing about whether anything is running. The Linux side restarts on the
	// begin regardless, and this keeps the two ends in step when the begin is delayed.
	auto end_packet = std::make_shared<end_session_packet>();
	end_packet->options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
	send(end_packet);

	client_packet_handler::replay_notify_message_to_server_bindings();

	auto begin_packet = std::make_shared<begin_session_packet>();
	begin_packet->api_version = api_version;
	begin_packet->user_id = user_id;
	begin_packet->mode = mode;
	send(begin_packet);
}