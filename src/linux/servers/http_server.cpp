#include "http_server.h"

#include <string>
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

	// ssl_options holds bare pointers. cert_file/key_file are reassigned by the generator,
	// so the option pointers get their own storage that is only written before use.
	std::string ssl_cert;
	std::string ssl_key;

	int bad_request(HttpResponse* resp, const char* reason) {
		PLOGE.printf("Bad request: %s", reason);
		// status_code is http_status, an enum; a bare 400 does not convert.
		resp->status_code = static_cast<http_status>(400);
		return resp->String(nlohmann::json({ { "status", "error" } }).dump());
	}
}

void http_server::init() {
	// Blocks until the pair is ready. A second caller waits here instead of returning on
	// a latch that is set before the keygen has finished.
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

	// /task carries the VRChat auth token, so this endpoint matters more than the
	// anticheat socket does. tls on means TLS or nothing.
	bool tls = false;
	if (bootstrapper::tls_requested && !bootstrapper::cert_file.empty()
		&& !bootstrapper::key_file.empty()) {
		ssl_cert = bootstrapper::cert_file;
		ssl_key = bootstrapper::key_file;

		ssl_options.endpoint = HSSL_SERVER;
		ssl_options.crt_file = ssl_cert.c_str();
		ssl_options.key_file = ssl_key.c_str();
		ssl_options.verify_peer = 0;
		tls = true;
	}

	if (bootstrapper::tls_requested && !tls) {
		PLOGF.printf("HTTP task endpoint: no certificate is available");
	}

	bootstrapper::publish_tls_state(bootstrapper::directory, tls);

	// One run() per attempt on a freshly constructed server. Reusing the object across
	// run() calls re-listens on closed descriptors: stop() deletes the private data and
	// leaves listenfd set, which is what crashed on the second and third call.
	for (int attempt = 0; attempt < 2; ++attempt) {
		hv::HttpServer server(&router);

		// Without this the listener binds 0.0.0.0 and the token is readable from the
		// network.
		const auto host = bootstrapper::bind_address;
		server.setHost(host.c_str());
		server.setThreadNum(4);

		if (tls) {
			if (server.newSslCtx(&ssl_options) == 0) {
				server.https_port = port;
				PLOGI.printf("HTTP task endpoint listening with TLS on %s:%d", host.c_str(), port);
			} else {
				PLOGF.printf("TLS context failed for HTTP, listening in plaintext");
				tls = false;
				bootstrapper::publish_tls_state(bootstrapper::directory, false);
			}
		}
		if (!tls) {
			server.setPort(port);
		}

		const int result = server.run();
		if (result == 0 || host == "0.0.0.0") {
			return;
		}

		// A configured address can be absent at startup: a VPN or Tailscale interface is
		// not up until its service is. Retry once on every interface, on a new server.
		PLOGW.printf("HTTP bind to %s failed (%d), retrying on every interface", host.c_str(), result);
		bootstrapper::bind_address = "0.0.0.0";
	}

	PLOGE.printf("HTTP task endpoint could not bind");
}

void http_server::run(int port) {
	http_server::port = port;
	std::thread(init).detach();
}