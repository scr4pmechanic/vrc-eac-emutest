#include "packet_sender.h"

#include <chrono>
#include <thread>

#include "common/protocol/packet_codec.h"
#include "hv/wsdef.h"

namespace {
	constexpr auto SEND_RETRY_DELAY = std::chrono::milliseconds(10);
	constexpr auto IDLE_WAIT = std::chrono::milliseconds(100);
}

void packet_sender::run_loopback() {
	while (true) {
		std::vector<std::shared_ptr<packet>> pending_packets;
		{
			std::unique_lock lock(send_mutex);
			// The socket has no channel until onopen fires. EOS init calls land before
			// that, and WebSocketClient::send on a null channel silently drops, so hold
			// the queue instead of draining it.
			cv.wait_for(lock, IDLE_WAIT, [this]() {
				return !queued_packet.empty() && client.is_connected();
			});

			if (queued_packet.empty() || !client.is_connected()) {
				continue;
			}

			pending_packets.swap(queued_packet);
		}

		bool requeue = false;
		for (auto it = pending_packets.begin(); it != pending_packets.end(); ++it) {
			auto& packet = *it;
			write_stream stream = packet_codec::encode(packet);
			auto buf = stream.as_buffer();
			const int sent = client.send(static_cast<char*>(buf.data), static_cast<int>(buf.size));
			buf.free();

			// The transport died mid-flush. Put this packet and everything behind it
			// back at the head of the queue so ordering survives the reconnect.
			if (sent <= 0) {
				std::lock_guard lock(send_mutex);
				queued_packet.insert(queued_packet.begin(), it, pending_packets.end());
				requeue = true;
				break;
			}
		}

		if (requeue) {
			std::this_thread::sleep_for(SEND_RETRY_DELAY);
		}
	}
}

packet_sender::packet_sender(websocket_client& client) : client(client) {
}

void packet_sender::start() {
	std::thread([this] { run_loopback(); }).detach();
}

void packet_sender::send_packet(std::shared_ptr<packet> packet) {
	{
		std::lock_guard lock(send_mutex);
		queued_packet.push_back(std::move(packet));
	}
	cv.notify_one();
}