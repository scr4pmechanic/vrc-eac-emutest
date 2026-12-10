#pragma once

#include <common/tls/self_signed_cert.h>
#include <hv/hssl.h>
#include <plog/Log.h>

#include "../bootstrapper.h"

// websocket_server::run_server and http_server::init each bind a listener with the same
// "build a TLS context for bootstrapper::material, fall back to plaintext if that fails"
// step, but the two retry loops around it differ in real ways (a shared_ptr<WebSocketServer>
// kept past this call vs. a stack-local HttpServer, a stopping flag only the websocket
// listener has, a serving_tls output flag only it sets) that make one shared loop more
// confusing than useful. This header factors out just the context-build step both share.
namespace servers {
	// Builds a server-side TLS context from bootstrapper::material, logging and returning
	// nullptr (caller falls back to plaintext) if that fails. `label` is appended to the log
	// line as-is, e.g. "" for the websocket listener or " for HTTP" for the task endpoint.
	inline hssl_ctx_t try_build_server_context(const char* label) {
		auto* context = static_cast<hssl_ctx_t>(tls::server_context(bootstrapper::material));
		if (context == nullptr) {
			PLOGF.printf("TLS context failed%s, listening in plaintext", label);
		}
		return context;
	}
}
