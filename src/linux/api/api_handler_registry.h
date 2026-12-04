#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

#include <plog/Log.h>

#include <common/api/request.h>
#include <common/api/response.h>
#include <common/api/session_id.h>

#include "id2string_handler.h"
#include "login_handler.h"
#include "login_status_handler.h"

class api_handler_registry {
public:
	using HandlerFuncPtr = std::shared_ptr<response> (*)(std::shared_ptr<request>);

	static inline std::unordered_map<uint8_t, HandlerFuncPtr> handlers;

	static void init() {
		handlers.reserve(4);

		handlers[ID2STRING_REQ_ID] = id2string_handler::handle;
		handlers[LOGIN_REQ_ID] = login_handler::handle;
		handlers[LOGIN_STATUS_REQ_ID] = login_status_handler::handle;

		PLOGD.printf("Collected %zu handlers", handlers.size());
	}

	static HandlerFuncPtr get_handler_by_id(const uint8_t request_id) {
		const auto found = handlers.find(request_id);
		if (found == handlers.end()) {
			PLOGE.printf("Invalid handler id specified: %d", static_cast<int>(request_id));
			return nullptr;
		}

		return found->second;
	}
};