// Rollback netcode runtime: per-frame state snapshots and deterministic re-simulation.
//
// The engine snapshots the game thread's CPU registers, host stack and deterministic counters every presented
// frame while in a fight, and records the pre-image of every guest page written during a frame (page-protection
// faults -> a per-frame undo log). Rolling back restores the target frame's memory from the undo logs, switches to
// an alternate stack, restores the saved host stack and setcontext()s into the snapshot point: the guest resumes
// right after the target present and re-simulates with the corrected inputs.
#pragma once

#include <cstddef>
#include <cstdint>

#include <nx/cpu.h>

namespace nx::rollback {

// Called at every present boundary after the snapshot for `frame` (g_frame's value) exists. Not called when
// resuming into a snapshot (the boundary work for that frame already happened before the rollback).
using BoundaryHook = void (*)(CPU& c, uint64_t frame);
void set_boundary_hook(BoundaryHook fn);
// Called when execution resumes at the target snapshot of a rollback (before the game continues from that boundary):
// lets the owner re-apply inputs that the restored memory no longer contains.
using ResumeHook = void (*)(CPU& c, uint64_t frame);
void set_resume_hook(ResumeHook fn);
void set_enabled(bool on);  // rollback session (netplay) enabled before the guest starts
bool enabled();

// Main-thread frame boundary (end of QueuePresentTexture, after g_frame++ and det::on_present()).
void on_present(CPU& c);

// Roll back to the snapshot S_frame (state at the boundary after present `frame`) and re-simulate until the
// boundary `replay_until` is reached again. Does not return when the restore succeeds; returns false if the target
// is no longer in the window (e.g. after a log overflow reset).
bool request_rollback(uint64_t frame, uint64_t replay_until);
bool in_replay();
uint64_t replay_until();
bool tracking_active();       // true once a fight is being tracked (snapshots/logs live)
uint64_t oldest_frame();      // oldest snapshot frame currently available for rollback
void shutdown();               // stop tracking now (unprotect pages, resume audio); safe when not tracking

// Signal-context entry for page-protection write faults (platform crash handler); true when handled.
bool fault_handler(void* addr);
// Before a host syscall writes into [addr, addr+size) (pread/recv...): unprotect and log the pages as if the
// store had faulted. Safe to call when tracking is off.
void prepare_host_write(uint64_t addr, size_t size);

// Quiesce auxiliary guest threads (audio render/update) during a rollback: enter/leave bracket sections where
// such a thread runs guest code or touches guest memory; begin waits until all active sections finished and holds
// new ones until end.
void quiesce_enter();
void quiesce_leave();
void quiesce_begin();
void quiesce_end();

}  // namespace nx::rollback
