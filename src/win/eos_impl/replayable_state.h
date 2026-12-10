#pragma once

#include <mutex>
#include <optional>
#include <utility>

// Stashes the packet that last established some piece of EOS state (EOS_Initialize,
// EOS_Platform_Create, AntiCheat BeginSession, ...), so it can be replayed to the server
// after a reconnect -- the Linux side forgot that state along with the dropped socket, and
// the game never calls the setup function again on its own.
//
// remember()/snapshot() copy the packet in and out under the lock and release it before the
// caller does anything with it (in particular, before the caller sends it). That ordering
// matters: the caller's send can itself end up back on a path that calls remember() (e.g. a
// reply that updates this same state), and holding the lock across that would self-deadlock
// on this non-recursive mutex.
template <typename Packet>
class replayable_state {
	std::mutex mutex_;
	std::optional<Packet> last_;

public:
	void remember(Packet value) {
		std::lock_guard lock(mutex_);
		last_ = std::move(value);
	}

	// Returns a copy of the stored packet, or std::nullopt if nothing has been stored yet.
	std::optional<Packet> snapshot() {
		std::lock_guard lock(mutex_);
		return last_;
	}
};
