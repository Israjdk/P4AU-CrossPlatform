// Audio hooks for rollback netplay: the audio render thread and the game's sound thread run guest code and mutate
// shared guest memory asynchronously; during a rollback match they are parked once the fight starts so the rewind
// engine can restore and re-simulate guest memory without racing them.
#pragma once

namespace nx {
void audio_pause_for_rollback();
bool audio_rollback_parked();
// Called by HLE os::WaitSystemEvent: if the caller is the game's sound thread while audio is parked, sleep inside
// the HLE until resumed and return true (the wait timed out).
bool audio_sound_thread_parked_wait();
// Same idea for the SDK's PopNotification system thread (it otherwise calls WaitSystemEvent every 50 ms and runs
// guest code). Returns true when the caller was parked (the wait should return).
bool audio_pop_thread_parked_wait();
// While the sound thread is parked for a rollback match, run one iteration of its update loop on the game main
// thread (sound manager bookkeeping, voice pool recycling and audio parameter updates).
void audio_rollback_tick();
// Unpark the sound, pop-notification and audio render threads when rollback tracking stops (battle ended).
void audio_resume_after_rollback();
}  // namespace nx
