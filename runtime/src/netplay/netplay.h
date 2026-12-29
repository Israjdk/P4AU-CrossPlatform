// Deterministic rollback netplay (host/join over UDP, optional private relay). Called from boot() before the guest
// starts: exchanges the session seed and starts the guest on both peers, then drives inputs and rollbacks from
// the present boundary (rewind.h).
#pragma once

#include <cstdint>

namespace nx::netplay {

void start();
bool active();
bool session_over();
bool in_battle();       // rollback session inside a fight (between the first and last battle frame)
uint64_t rtt_ns();
int rollback_frames();  // frames simulated ahead of the newest confirmed remote input (0 outside battle)
void abort_session();

}  // namespace nx::netplay
