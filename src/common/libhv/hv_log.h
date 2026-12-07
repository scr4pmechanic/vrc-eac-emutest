#pragma once

namespace hv_log {
	// Routes libhv logs through plog, stripping libhv's timestamp and level token.
	void install();
}