#pragma once

#include <memory>

#include <plog/Log.h>

#include <common/api/request.h>
#include <common/api/response.h>
#include <common/api/session_id.h>

#include "../dispatch_table.h"
#include "id2string_handler.h"
#include "login_handler.h"
#include "login_status_handler.h"

class api_handler_registry : public id_dispatch_table<std::shared_ptr<response> (*)(std::shared_ptr<request>)> {
public:
	static void init() {
		handlers.reserve(4);

		handlers[ID2STRING_REQ_ID] = id2string_handler::handle;
		handlers[LOGIN_REQ_ID] = login_handler::handle;
		handlers[LOGIN_STATUS_REQ_ID] = login_status_handler::handle;

		PLOGD.printf("Collected %zu handlers", handlers.size());
	}
};
