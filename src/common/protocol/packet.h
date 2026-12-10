#pragma once

#include <common/protocol/stream/read_stream.h>
#include <common/protocol/stream/write_stream.h>

#include "packet_id.h"


class packet {
public:
	virtual ~packet() = default;

	virtual void encode(write_stream& stream) = 0;

	virtual void decode(read_stream& stream) = 0;

	// Always a compile-time string literal in every override; no reason to heap-allocate a
	// std::string on every call just to hand back a name used for logging.
	virtual const char* get_name() = 0;

	virtual unsigned char get_id() = 0;
};
