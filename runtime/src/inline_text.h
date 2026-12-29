// In-game text input prompt for nn::swkbd::ShowKeyboard (chat / room name / names). Drawn over the game picture
// by the Vulkan present pass; typed characters come from the host keyboard (platform_linux.cpp) without opening an
// external dialog window.
#pragma once

#include <cstdint>
#include <string>

namespace nx::inline_text {

struct View {
    bool active = false;
    std::string title;
    std::string text;
    std::string hint;
    int max_len = 0;
    bool password = false;
    uint64_t now_ms = 0;  // for the blinking cursor
};

bool active();
bool view(View& out);
// Starts the prompt and blocks until Enter/Esc; returns true on confirm with `out` as UTF-8.
bool run(const std::string& title, const std::string& hint, const std::string& initial, int max_len,
         bool password, std::string& out);
// Called from the host event loop.
void feed(const char* utf8);
void set_text(const std::string& utf8);
std::string current_text();
void backspace();
void submit();
void cancel();

}  // namespace nx::inline_text
