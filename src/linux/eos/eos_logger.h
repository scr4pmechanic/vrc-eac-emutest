#pragma once

#include <plog/Log.h>

#include "common/eos/eos_general_types.h"

class eos_logger {
public:
	static void log(const EOS_LogMessage* message) {
		if (message == nullptr) {
			return;
		}

		const char* category = message->category != nullptr ? message->category : "";
		const char* text = message->message != nullptr ? message->message : "";

		// Separate cases: the two verbose levels were OR-ed into one label, which is a
		// distinct value neither enumerator equals.
		switch (message->level) {
			case EOS_LOG_Fatal:
				PLOGF.printf("[%s] %s", category, text);
				break;
			case EOS_LOG_Error:
				PLOGE.printf("[%s] %s", category, text);
				break;
			case EOS_LOG_Warning:
				PLOGW.printf("[%s] %s", category, text);
				break;
			case EOS_LOG_Info:
				PLOGI.printf("[%s] %s", category, text);
				break;
			case EOS_LOG_Verbose:
			case EOS_LOG_VeryVerbose:
				PLOGV.printf("[%s] %s", category, text);
				break;
			default:
				PLOGN.printf("[%s] %s", category, text);
				break;
		}
	}
};