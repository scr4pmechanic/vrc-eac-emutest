#pragma once

#include <cstdint>
#include <unordered_map>

#include <plog/Log.h>

// Generic packet/request-id -> handler-function-pointer lookup. handler_registry (packet
// ids) and api_handler_registry (HTTP task ids) used to each hand-roll the same
// unordered_map<uint8_t, FuncPtr> + init() + get_handler_by_id() shape; this template owns
// just the map and the lookup, so a user only supplies FuncPtr and its own init().
template <typename FuncPtr>
class id_dispatch_table {
public:
	static inline std::unordered_map<uint8_t, FuncPtr> handlers;

	// An unregistered id is always treated as an error here. (handler_registry previously
	// logged this at PLOGV with the rationale "normal while the protocol is ahead of the
	// emulator"; api_handler_registry already logged at PLOGE. Merged to PLOGE for both --
	// if packet-id skew during a protocol rollout turns out to be routine in practice and
	// floods the error log, that specific case is worth special-casing again rather than
	// reviving the lower severity for every table.)
	static FuncPtr get_handler_by_id(const uint8_t id) {
		const auto found = handlers.find(id);
		if (found == handlers.end()) {
			PLOGE.printf("No handler for id %d", static_cast<int>(id));
			return nullptr;
		}
		return found->second;
	}
};
