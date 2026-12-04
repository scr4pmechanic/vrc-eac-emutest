#include "notify_message_to_server_handler.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <plog/Log.h>

#include "base64.hpp"
#include "common/eos/eos_anticheat_types.h"
#include "common/protocol/packets/notify_message_to_server_packet.h"

#include "../../eos/eos_anticheat.h"
#include "../../eos/eos_platform.h"
#include "../../servers/websocket_server.h"

namespace anticheat_notification {
	namespace {
		// Guards everything below. Never held across an EOS call: the SDK can invoke
		// the message callback synchronously from inside one, and that callback takes
		// this same lock.
		std::mutex state_mutex;

		// Atomic because the receive path reads it without the lock while
		// clear_message_to_server_bound() stores 0 from the tick thread.
		std::atomic<EOS_HAntiCheatClient> current_handle = 0;
		EOS_NotificationId message_to_server_notification_id = 0;
		EOS_AntiCheatClient_AddNotifyMessageToServerOptions bind_options{};

		// Two bind packets are replayed per reconnect and begin_session also binds, so
		// this has to be idempotent here rather than at either call site. Otherwise each
		// reconnect stacks another subscription and every server message arrives N times.
		bool message_to_server_bound = false;

		// Single-flight so two threads cannot both pass the bound check and double bind.
		bool binding_in_progress = false;

		// Restarting a session is not atomic with the game's own BeginSession: the game
		// begins on the client and its EAC module starts emitting its opening burst
		// immediately, while the server is still in EndSession -> BeginSession and has no
		// interface. Anything arriving in that window used to be dropped, and losing the
		// opening challenge killed the chain for the rest of the run. Hold it instead and
		// replay it as soon as the transport is armed again.
		struct held_message {
			bool outbound;
			int api_version;
			std::string bytes;
		};

		std::mutex held_mutex;
		std::deque<held_message> held;

		// Only a restart window is expected to use this. The opening burst is the thing
		// worth keeping and it is large, so the cap has to clear it; 256 truncated the
		// burst itself and the challenge then never validated.
		constexpr size_t MAX_HELD = 1024;

		void hold(bool outbound, int api_version, std::string bytes) {
			std::lock_guard lock(held_mutex);
			if (held.size() >= MAX_HELD) {
				held.pop_front();
				PLOGV.printf("Held queue full, dropping the oldest message");
			}
			held.push_back({outbound, api_version, std::move(bytes)});
		}

		void deliver_outbound(EOS_HAntiCheatClient handle, int api_version, std::string& bytes) {
			auto packet = std::make_shared<notify_message_to_server_packet>();
			packet->options.ApiVersion = api_version;
			packet->base64_message_data = nullable_string(base64::encode_into<std::string>(bytes.data(), bytes.data() + bytes.size()));
			packet->message_data_size = static_cast<int>(bytes.size());
			websocket_server::send_packet(packet);
		}

		void deliver_inbound(EOS_HAntiCheatClient handle, int api_version, std::string& bytes) {
			EOS_AntiCheatClient_ReceiveMessageFromServerOptions options{};
			options.ApiVersion = api_version;
			options.Data = bytes.data();
			options.DataLengthBytes = bytes.size();
			eos_anticheat::receive_message_from_server(handle, options);
		}

		// Replays the held traffic against the new session. Order is preserved because a
		// challenge sequence only validates whole.
		void flush_held() {
			std::deque<held_message> batch;
			{
				std::lock_guard lock(held_mutex);
				batch.swap(held);
			}

			if (batch.empty()) {
				return;
			}

			const auto handle = current_handle.load();
			if (handle == 0) {
				// The bind was torn down again between the decision and here.
				std::lock_guard lock(held_mutex);
				held.insert(held.begin(), batch.begin(), batch.end());
				return;
			}

			for (auto& message : batch) {
				if (message.outbound) {
					deliver_outbound(handle, message.api_version, message.bytes);
				} else {
					deliver_inbound(handle, message.api_version, message.bytes);
				}
			}

			PLOGD.printf("Replayed %d held AntiCheat message(s) into the new session",
				static_cast<int>(batch.size()));
		}
	}

	EOS_DECLARE_FUNC(void) on_message_to_server(const EOS_AntiCheatClient_OnMessageToServerCallbackInfo* data) {
		if (data == nullptr || data->MessageData == nullptr) {
			PLOGW.printf("Empty message-to-server callback");
			return;
		}

		int api_version;
		{
			std::lock_guard lock(state_mutex);
			api_version = bind_options.ApiVersion;
		}

		const auto* bytes = static_cast<const char*>(data->MessageData);
		std::string payload(bytes, bytes + data->MessageDataSizeBytes);

		const auto handle = current_handle.load();
		if (handle == 0) {
			hold(true, api_version, std::move(payload));
			return;
		}

		deliver_outbound(handle, api_version, payload);
	}

	void ensure_message_to_server_bound(EOS_HAntiCheatClient handle, int api_version) {
		EOS_HAntiCheatClient target = 0;
		{
			std::lock_guard lock(state_mutex);

			if (message_to_server_bound || binding_in_progress) {
				return;
			}

			if (handle != 0) {
				current_handle.store(handle);
			}

			// A replay can land before begin_session supplies an interface, and it always
			// does on reconnect. That is the normal order, not a problem, so this is verbose.
			target = current_handle.load();
			if (target == 0) {
				PLOGV.printf("Cannot bind AddNotifyMessageToServer yet, no interface");
				return;
			}

			bind_options.ApiVersion = api_version;
			binding_in_progress = true;
		}

		const auto notification_id = eos_anticheat::add_notify_message_to_server(
			target, bind_options, nullptr, &on_message_to_server);

		{
			std::lock_guard lock(state_mutex);
			binding_in_progress = false;

			if (notification_id == 0) {
				PLOGE.printf("Failed to bind AddNotifyMessageToServer");
				return;
			}

			message_to_server_notification_id = notification_id;
			message_to_server_bound = true;
		}

		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer bound");

		// The transport is armed, so anything held during the restart window can go now.
		// This used to live only in rebind(), which begin_session does not call, so a
		// session that got its binding from begin_session stranded the held burst.
		flush_held();
	}

	void rebind(int api_version) {
		// The transport drop clears current_handle, and the replay packets that arrive
		// before anything re-supplies one carry nothing to identify the interface. Resolve
		// it here so the replay actually re-arms the transport instead of being dropped on
		// a zero handle, which is what left a reconnect with no outbound path at all.
		auto handle = eos_platform::get_anticheat_client_interface();
		if (handle == 0) {
			handle = current_handle.load();
		}

		if (handle == 0) {
			PLOGV.printf("Rebind requested with no interface available yet");
			return;
		}

		ensure_message_to_server_bound(handle, api_version);
		flush_held();
	}

	void clear_message_to_server_bound() {
		EOS_HAntiCheatClient handle;
		EOS_NotificationId notification_id;
		{
			std::lock_guard lock(state_mutex);
			if (!message_to_server_bound) {
				// Drop the interface anyway; it is only meaningful while a session is live.
				current_handle.store(0);
				return;
			}

			handle = current_handle.load();
			notification_id = message_to_server_notification_id;

			message_to_server_notification_id = 0;
			message_to_server_bound = false;
			// Holding it lets a late message target the session that just ended.
			current_handle.store(0);
		}

		eos_anticheat::remove_notify_message_to_server(handle, notification_id);
		PLOGD.printf("AntiCheatClient_AddNotifyMessageToServer unbound");
	}
}

void notify_message_to_server_handler::handle(std::shared_ptr<packet> packet) {
	auto notify_message = std::static_pointer_cast<notify_message_to_server_packet>(packet);
	if (notify_message == nullptr) {
		PLOGE.printf("Null notify-message packet");
		return;
	}

	if (notify_message->require_bind) {
		anticheat_notification::rebind(notify_message->options.ApiVersion);
		return;
	}

	auto decoded = base64::decode_into<std::vector<char>>(notify_message->base64_message_data.c_str());
	std::string payload(decoded.begin(), decoded.end());

	const auto handle = anticheat_notification::current_handle.load();
	if (handle == 0) {
		// Between the game's BeginSession and the restart finishing. Held, not dropped.
		anticheat_notification::hold(false, notify_message->options.ApiVersion, std::move(payload));
		PLOGV.printf("Held client message, no AntiCheat session yet");
		return;
	}

	EOS_AntiCheatClient_ReceiveMessageFromServerOptions options{};
	options.ApiVersion = notify_message->options.ApiVersion;
	options.Data = payload.data();
	options.DataLengthBytes = payload.size();
	eos_anticheat::receive_message_from_server(handle, options);
}