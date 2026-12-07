#pragma once

#include <memory>

#include "common/protocol/packet.h"

class packet_handler {
public:
	virtual ~packet_handler() = default;

	virtual void on_connected() = 0;

	// Dispatches one decoded packet. Runs on the worker thread.
	virtual void handle(std::shared_ptr<packet> packet) = 0;
};