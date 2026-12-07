#include "eos_anticheat.h"

#include <plog/Log.h>

#include "eos_utils.h"
#include "linux/handlers/notification/notify_message_to_server_handler.h"

namespace {
	// eos_general_types.h only carries the result codes this project uses.
	// 0x7FFFFFFF is EOS_UnexpectedError in the SDK header.
	constexpr EOS_EResult RESULT_UNEXPECTED_ERROR = static_cast<EOS_EResult>(0x7FFFFFFF);

	// begin/end only ever run on the bootstrapper tick thread, so a plain bool is
	// enough here.
	bool session_active = false;
}

bool eos_anticheat::is_session_active() {
	return session_active;
}

EOS_EResult eos_anticheat::begin_session(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_BeginSessionOptions const& options) {
	using EOS_AntiCheatClient_BeginSession = EOS_EResult(EOS_CALL*)(EOS_HAntiCheatClient, const EOS_AntiCheatClient_BeginSessionOptions*);
	static auto eos_anticheat_client_begin_session = reinterpret_cast<EOS_AntiCheatClient_BeginSession>(
		eos_utils::get_eos_proc_addr("EOS_AntiCheatClient_BeginSession"));
	if (!eos_anticheat_client_begin_session) {
		PLOGF.printf("Could not resolve EOS_AntiCheatClient_BeginSession");
		return RESULT_UNEXPECTED_ERROR;
	}

	if (handle == 0) {
		PLOGF.printf("EOS_AntiCheatClient_BeginSession called without an interface");
		return RESULT_UNEXPECTED_ERROR;
	}

	// UnityMain is hooked, so the game never reaches its own
	// AddNotifyMessageToServer call; EOS still refuses to start a session without
	// the outbound transport, so bind it here before asking. Idempotent in the
	// handler, so the world-switch recovery path can run this repeatedly.
	anticheat_notification::ensure_message_to_server_bound(handle, EOS_ANTICHEATCLIENT_ADDNOTIFYMESSAGETOSERVER_API_LATEST);

	const auto result = eos_anticheat_client_begin_session(handle, &options);
	if (result == EOS_Success) {
		session_active = true;
	}

	return result;
}

EOS_EResult eos_anticheat::end_session(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_EndSessionOptions const& options) {
	using EOS_AntiCheatClient_EndSession = EOS_EResult(EOS_CALL*)(EOS_HAntiCheatClient, const EOS_AntiCheatClient_EndSessionOptions*);
	static auto eos_anticheat_client_end_session = reinterpret_cast<EOS_AntiCheatClient_EndSession>(
		eos_utils::get_eos_proc_addr("EOS_AntiCheatClient_EndSession"));
	if (!eos_anticheat_client_end_session) {
		PLOGF.printf("Could not resolve EOS_AntiCheatClient_EndSession");
		return RESULT_UNEXPECTED_ERROR;
	}

	if (handle == 0) {
		PLOGF.printf("EOS_AntiCheatClient_EndSession called without an interface");
		return RESULT_UNEXPECTED_ERROR;
	}

	// EndSession does not unregister notifications, so the binding has to be removed
	// explicitly or it accumulates one registration per world switch. This also
	// re-arms the bind for the next BeginSession.
	anticheat_notification::clear_message_to_server_bound();

	const auto result = eos_anticheat_client_end_session(handle, &options);

	// Cleared unconditionally: the intent of EndSession is "no session", and leaving
	// the flag set on NotConfigured made the pre-begin guard fire on every world switch.
	session_active = false;

	return result;
}

EOS_NotificationId eos_anticheat::add_notify_message_to_server(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_AddNotifyMessageToServerOptions const& options, void* client_data, EOS_AntiCheatClient_OnMessageToServerCallback notification_fn) {
	using EOS_AntiCheatClient_AddNotifyMessageToServer = EOS_NotificationId(EOS_CALL*)(EOS_HAntiCheatClient, const EOS_AntiCheatClient_AddNotifyMessageToServerOptions*, void*, EOS_AntiCheatClient_OnMessageToServerCallback);
	static auto eos_anticheat_client_add_notify_message_to_server = reinterpret_cast<EOS_AntiCheatClient_AddNotifyMessageToServer>(
		eos_utils::get_eos_proc_addr("EOS_AntiCheatClient_AddNotifyMessageToServer"));
	if (!eos_anticheat_client_add_notify_message_to_server) {
		PLOGF.printf("Could not resolve EOS_AntiCheatClient_AddNotifyMessageToServer");
		return 0;
	}

	return eos_anticheat_client_add_notify_message_to_server(handle, &options, client_data, notification_fn);
}

EOS_EResult eos_anticheat::remove_notify_message_to_server(EOS_HAntiCheatClient handle, EOS_NotificationId id) {
	using EOS_AntiCheatClient_RemoveNotifyMessageToServer = EOS_EResult(EOS_CALL*)(EOS_HAntiCheatClient, EOS_NotificationId);
	static auto eos_anticheat_client_remove_notify_message_to_server = reinterpret_cast<EOS_AntiCheatClient_RemoveNotifyMessageToServer>(
		eos_utils::get_eos_proc_addr("EOS_AntiCheatClient_RemoveNotifyMessageToServer"));
	if (!eos_anticheat_client_remove_notify_message_to_server) {
		PLOGF.printf("Could not resolve EOS_AntiCheatClient_RemoveNotifyMessageToServer");
		// Was returning 0, which reads as EOS_Success from a call that never ran.
		return RESULT_UNEXPECTED_ERROR;
	}

	return eos_anticheat_client_remove_notify_message_to_server(handle, id);
}

void eos_anticheat::receive_message_from_server(EOS_HAntiCheatClient handle, EOS_AntiCheatClient_ReceiveMessageFromServerOptions const& options) {
	using EOS_AntiCheatClient_ReceiveMessageFromServer = void(EOS_CALL*)(EOS_HAntiCheatClient, const EOS_AntiCheatClient_ReceiveMessageFromServerOptions*);
	static auto eos_anticheat_client_receive_message_from_server = reinterpret_cast<EOS_AntiCheatClient_ReceiveMessageFromServer>(
		eos_utils::get_eos_proc_addr("EOS_AntiCheatClient_ReceiveMessageFromServer"));
	if (!eos_anticheat_client_receive_message_from_server) {
		PLOGF.printf("Could not resolve EOS_AntiCheatClient_ReceiveMessageFromServer");
		return;
	}

	if (handle == 0) {
		PLOGF.printf("EOS_AntiCheatClient_ReceiveMessageFromServer called without an interface");
		return;
	}

	// A payload with no length reaches the base64 encoder as an empty range, and a
	// null Data reaches it as a null pointer.
	if (options.Data == nullptr || options.DataLengthBytes == 0) {
		PLOGD.printf("ReceiveMessageFromServer carried no payload");
	}

	eos_anticheat_client_receive_message_from_server(handle, &options);
}