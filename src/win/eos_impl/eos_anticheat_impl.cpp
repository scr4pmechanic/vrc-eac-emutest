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
	std::mutex session_state_mutex;
	bool has_active_session = false;
	int32_t last_begin_api_version = 0;
	EOS_ProductUserId last_begin_user_id = 0;
	EOS_EAntiCheatClientMode last_begin_mode = 0;

	// The game drives EndSession/BeginSession itself on a world switch, so recreating
	// on every connect duplicates that. Only a session that was alive when the
	// transport dropped needs one.
	std::atomic<bool> session_needs_recreate = false;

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

	PLOGD.printf("AddNotifyMessageToServer registered");
	return 1;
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

void anticheat_session_lost_on_disconnect() {
	{
		std::lock_guard lock(session_state_mutex);
		if (!has_active_session) {
			return;
		}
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
		if (!has_active_session) {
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

	// The socket dropped, so the SDK-side session is already gone and sending
	// EndSession here only yields "No session is active". Rebind and begin directly;
	// begin_session_handler's EndSession->BeginSession recovery covers the case where
	// the SDK still holds a live session.
	client_packet_handler::replay_notify_message_to_server_bindings();

	auto begin_packet = std::make_shared<begin_session_packet>();
	begin_packet->api_version = api_version;
	begin_packet->user_id = user_id;
	begin_packet->mode = mode;
	send(begin_packet);
}