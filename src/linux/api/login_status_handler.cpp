#include "login_status_handler.h"

#include <chrono>
#include <memory>

#include <plog/Log.h>

#include "common/api/requests/login_status_request.h"
#include "common/api/response/login_status_response.h"
#include "common/eos/eos_login_types.h"

#include "../eos/eos_connect.h"
#include "../eos/eos_platform.h"

namespace {
	// wait_for_connection() has no bound of its own, and this runs on an HTTP worker:
	// an unbounded wait here costs a worker permanently on every poll while the client
	// is away.
	constexpr auto PLATFORM_WAIT = std::chrono::seconds(10);
}

std::shared_ptr<response> login_status_handler::handle(std::shared_ptr<request> request) {
	auto login_status = std::static_pointer_cast<login_status_request>(request);
	if (login_status == nullptr) {
		PLOGE.printf("Empty login-status request");
		auto failed = std::make_shared<login_status_response>();
		failed->status = EOS_LS_NotLoggedIn;
		return failed;
	}

	EOS_HConnect connect_interface = eos_platform::get_connect_interface();
	if (connect_interface == 0) {
		PLOGW.printf("Connect interface unavailable during login status query, waiting up to %llds for platform creation",
			static_cast<long long>(PLATFORM_WAIT.count()));

		// The result was ignored before, so a timeout still went on to re-ask and log
		// the same failure twice.
		if (eos_platform::wait_for_platform_created(PLATFORM_WAIT)) {
			connect_interface = eos_platform::get_connect_interface();
		} else {
			PLOGE.printf("Platform was still not created after waiting");
		}
	}

	auto response = std::make_shared<login_status_response>();
	if (connect_interface == 0) {
		PLOGE.printf("Connect interface is still unavailable, reporting NotLoggedIn");
		response->status = EOS_LS_NotLoggedIn;
		return response;
	}

	response->status = eos_connect::get_login_status(connect_interface, login_status->user_id);
	return response;
}