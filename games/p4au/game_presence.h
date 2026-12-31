// P4AU battle character codes for the Linux launcher's Discord Rich Presence.
#pragma once

namespace nx::presence {

// Writes the two characters' 2-letter model codes (e.g. "BC" for Yu, "CE" for Chie) when both fight objects are
// ready. Returns false outside a fight or before the character objects are set up.
bool character_codes(char out[2][4]);

// Current offline game mode from the game's focus stack: "score_attack", "golden_arena", "story", "training",
// "arcade" or "" (menu/unknown).
void screen_mode(char out[24]);

}  // namespace nx::presence
