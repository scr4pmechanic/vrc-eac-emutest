#pragma once

#include <cstdint>

// A transport drop under a live session. Only flags it; the server's handshake reply
// decides whether the session is recreated or merely re-armed.
void anticheat_session_lost_on_disconnect();

// True once the game has ever asked for a session, so a reconnect has parameters to
// replay.
bool anticheat_session_ever_begun();

// End -> rebind -> begin against the current transport.
void recreate_anticheat_session();