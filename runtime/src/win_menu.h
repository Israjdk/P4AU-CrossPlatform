// Windows F1 configuration menu: keyboard maps for P1/P2 and the XInput button layout. The menu is a native Win32
// window drawn with GDI on the game's window thread; edits are saved immediately to keymap_win.txt,
// keymap2_win.txt and gamepad_win.txt in the data folder.
#pragma once

#include "platform.h"

namespace nx::winmenu {

void init();
void toggle(void* game_hwnd);
void close();
bool visible();
int gamepad_layout();  // 0 = Nintendo (swap A/B, X/Y), 1 = Xbox/PC (direct)
void apply_keyboard(int player, nx::plat::PadState& p, bool (*is_down)(int vk));

}  // namespace nx::winmenu
