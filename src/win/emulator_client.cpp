#include "emulator_client.h"

#include <cstring>
#include <format>
#include <memory>

#include <plog/Log.h>

#include "common/api/session_factory.h"
#include "handler/handlers/client_packet_handler.h"
#include "handler/packet_handler.h"
#include "hv/requests.h"
#include "sock/packet_sender.h"

emulator_client::emulator_client(std::string address, int http_port, std::string secret, std::string ca_file)
	: address(std::move(address)), http_port(http_port),
	  shared_secret(std::move(secret)), ca_file(std::move(ca_file)), client() {
	instance = this;
}

void emulator_client::connect(int tcp_port) {
	sender = std::make_shared<packet_sender>(client);
	sender->start();
	std::shared_ptr<packet_handler> handler = std::make_shared<client_packet_handler>(sender);
	client.set_packet_handler(handler);

	if (tls_available()) {
		// Verified against the certificate the server generated for itself, which is what
		// makes an impostor on the port fail instead of silently succeeding.
		//
		// withTLS() copies the options onto the client and forces the client endpoint.
		// hssl_ctx_init() on its own only builds a context that nothing references, which
		// left libhv on its default context - no CA, verification on - so every wss://
		// connect failed against the self-signed certificate.
		ssl_options.endpoint = HSSL_CLIENT;
		ssl_options.ca_file = ca_file.c_str();
		ssl_options.verify_peer = 1;
		client.getWebsocketClient().withTLS(&ssl_options);
	}

	client.run(address, tcp_port, tls_available());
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

	// use_tls() follows the transport, so a plaintext fallback also moves the task
	// endpoint with it.
	const std::string url = std::format("{}://{}:{}/task", use_tls() ? "https" : "http", address, http_port);
	auto res = requests::post(url.c_str(), serialized.dump());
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