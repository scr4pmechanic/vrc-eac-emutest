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
	// status_code is http_status, an enum; a bare int does not convert.
	int fail(HttpResponse* resp, const int status, const char* reason) {
		PLOGE.printf("Request failed: %s", reason);
		resp->status_code = static_cast<http_status>(status);
		return resp->String(nlohmann::json({ { "status", "error" } }).dump());
	}
}

void http_server::init() {
	bootstrapper::ensure_certificate();

	HttpService router;
	router.POST("/task", [](HttpRequest* req, HttpResponse* resp) {
		// A throw here kills the handler thread with nothing logged.
		nlohmann::json json;
		try {
			json = nlohmann::json::parse(req->body);
		} catch (const std::exception& e) {
			return fail(resp, 400, e.what());
		}

		if (!json.is_object() || !json.contains("id") || !json["id"].is_number()) {
			return fail(resp, 400, "missing or non-numeric id");
		}

		auto request = session_factory::create_request(static_cast<unsigned char>(json["id"].get<int>()));
		if (request == nullptr) {
			return fail(resp, 400, "invalid request id");
		}

		try {
			request->deserialize(json);
		} catch (const std::exception& e) {
			return fail(resp, 400, e.what());
		}

		const auto handler = api_handler_registry::get_handler_by_id(request->get_id());
		if (handler == nullptr) {
			return fail(resp, 400, "no handler for id");
		}

		try {
			auto response = handler(request);
			if (response == nullptr) {
				return fail(resp, 500, "handler returned nothing");
			}

			nlohmann::json output_json;
			response->serialize(output_json);
			return resp->String(output_json.dump());
		} catch (const std::exception& e) {
			return fail(resp, 500, e.what());
		}
	});

	// /task carries the VRChat auth token, so tls on means TLS or nothing here.
	bool tls = bootstrapper::tls_requested && !bootstrapper::material.cert_pem.empty();
	if (bootstrapper::tls_requested && !tls) {
		PLOGF.printf("HTTP task endpoint: no certificate is available");
	}

	// Published before the port is reachable, so the client never reads a mode this
	// listener is not serving.
	bootstrapper::publish_tls_state(bootstrapper::directory, tls);

	// One run() per attempt on a fresh server: stop() deletes the private data and leaves
	// listenfd set, so a reused object re-listens on closed descriptors.
	for (int attempt = 0; attempt < 2; ++attempt) {
		hv::HttpServer server(&router);

		const auto host = bootstrapper::bind_address;
		server.setHost(host.c_str());
		server.setThreadNum(4);

		hssl_ctx_t context = nullptr;
		if (tls) {
			context = static_cast<hssl_ctx_t>(tls::server_context(bootstrapper::material));
			if (context == nullptr) {
				PLOGF.printf("TLS context failed for HTTP, listening in plaintext");
				tls = false;
				bootstrapper::publish_tls_state(bootstrapper::directory, false);
			}
		}

		if (context != nullptr) {
			server.setSslCtx(context);
			server.https_port = port;
			PLOGI.printf("HTTP task endpoint listening with TLS on %s:%d", host.c_str(), port);
		} else {
			server.setPort(port);
		}

		const int result = server.run();
		if (result == 0 || host == "0.0.0.0") {
			return;
		}

		// A configured address can be absent at startup: a VPN interface is not up until
		// its service is.
		PLOGW.printf("HTTP bind to %s failed (%d), retrying on every interface", host.c_str(), result);
		bootstrapper::bind_address = "0.0.0.0";
	}

	PLOGE.printf("HTTP task endpoint could not bind");
}

void http_server::run(int port) {
	http_server::port = port;
	std::thread(init).detach();
}