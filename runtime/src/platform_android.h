// Shared between the Android platform files (platform_android*.cpp).
#pragma once

#include <android/input.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

namespace nx::plat {

ANativeWindow* android_window();                   // platform_android.cpp: the current window, or null
int32_t on_input(android_app*, AInputEvent* e);    // platform_android_input.cpp: the glue's input callback
void android_input_start(android_app*);            // platform_android_input.cpp: JNI + connected controller layout
// Ends the game and goes back to the launcher: ends the process; the launcher, below the game in the task, comes
// back in a new process.
[[noreturn]] void leave_game();

}  // namespace nx::plat
