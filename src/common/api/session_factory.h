#pragma once

#include <cstdint>
#include <memory>

#include "request.h"
#include "response.h"
#include "session_id.h"

#include "requests/id2string_request.h"
#include "requests/login_request.h"
#include "requests/login_status_request.h"
#include "response/id2string_response.h"
#include "response/login_response.h"
#include "response/login_status_response.h"

class session_factory {
public:
	static std::shared_ptr<request> create_request(const unsigned char request_id) {
		switch (request_id) {
		case ID2STRING_REQ_ID:
			return std::make_shared<id2string_request>();
		case LOGIN_REQ_ID:
			return std::make_shared<login_request>();
		case LOGIN_STATUS_REQ_ID:
			return std::make_shared<login_status_request>();
		default:
			return nullptr;
		}
	}

	static std::shared_ptr<response> create_response(const unsigned char response_id) {
		switch (response_id) {
		case ID2STRING_RES_ID:
			return std::make_shared<id2string_response>();
		case LOGIN_RES_ID:
			return std::make_shared<login_response>();
		case LOGIN_STATUS_RES_ID:
			return std::make_shared<login_status_response>();
		default:
			return nullptr;
		}
	}
};