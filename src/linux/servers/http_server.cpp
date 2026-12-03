#include "http_server.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <common/api/session_factory.h>
#include <hv/HttpServer.h>

#include <json.hpp>
#include <thread>

#include "../api/api_handler_registry.h"

namespace {
	int bad_request(HttpResponse* resp, const char* reason) {
		PLOGE.printf("Bad request: %s", reason);
		// status_code is http_status, an enum; a bare 400 does not convert.
		resp->status_code = static_cast<http_status>(400);
		return resp->String(nlohmann::json({{"status", "error"}}).dump());
	}
}

void http_server::init() {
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

		if (!json.is_object() || !json.contains("id")) {
			return bad_request(resp, "missing id");
		}

		auto request = session_factory::create_request(json["id"]);
		if (request == nullptr) {
			return bad_request(resp, "invalid request id");
		}

		try {
			request->deserialize(json);
		} catch (const std::exception& e) {
			return bad_request(resp, e.what());
		}

		auto handler = api_handler_registry::get_handler_by_id(request->get_id());
		if (handler == nullptr) {
			return bad_request(resp, "no handler for id");
		}

		try {
			auto response = handler(request);

			nlohmann::json output_json;
			response->serialize(output_json);
			return resp->String(output_json.dump());
		} catch (const std::exception& e) {
			PLOGE.printf("Handler threw: %s", e.what());
			resp->status_code = static_cast<http_status>(500);
			return resp->String(nlohmann::json({{"status", "error"}}).dump());
		}
	});

	hv::HttpServer server(&router);
	server.setPort(port);
	server.setThreadNum(4);
	server.run();
}

void http_server::run(int port) {
	http_server::port = port;
	std::thread(init).detach();
}