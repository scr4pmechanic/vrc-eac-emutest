#pragma once

#include "common/eos/eos_api.h"

void notify_auth_expiration(EOS_ProductUserId local_user_id);

void notify_login_status_changed(EOS_ELoginStatus previous_status, EOS_ELoginStatus current_status, EOS_ProductUserId local_user_id);