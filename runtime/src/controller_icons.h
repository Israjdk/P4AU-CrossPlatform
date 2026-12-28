// Controller-aware UI glyphs: the game's shared icon atlas (data/gr/gr_johchu_cmn.pac, icon.hip) contains the
// Switch button prompts in its bottom rows and the Xbox / PlayStation prompts in its top rows. We patch the
// decoded texture while it is uploaded so the game's own HUD and menu prompts follow the connected controller.
#pragma once

#include <cstdint>

namespace nx::plat {

// NX_GAMEPAD_LAYOUT override: 0 Nintendo, 1 Xbox/PC, 2 PlayStation, 3 keyboard; -1 when unset or "auto".
int controller_layout_override();
// Classify a controller name: 0 Nintendo, 1 Xbox/PC, 2 PlayStation; -1 when unknown.
int controller_layout_from_name(const char* name);

// True when this RGBA8 image is P4AU's 512x1024 icon atlas (original Switch content).
bool controller_icon_atlas_match(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride);
// Replace the Switch prompt cells with the Xbox (1), PlayStation (2) or generated keyboard keycaps (3).
void controller_icon_atlas_apply(uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride, int layout);
// Changes whenever the P1 keymap changes, so keyboard keycaps refresh while the game is running.
uint64_t controller_keyboard_keymap_generation();

}  // namespace nx::plat
