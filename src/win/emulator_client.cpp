#include "emulator_client.h"

#include <format>
#include <memory>

#include <plog/Log.h>

#include "common/api/session_factory.h"
#include "handler/handlers/client_packet_handler.h"
#include "handler/packet_handler.h"
#include "hv/requests.h"
#include "sock/packet_sender.h"

emulator_client::emulator_client(std::string address, int http_port) : address(std::move(address)), http_port(http_port), client() {
	instance = this;
}

void emulator_client::connect(int tcp_port) {
	sender = std::make_shared<packet_sender>(client);
	sender->start();
	std::shared_ptr<packet_handler> handler = std::make_shared<client_packet_handler>(sender);
	client.set_packet_handler(handler);

	client.run(address, tcp_port);
}

void emulator_client::send_packet(std::shared_ptr<packet> packet) {
	// An EOS call before EOS_Initialize has no transport yet.
	if (sender == nullptr) {
		PLOGW.printf("Packet dropped, transport not started: name=%s", packet->get_name().c_str());
		return;
	}
	sender->send_packet(std::move(packet));
}

emulator_client* emulator_client::get_instance() {
	return instance;
}

std::shared_ptr<response> emulator_client::_request(std::shared_ptr<request> const& request) {
	nlohmann::json serialized;
	request->serialize(serialized);

	auto res = requests::post(std::format("http://{}:{}/task", address, http_port).c_str(), serialized.dump());
	if (res == nullptr) {
		PLOGE.printf("[HTTP] The request did not complete");
		return nullptr;
	}
	if (res->status_code != 200) {
		PLOGE.printf("[HTTP] The server has returned an error: %d", res->status_code);
		return nullptr;
	}

	nlohmann::json json;
	try {
		json = nlohmann::json::parse(res->body);
	} catch (const std::exception& error) {
		PLOGE.printf("[HTTP] Response is not valid JSON: %s", error.what());
		return nullptr;
	}

	if (!json.is_object() || !json.contains("id")) {
		PLOGE.printf("[HTTP] Response has no id");
		return nullptr;
	}

	// The full body is only interesting while tracing a specific call.
	PLOGD.printf("[HTTP] Response received: %s", json.dump().c_str());

	const auto response_id = json["id"].get<int>();
	auto response = session_factory::create_response(static_cast<unsigned char>(response_id));
	if (response == nullptr) {
		PLOGF.printf("Invalid request id: %d", response_id);
		return nullptr;
	}

	response->deserialize(json);
	return response;
}