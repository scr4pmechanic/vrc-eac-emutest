#include "eos_anticheat_impl.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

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
#include "registration_list.h"
#include "replayable_state.h"

namespace {
	// Stores the fields of the last BeginSession so a reconnect can recreate the session;
	// has_ever_begun (not the presence of a stored packet) is the gate for that, since it
	// must survive an EndSession -- a relaunch starts fresh while the Linux side still holds
	// the previous process's session.
	replayable_state<begin_session_packet> begin_session_state;
	std::atomic<bool> has_ever_begun = false;

	std::atomic<EOS_NotificationId> next_message_to_server_id = 1;

	registration_list<EOS_AntiCheatClient_OnClientIntegrityViolatedCallback> integrity_violated;

	// The SDK types are not mirrored, so options are read as raw words: a differing member
	// order leaves a length where the pointer belongs. memcpy so nothing has to be aligned.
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

	// Anything below the first 64 KiB page cannot be a mapped address.
	constexpr uintptr_t MINIMUM_POINTER = 0x10000;

	struct message_view {
		const void* data = nullptr;
		uint32_t data_length = 0;
		uint32_t out_buffer_size = 0;
		const char* layout = "";
	};

	// A length at or below the output size is what separates a real reading from a
	// misaligned one. The first shape that fits wins; an over-long length is still kept so
	// the caller can report LimitExceeded.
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

		// The fallback keeps its own view: overwriting `view` per candidate used to leave
		// the caller with the last shape tried rather than the first plausible one.
		message_view fallback{};
		bool has_fallback = false;

		for (const auto& candidate : SHAPES) {
			const auto pointer = pointer_at(options, candidate.data);
			const auto out = word_at(options, candidate.out);
			if (pointer < MINIMUM_POINTER || out == 0) {
				continue;
			}

			const message_view candidate_view{
				reinterpret_cast<const void*>(pointer),
				word_at(options, candidate.length),
				out,
				candidate.name
			};

			if (candidate_view.data_length <= out) {
				view = candidate_view;
				return true;
			}

			if (!has_fallback) {
				fallback = candidate_view;
				has_fallback = true;
			}
		}

		if (has_fallback) {
			view = fallback;
			return true;
		}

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

	// Protect and Unprotect are identical passthroughs; the label only feeds the log.
	EOS_EResult copy_message(const void* options, void* out_buffer, unsigned int* out_bytes_written, const char* label) {
		if (out_buffer == nullptr || out_bytes_written == nullptr) {
			return eos_result::InvalidParameters;
		}

		message_view view;
		if (!read_message_options(options, view) || view.data == nullptr) {
			return eos_result::InvalidParameters;
		}
		report_layout(view);

		// A short buffer is LimitExceeded, not a parameter error: the caller retries at the
		// size GetProtectMessageOutputLength reported.
		if (view.data_length > view.out_buffer_size) {
			PLOGW.printf("%s buffer too small: %u > %u", label, view.data_length, view.out_buffer_size);
			return eos_result::LimitExceeded;
		}

		if (view.data_length > 0) {
			std::memcpy(out_buffer, view.data, view.data_length);
		}
		*out_bytes_written = view.data_length;
		PLOGV.printf("%s passthrough: %u byte(s)", label, view.data_length);
		return EOS_Success;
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
	return integrity_violated.add("AddNotifyClientIntegrityViolated", client_data, notification_fn);
}

EOS_DECLARE_FUNC(void)
DummyEOS_AntiCheatClient_RemoveNotifyClientIntegrityViolated(EOS_HAntiCheatClient, const EOS_NotificationId id) {
	integrity_violated.remove("RemoveNotifyClientIntegrityViolated", id);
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

	begin_session_state.remember(*packet);
	has_ever_begun.store(true);

	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_EndSession(EOS_HAntiCheatClient, const EOS_AntiCheatClient_EndSessionOptions*) {
	PLOGI.printf("Ending session");
	auto packet = std::make_shared<end_session_packet>();
	packet->options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
	send(packet);

	return EOS_Success;
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_ReceiveMessageFromServer(EOS_HAntiCheatClient, const EOS_AntiCheatClient_ReceiveMessageFromServerOptions* options) {
	if (options == nullptr || options->Data == nullptr) {
		PLOGE.printf("ReceiveMessageFromServer called without data");
		return eos_result::InvalidParameters;
	}

	const auto* bytes = static_cast<const char*>(options->Data);

	auto packet = std::make_shared<receive_message_packet>();
	packet->api_version = options->ApiVersion;
	packet->base64_message = nullable_string(
		base64::encode_into<std::string>(bytes, bytes + options->DataLengthBytes));
	packet->data_length_bytes = options->DataLengthBytes;
	send(packet);

	return EOS_Success;
}

// As a void stub this returned leftover EAX, so a healthy session read as unverifiable.
// Nothing feeds a violation in yet, so the honest answer is always "none".
EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_PollStatus(EOS_HAntiCheatClient, const void*, int* out_violation_type, char* out_message) {
	if (out_violation_type != nullptr) {
		*out_violation_type = 0;
	}
	if (out_message != nullptr) {
		out_message[0] = '\0';
	}
	return eos_result::NotFound;
}

// Status 1 is EOS_ACSR_Required, the answer VRChat needs.
EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_GetSystemRequirementStatus(EOS_HAntiCheatClient, const void*, int* out_status) {
	if (out_status != nullptr) {
		*out_status = 1;
	}
	PLOGV.printf("GetSystemRequirementStatus -> Required");
	return EOS_Success;
}

EOS_DECLARE_FUNC(void)
DummyEOS_AntiCheatClient_RemoveNotifyMessageToServer(EOS_HAntiCheatClient, const EOS_NotificationId id) {
	PLOGD.printf("RemoveNotifyMessageToServer: id=%llu", static_cast<unsigned long long>(id));
	client_packet_handler::remove_notify_message_to_server(id);
}

EOS_DECLARE_FUNC(unsigned int)
DummyEOS_AntiCheatClient_GetProtectMessageOutputLength(EOS_HAntiCheatClient, const void* options) {
	// The export takes only (handle, options). The length sits after ApiVersion: at 4 in
	// the documented order, at 8 when the pointer comes first.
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
	return copy_message(options, out_buffer, out_bytes_written, "ProtectMessage");
}

EOS_DECLARE_FUNC(EOS_EResult)
DummyEOS_AntiCheatClient_UnprotectMessage(EOS_HAntiCheatClient, const void* options, void* out_buffer, unsigned int* out_bytes_written) {
	return copy_message(options, out_buffer, out_bytes_written, "UnprotectMessage");
}

void anticheat_session_lost_on_disconnect() {
	if (has_ever_begun.load()) {
		PLOGD.printf("Transport dropped under a live AntiCheat session, awaiting the server's verdict");
	}
}

bool anticheat_session_ever_begun() {
	return has_ever_begun.load();
}

void recreate_anticheat_session() {
	// has_ever_begun, not the presence of a stored packet, is the gate: it survives
	// EndSession on purpose (see the field comment), and BeginSession always stores a
	// packet in the same call that sets it, so if it's true a stored packet exists.
	if (!has_ever_begun.load()) {
		return;
	}
	auto stored = begin_session_state.snapshot();
	if (!stored.has_value()) {
		return;
	}

	if (emulator_client::get_instance() == nullptr) {
		return;
	}

	PLOGW.printf("Recreating AntiCheat session...");

	// End first: the backend dropped the socket with us, so both halves are stale and a
	// bare Begin would leave them disagreeing about whether anything is running.
	auto end_packet = std::make_shared<end_session_packet>();
	end_packet->options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
	send(end_packet);

	client_packet_handler::replay_notify_message_to_server_bindings();

	send(std::make_shared<begin_session_packet>(*stored));
}