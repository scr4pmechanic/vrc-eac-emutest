#pragma once

namespace hv_log {
	// Points libhv's logger at plog and rewrites its records into the same shape as the
	// rest of the log: plog's timestamp, plog's severity, the message and its origin,
	// with libhv's own timestamp and level token stripped. Idempotent.
	void install();
}