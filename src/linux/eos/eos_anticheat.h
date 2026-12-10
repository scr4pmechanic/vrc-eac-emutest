#pragma once

#include "common/eos/eos_anticheat_types.h"

class eos_anticheat {
public:
	static EOS_EResult begin_session(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_BeginSessionOptions const& options);

	// True while the EAC side believes a session is running. Used to skip the
	// pre-begin EndSession when one already ended the session (world switch,
	// abnormal shutdown), which otherwise always returns NotConfigured.
	static bool is_session_active();

	static EOS_EResult end_session(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_EndSessionOptions const& options);

	static EOS_NotificationId add_notify_message_to_server(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_AddNotifyMessageToServerOptions const& options, void* client_data, EOS_AntiCheatClient_OnMessageToServerCallback notification_fn);

	static EOS_EResult remove_notify_message_to_server(EOS_HAntiCheatClient handle, EOS_NotificationId id);

	static void receive_message_from_server(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_ReceiveMessageFromServerOptions const& options);

	// EndSession takes no per-call data today -- every call site built this same
	// zero-initialized-plus-ApiVersion struct by hand.
	static EOS_AntiCheatClient_EndSessionOptions make_end_session_options() {
		EOS_AntiCheatClient_EndSessionOptions options{};
		options.ApiVersion = EOS_ANTICHEATCLIENT_ENDSESSION_API_LATEST;
		return options;
	}
};