#pragma once

#include <common/api/requests/user_id_request.h>
#include <common/api/session_id.h>

// Payload is exactly one EOS_ProductUserId named "user_id"; see user_id_request.h.
using login_status_request = user_id_request<LOGIN_STATUS_REQ_ID>;
