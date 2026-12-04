#include "eos_anticheat_impl.h"

#include <atomic>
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
	// so a drop still queues a recreate in that state; otherwise the client replays
	// nothing and the server keeps a session nobody re-handshook for.
	std::atomic<bool> has_ever_begun = false;

	// Only a session that was actually started needs replacing. Set on a drop, consumed
	// by the reconnect path so a world switch, which reconnects nothing, does not.
	std::atomic<bool> session_needs_recreate = false;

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

	notify_message_to_server_callback callback{};
	callback.options = *options;
	callback.client_data = client_data;
	callback.notification_fn = notification_fn;
	client_packet_handler::add_notify_message_to_server(callback);

	// Ask the Linux side to arm the outbound transport for this registration.
	auto packet = std::make_shared<notify_message_to_server_packet>();
	packet->require_bind = true;
	packet->options.ApiVersion = options->ApiVersion;
	send(packet);

	const auto id = next_message_to_server_id.fetch_add(1);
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
	// The game asked for a session itself, so a pending recreate is redundant.
	session_needs_recreate.store(false);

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
	session_needs_recreate.store(false);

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

// The SDK types for these are not mirrored here, so the out-parameters are taken as
// opaque pointers or ints; all of them are ABI-identical to the real declarations.
EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_GetSystemRequirementStatus(EOS_HAntiCheatClient, const void*) {
	PLOGV.printf("GetSystemRequirementStatus -> Required");
	// EOS_ACSR_Required. As a stub this returned whatever was in EAX, and 0 is
	// NotSupported, which reads as "anticheat unavailable".
	return static_cast<EOS_EResult>(1);
}

EOS_DECLARE_FUNC(void)
DummyEOS_AntiCheatClient_RemoveNotifyMessageToServer(EOS_HAntiCheatClient, EOS_NotificationId id) {
	PLOGD.printf("RemoveNotifyMessageToServer: id=%llu", static_cast<unsigned long long>(id));
	client_packet_handler::remove_notify_message_to_server();
}

EOS_DECLARE_FUNC(unsigned int)
DummyEOS_AntiCheatClient_GetProtectMessageOutputLength(EOS_HAntiCheatClient, const void* options) {
	// The export takes only (handle, options); the old third parameter was read out of a
	// register that does not carry it, so the fallback length was junk. options is
	// EOS_AntiCheatClient_GetProtectMessageOutputLengthOptions
	// { ApiVersion, DataLengthBytes } - the length is the second field.
	struct length_options { int api_version; unsigned int data_length_bytes; };
	const auto* typed = static_cast<const length_options*>(options);
	const unsigned int length = typed != nullptr ? typed->data_length_bytes : 0;
	PLOGV.printf("GetProtectMessageOutputLength -> %u", length);
	return length;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_ProtectMessage(EOS_HAntiCheatClient, const void* options, void* out_buffer, unsigned int* out_bytes_written) {
	// options is EOS_AntiCheatClient_ProtectMessageOptions
	// { ApiVersion, Data, DataLengthBytes, OutBufferSizeBytes }.
	struct protect_options { int api_version; const void* data; unsigned int data_length_bytes; unsigned int out_buffer_size_bytes; };
	const auto* typed = static_cast<const protect_options*>(options);
	if (typed == nullptr || typed->data == nullptr || out_buffer == nullptr || out_bytes_written == nullptr) {
		return eos_result::InvalidParameters;
	}

	// A short output buffer is EOS_LimitExceeded, not a parameter error: the caller is
	// expected to retry at the size GetProtectMessageOutputLength reported.
	if (typed->data_length_bytes > typed->out_buffer_size_bytes) {
		PLOGW.printf("ProtectMessage buffer too small: %u > %u",
			typed->data_length_bytes, typed->out_buffer_size_bytes);
		return RESULT_LIMIT_EXCEEDED;
	}

	// Passthrough: the protection layer is not emulated, so the payload is copied
	// verbatim and the written length matches the input.
	std::memcpy(out_buffer, typed->data, typed->data_length_bytes);
	*out_bytes_written = typed->data_length_bytes;
	PLOGV.printf("ProtectMessage passthrough: %u byte(s)", typed->data_length_bytes);
	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_UnprotectMessage(EOS_HAntiCheatClient, const void* options, void* out_buffer, unsigned int* out_bytes_written) {
	// options is EOS_AntiCheatClient_UnprotectMessageOptions
	// { ApiVersion, Data, DataLengthBytes, OutBufferSizeBytes }.
	struct unprotect_options { int api_version; const void* data; unsigned int data_length_bytes; unsigned int out_buffer_size_bytes; };
	const auto* typed = static_cast<const unprotect_options*>(options);
	if (typed == nullptr || typed->data == nullptr || out_buffer == nullptr || out_bytes_written == nullptr) {
		return eos_result::InvalidParameters;
	}

	if (typed->data_length_bytes > typed->out_buffer_size_bytes) {
		PLOGW.printf("UnprotectMessage buffer too small: %u > %u",
			typed->data_length_bytes, typed->out_buffer_size_bytes);
		return RESULT_LIMIT_EXCEEDED;
	}

	std::memcpy(out_buffer, typed->data, typed->data_length_bytes);
	*out_bytes_written = typed->data_length_bytes;
	PLOGV.printf("UnprotectMessage passthrough: %u byte(s)", typed->data_length_bytes);
	return EOS_Success;
}

void anticheat_session_lost_on_disconnect() {
	// Gate on ever_begun, not has_active_session. A relaunch starts with no active
	// session while the server is still holding the one the last process left, and
	// that is exactly the case that has to be replaced.
	if (!has_ever_begun.load()) {
		return;
	}

	session_needs_recreate.store(true);
	PLOGD.printf("Transport dropped under a live AntiCheat session, recreate queued");
}

void recreate_anticheat_session_if_needed() {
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

	// Consume the flag. A world switch reconnects nothing, so the game's own
	// BeginSession is the only thing that should run there.
	if (!session_needs_recreate.exchange(false)) {
		return;
	}

	PLOGW.printf("Recreating AntiCheat session after a transport drop...");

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