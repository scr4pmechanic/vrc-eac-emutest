#include "eos_connect.h"

#include <plog/Log.h>

#include "common/eos/eos_general_types.h"
#include "common/eos/eos_login_types.h"
#include "eos_utils.h"

EOS_EResult eos_connect::login(EOS_HConnect hConnect, EOS_Connect_LoginOptions const& options, void* data, const EOS_Connect_OnLoginCallback callback) {
	using EOS_Connect_Login = EOS_EResult(EOS_CALL*)(EOS_HConnect, EOS_Connect_LoginOptions const*, void*, EOS_Connect_OnLoginCallback);
	static auto eos_connect_login = reinterpret_cast<EOS_Connect_Login>(
		eos_utils::get_eos_proc_addr("EOS_Connect_Login"));
	if (!eos_connect_login) {
		PLOGF.printf("Could not resolve EOS_Connect_Login");
		return eos_result::UnexpectedError;
	}

	if (hConnect == 0) {
		PLOGF.printf("EOS_Connect_Login called without an interface");
		return eos_result::UnexpectedError;
	}

	// Forwarded, not swallowed: on a non-success result EOS never invokes the
	// callback, and the caller has to know that before it starts waiting.
	return eos_connect_login(hConnect, &options, data, callback);
}

EOS_ELoginStatus eos_connect::get_login_status(EOS_HConnect hConnect, EOS_ProductUserId local_user_id) {
	using EOS_Connect_GetLoginStatus = EOS_ELoginStatus(EOS_CALL*)(EOS_HConnect, EOS_ProductUserId);
	static auto eos_connect_get_login_status = reinterpret_cast<EOS_Connect_GetLoginStatus>(
		eos_utils::get_eos_proc_addr("EOS_Connect_GetLoginStatus"));
	if (!eos_connect_get_login_status) {
		PLOGF.printf("Could not resolve EOS_Connect_GetLoginStatus");
		return EOS_LS_NotLoggedIn;
	}

	if (hConnect == 0) {
		PLOGF.printf("EOS_Connect_GetLoginStatus called without an interface");
		return EOS_LS_NotLoggedIn;
	}

	return eos_connect_get_login_status(hConnect, local_user_id);
}