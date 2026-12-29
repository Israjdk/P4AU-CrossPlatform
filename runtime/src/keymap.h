// The PC input maps sampled by the platform layer and edited inside the game (Options -> Ajustes de botones):
//  - keymap.txt: physical keyboard key (USB HID scancode / SDL_SCANCODE_*) -> pad action.
//  - gamepad.txt: physical controller button (canonical label: A/B/X/Y/L/R/ZL/ZR/+/.../L3/R3) -> pad action.
//  - controls.txt: which player owns the controller (1 or 2, default 2); the keyboard takes the other slot.
// The old player-2 keyboard map API (keymap2.txt) is kept for compatibility, but the PC input routing uses the
// single keyboard map above.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nx {

// One key's effect on the pad: a button bit and/or a stick push. axis 1 is the left stick's X, 2 its Y; value is in
// [-kStickMax, kStickMax] (platform.h). A key showing a direction uses both, as the arrows did before this existed.
struct KeyBind {
    uint64_t bit = 0;
    int axis = 0;
    int32_t value = 0;
    bool operator==(const KeyBind& o) const { return bit == o.bit && axis == o.axis && value == o.value; }
    bool operator!=(const KeyBind& o) const { return !(*this == o); }
    bool empty() const { return !bit && !axis; }
};

// What the menu lists as one rebindable row: the pad's buttons, the d-pad directions and the stick alone.
enum class KeyAction : uint8_t {
    A, B, X, Y, L, R, ZL, ZR, Plus, Minus,
    Left, Up, Right, Down,
    StickLeft, StickUp, StickRight, StickDown,
    StickL, StickR,  // L3, R3: clicking the sticks
    Count
};
constexpr size_t kKeyActionCount = size_t(KeyAction::Count);

const char* key_action_name(KeyAction a);     // the settings file's spelling: "A", "PLUS", "STICK_LEFT"
const char* key_action_display(KeyAction a);  // the menu's label: "A", "+", "Left", "Stick Left"
KeyBind key_action_bind(KeyAction a);
bool key_action_from_bind(const KeyBind& bind, KeyAction* out);

struct KeyEntry {
    uint32_t scancode = 0;  // SDL3 scancode (USB HID usage, SDL_SCANCODE_*)
    KeyBind bind;
};

// The map in use. Main thread only: platform_linux samples it there and the debug menu edits it there.
// Player 1 (keymap.txt):
uint64_t keymap_generation();  // bumped whenever the P1 map changes (keyboard HUD keycaps refresh)
void keymap_reset_defaults();  // the historical WASD/arrows/Space/Shift/J/K/Q/E/Z/C/Enter/Esc layout
bool keymap_load(const std::string& path);  // false when the file is missing or has no usable line (defaults stay)
bool keymap_save(const std::string& path);
std::vector<KeyEntry> keymap_entries();
std::vector<uint32_t> keymap_keys(KeyAction a);
KeyBind keymap_bind_for(uint32_t scancode);  // empty for an unbound key
// Gives `scancode` to `a`, replacing the action's previous keys and taking the key from whatever action had it.
void keymap_assign(KeyAction a, uint32_t scancode);
void keymap_unbind(KeyAction a);  // removes every key of the action

// Legacy player 2 keyboard map (keymap2.txt): kept for file/API compatibility; PC routing uses keymap.txt.
void keymap2_reset_defaults();
bool keymap2_load(const std::string& path);
bool keymap2_save(const std::string& path);
std::vector<KeyEntry> keymap2_entries();
std::vector<uint32_t> keymap2_keys(KeyAction a);
KeyBind keymap2_bind_for(uint32_t scancode);
void keymap2_assign(KeyAction a, uint32_t scancode);
void keymap2_unbind(KeyAction a);

const char* key_scancode_name(uint32_t scancode);     // "SPACE", "LSHIFT" (the settings file)
const char* key_scancode_display(uint32_t scancode);  // "Space", "Left Shift" (the menu)
bool key_scancode_parse(const char* name, uint32_t* out);
int key_scancode_windows_vk(uint32_t scancode);       // Windows virtual-key code (0 when unknown)
uint32_t key_scancode_from_windows_vk(int vk);        // canonical SDL scancode for a Windows VK (0 when unknown)

// Canonical physical controller controls, renamed to match the printed face buttons on the active layout.
enum class PadControl : uint8_t {
    A, B, X, Y, L, R, ZL, ZR, Plus, Minus,
    Left, Up, Right, Down, StickL, StickR,
    Count
};
constexpr size_t kPadControlCount = size_t(PadControl::Count);

const char* pad_control_name(PadControl c);     // "A", "ZL", "PLUS", "STICK_L", "NONE"
const char* pad_control_display(PadControl c);  // "A", "LT", "+", "L3", "Sin asignar"
bool pad_control_parse(const char* name, PadControl* out);

// Gamepad map (gamepad.txt): each action has at most one physical control; assigning a control elsewhere steals it.
void gamepad_reset_defaults();
bool gamepad_load(const std::string& path);
bool gamepad_save(const std::string& path);
PadControl gamepad_binding(KeyAction a);         // PadControl::Count when unbound
bool gamepad_assign(KeyAction a, PadControl c);  // c==Count unbinds; false on invalid action/control
void gamepad_unbind(KeyAction a);
bool gamepad_bind_for_control(PadControl c, KeyBind* out);  // bound action's bit/axis, false when unbound

// Player-slot routing: controller goes to gamepad_slot() (1 or 2, default 2); keyboard takes the other slot.
int gamepad_slot();
int keyboard_slot();
void set_gamepad_slot(int slot);

// Load/save the complete PC control configuration under data_root (keymap.txt, gamepad.txt, controls.txt).
void controls_load(const std::string& data_root);
bool controls_save(const std::string& data_root);
void controls_reset_defaults();
uint64_t controls_generation();  // bumped on keyboard or gamepad map changes

}  // namespace nx
