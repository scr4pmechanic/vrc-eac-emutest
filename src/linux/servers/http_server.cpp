#include "http_server.h"

#include <thread>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <common/api/session_factory.h>
#include <common/tls/self_signed_cert.h>
#include <hv/HttpServer.h>
#include <hv/hssl.h>
#include <json.hpp>
#include <plog/Log.h>

#include "../api/api_handler_registry.h"
#include "../bootstrapper.h"

namespace {
	// The listener keeps a pointer to this for its whole life, so it cannot be on init()'s
	// stack.
	hssl_ctx_opt_t ssl_options{};

	int bad_request(HttpResponse* resp, const char* reason) {
		PLOGE.printf("Bad request: %s", reason);
		// status_code is http_status, an enum; a bare 400 does not convert.
		resp->status_code = static_cast<http_status>(400);
		return resp->String(nlohmann::json({ { "status", "error" } }).dump());
	}
}

void http_server::init() {
	// Generates the certificate the first time either listener comes up. Slow, but this
	// is its own thread, not the loader lock.
	bootstrapper::ensure_certificate(bootstrapper::directory);

	HttpService router;
	router.POST("/task", [](HttpRequest* req, HttpResponse* resp) {
		// Every one of these can throw, and a throw here kills the request handler
		// thread with nothing logged. A malformed body must not take the worker out.
		nlohmann::json json;
		try {
			json = nlohmann::json::parse(req->body);
		} catch (const std::exception& e) {
			return bad_request(resp, e.what());
		}

		if (!json.is_object() || !json.contains("id") || !json["id"].is_number()) {
			return bad_request(resp, "missing or non-numeric id");
		}

		const auto request_id = static_cast<unsigned char>(json["id"].get<int>());
		auto request = session_factory::create_request(request_id);
		if (request == nullptr) {
			return bad_request(resp, "invalid request id");
		}

		try {
			request->deserialize(json);
		} catch (const std::exception& e) {
			return bad_request(resp, e.what());
		}

		const auto handler = api_handler_registry::get_handler_by_id(request->get_id());
		if (handler == nullptr) {
			return bad_request(resp, "no handler for id");
		}

		try {
			auto response = handler(request);
			if (response == nullptr) {
				resp->status_code = static_cast<http_status>(500);
				return resp->String(nlohmann::json({ { "status", "error" } }).dump());
			}

			nlohmann::json output_json;
			response->serialize(output_json);
			return resp->String(output_json.dump());
		} catch (const std::exception& e) {
			PLOGE.printf("Handler threw: %s", e.what());
			resp->status_code = static_cast<http_status>(500);
			return resp->String(nlohmann::json({ { "status", "error" } }).dump());
		}
	});

	hv::HttpServer server(&router);

	// /task carries the VRChat auth token, so this endpoint matters more than the
	// anticheat socket does. TLS is attempted whenever a certificate exists; only a
	// failed context falls back to plaintext.
	bool tls = false;
#if WITH_OPENSSL
	if (!bootstrapper::cert_file.empty() && !bootstrapper::key_file.empty()) {
		ssl_options.endpoint = HSSL_SERVER;
		ssl_options.crt_file = bootstrapper::cert_file.c_str();
		ssl_options.key_file = bootstrapper::key_file.c_str();
		ssl_options.verify_peer = 0;

		if (server.newSslCtx(&ssl_options) == 0) {
			server.https_port = port;
			tls = true;
			PLOGI.printf("HTTP task endpoint listening with TLS on %s:%d",
				bootstrapper::bind_address.c_str(), port);
		} else {
			PLOGW.printf("TLS context failed for HTTP, falling back to plaintext");
		}
	}
#else
	PLOGW.printf("Built without OpenSSL, the HTTP task endpoint runs in plaintext");
#endif

	// Published after the context decision and before the port is reachable. The
	// websocket listener publishes the same value, and the client waits for whichever
	// listener answers first.
	bootstrapper::publish_tls_state(bootstrapper::directory, tls);

	// Without this the listener binds 0.0.0.0 and the token is readable from the network.
	server.setHost(bootstrapper::bind_address.c_str());
	if (!tls) {
		server.setPort(port);
	}
	server.setThreadNum(4);

	const auto host = bootstrapper::bind_address;
	const int result = server.run();

	if (result != 0 && host != "0.0.0.0") {
		PLOGW.printf("HTTP bind to %s failed (%d), retrying on every interface", host.c_str(), result);
		bootstrapper::bind_address = "0.0.0.0";
		server.setHost("0.0.0.0");
		server.run();
	}
	
	server.setThreadNum(4);
	server.run();
}

void http_server::run(int port) {
	http_server::port = port;
	std::thread(init).detach();
}