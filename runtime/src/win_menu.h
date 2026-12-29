// Windows F1 diagnostics panel: FPS overlay switch, live P2P ping (from the shared side-channel), fullscreen toggle
// and a diagnostics summary. Controls are configured inside the game (Options -> Ajustes de botones); this window is
// debug-only. Drawn with GDI on the game's window thread.
#pragma once

namespace nx::winmenu {

void init();
void toggle(void* game_hwnd);
void close();
bool visible();

}  // namespace nx::winmenu
