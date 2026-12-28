// Windows F1 configuration menu: keyboard maps for P1/P2 and the XInput controllers. The menu is a native Win32
// window drawn with GDI on the game's window thread; edits are saved immediately to keymap_win.txt and
// keymap2_win.txt in the data folder.
#pragma once

#include "platform.h"

namespace nx::winmenu {

void init();
void toggle(void* game_hwnd);
void close();
bool visible();
void apply_keyboard(int player, nx::plat::PadState& p, bool (*is_down)(int vk));

}  // namespace nx::winmenu
