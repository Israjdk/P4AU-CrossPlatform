// Rollback for P4AU's integrated RED online (nn::nex). See .operator/private/specs/netplay-rollback.md.
//
// The game's RED battle exchanges inputs itself (UDP P2P, 92-byte type-0x23 messages, one per frame, carrying the
// last 20 frames of the sender's pad state). Its netmgr keeps a per-player input history ring and the battle update
// copies the entry at a shared read cursor into the fight's input tables. We leave that protocol alone and layer
// prediction + rollback on top of the history ring:
//   - every outgoing/incoming game datagram is mirrored into host maps (real remote input per game frame, local side);
//   - at each present boundary, the next input frame of the remote player is filled in the ring with the real input
//     if it has arrived, otherwise with the last confirmed one (hold-last prediction);
//   - when a late real input contradicts what was predicted for an already simulated frame, the rewind engine
//     restores the snapshot where that frame was about to be consumed and re-simulates with the corrected inputs
//     (host maps survive the restore and are re-applied at each replay boundary and at the resume point).
#pragma once

#include <cstddef>
#include <cstdint>

#include <nx/cpu.h>

namespace nx::red {

// Called from hle_net.cpp for every UDP datagram the game sends or receives.
void on_datagram(int gfd, bool tx, const uint8_t* data, size_t len);
// Called from nvn_queue.cpp before rollback::on_present(): arms/disarms the session for a RED battle.
void pre_present(CPU& c);

// State for the HUD and diagnostics.
bool active();
bool in_battle();
uint64_t rtt_ns();
int rollback_frames();
uint64_t rollback_count();

}  // namespace nx::red
