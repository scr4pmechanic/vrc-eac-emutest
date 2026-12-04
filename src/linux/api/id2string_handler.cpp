#include "id2string_handler.h"

#include <cstddef>
#include <cstdint>
#include <memory>

#include <plog/Log.h>

#include <common/api/requests/id2string_request.h>
#include <common/api/response/id2string_response.h>
#include <common/eos/eos_general_types.h>

#include "../eos/eos.h"

namespace {
	// Local name so it cannot clash with EOS_PRODUCTUSERID_MAX_LENGTH, which the SDK
	// headers may also define.
	constexpr size_t PRODUCT_USER_ID_BUFFER_SIZE = 33;
}

std::shared_ptr<response> id2string_handler::handle(std::shared_ptr<request> request) {
	auto request_id2string = std::static_pointer_cast<id2string_request>(request);
	if (request_id2string == nullptr) {
		PLOGE.printf("Empty id2string request");
		auto failed = std::make_shared<id2string_response>();
		failed->result = eos_result::UnexpectedError;
		return failed;
	}

	char buffer[PRODUCT_USER_ID_BUFFER_SIZE]{};
	int32_t buffer_length = static_cast<int32_t>(sizeof(buffer));
	const auto result = eos::product_user_id_to_string(request_id2string->user_id, buffer, &buffer_length);

	auto response = std::make_shared<id2string_response>();
	response->result = result;

	if (result != EOS_Success || buffer_length <= 0) {
		// Logged before the length is zeroed, and the length reported is the one the
		// call returned.
		PLOGE.printf("Failed to parse userId to str: %d, length=%d",
			static_cast<int>(result), buffer_length);

		// A null buffer, not an empty string: the id was never parsed, and callers key
		// off null.
		response->buffer = nullable_string();
		response->buffer_size = 0;
		return response;
	}

	PLOGD.printf("parsed userId to str: %s", buffer);
	response->buffer = nullable_string(buffer);
	response->buffer_size = buffer_length;
	return response;
}