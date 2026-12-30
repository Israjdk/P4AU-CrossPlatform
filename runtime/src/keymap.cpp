#include "keymap.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include "platform.h"  // kA..kDown, kStickMax

namespace nx {

using namespace plat;  // kA..kDown, kStickMax

namespace {

struct ScName {
    uint32_t sc;
    const char* name;     // keymap.txt
    const char* display;  // the menu
};

// The keys worth showing in the menu (the rest can still be bound by hand: the file takes any scancode name below).
const ScName kScNames[] = {
    {4, "A", "A"}, {5, "B", "B"}, {6, "C", "C"}, {7, "D", "D"}, {8, "E", "E"}, {9, "F", "F"}, {10, "G", "G"},
    {11, "H", "H"}, {12, "I", "I"}, {13, "J", "J"}, {14, "K", "K"}, {15, "L", "L"}, {16, "M", "M"}, {17, "N", "N"},
    {18, "O", "O"}, {19, "P", "P"}, {20, "Q", "Q"}, {21, "R", "R"}, {22, "S", "S"}, {23, "T", "T"}, {24, "U", "U"},
    {25, "V", "V"}, {26, "W", "W"}, {27, "X", "X"}, {28, "Y", "Y"}, {29, "Z", "Z"},
    {30, "1", "1"}, {31, "2", "2"}, {32, "3", "3"}, {33, "4", "4"}, {34, "5", "5"}, {35, "6", "6"},
    {36, "7", "7"}, {37, "8", "8"}, {38, "9", "9"}, {39, "0", "0"},
    {40, "RETURN", "Enter"}, {41, "ESCAPE", "Esc"}, {42, "BACKSPACE", "Backspace"}, {43, "TAB", "Tab"},
    {44, "SPACE", "Space"}, {45, "MINUS", "-"}, {46, "EQUALS", "="}, {47, "LBRACKET", "["},
    {48, "RBRACKET", "]"}, {49, "BACKSLASH", "\\"}, {51, "SEMICOLON", ";"}, {52, "APOSTROPHE", "'"},
    {53, "GRAVE", "`"}, {54, "COMMA", ","}, {55, "PERIOD", "."}, {56, "SLASH", "/"}, {57, "CAPSLOCK", "Caps Lock"},
    {58, "F1", "F1"}, {59, "F2", "F2"}, {60, "F3", "F3"}, {61, "F4", "F4"}, {62, "F5", "F5"}, {63, "F6", "F6"},
    {64, "F7", "F7"}, {65, "F8", "F8"}, {66, "F9", "F9"}, {67, "F10", "F10"}, {68, "F11", "F11"}, {69, "F12", "F12"},
    {70, "PRINTSCREEN", "Print Screen"}, {71, "SCROLLLOCK", "Scroll Lock"}, {72, "PAUSE", "Pause"},
    {73, "INSERT", "Insert"}, {74, "HOME", "Home"}, {75, "PAGEUP", "Page Up"}, {76, "DELETE", "Delete"},
    {77, "END", "End"}, {78, "PAGEDOWN", "Page Down"},
    {79, "RIGHT", "Right"}, {80, "LEFT", "Left"}, {81, "DOWN", "Down"}, {82, "UP", "Up"},
    {83, "NUMLOCK", "Num Lock"}, {84, "KP_DIVIDE", "Keypad /"}, {85, "KP_MULTIPLY", "Keypad *"},
    {86, "KP_MINUS", "Keypad -"}, {87, "KP_PLUS", "Keypad +"}, {88, "KP_ENTER", "Keypad Enter"},
    {89, "KP_1", "Keypad 1"}, {90, "KP_2", "Keypad 2"}, {91, "KP_3", "Keypad 3"}, {92, "KP_4", "Keypad 4"},
    {93, "KP_5", "Keypad 5"}, {94, "KP_6", "Keypad 6"}, {95, "KP_7", "Keypad 7"}, {96, "KP_8", "Keypad 8"},
    {97, "KP_9", "Keypad 9"}, {98, "KP_0", "Keypad 0"}, {99, "KP_PERIOD", "Keypad ."}, {103, "KP_EQUALS", "Keypad ="},
    {100, "NONUSBACKSLASH", "\\ (non-US)"}, {118, "MENU", "Menu"},
    {224, "LCTRL", "Left Ctrl"}, {225, "LSHIFT", "Left Shift"}, {226, "LALT", "Left Alt"}, {227, "LGUI", "Left Super"},
    {228, "RCTRL", "Right Ctrl"}, {229, "RSHIFT", "Right Shift"}, {230, "RALT", "Right Alt"}, {231, "RGUI", "Right Super"},
};

const ScName* find_sc(uint32_t sc) {
    for (const ScName& n : kScNames)
        if (n.sc == sc) return &n;
    return nullptr;
}

struct ActionInfo {
    KeyAction a;
    const char* name;
    const char* display;
};

const ActionInfo kActions[] = {
    {KeyAction::A, "A", "A"}, {KeyAction::B, "B", "B"}, {KeyAction::X, "X", "X"}, {KeyAction::Y, "Y", "Y"},
    {KeyAction::L, "L", "L"}, {KeyAction::R, "R", "R"}, {KeyAction::ZL, "ZL", "ZL"}, {KeyAction::ZR, "ZR", "ZR"},
    {KeyAction::Plus, "PLUS", "+"}, {KeyAction::Minus, "MINUS", "-"},
    {KeyAction::Left, "LEFT", "Left"}, {KeyAction::Up, "UP", "Up"}, {KeyAction::Right, "RIGHT", "Right"},
    {KeyAction::Down, "DOWN", "Down"},
    {KeyAction::StickLeft, "STICK_LEFT", "Stick Left"}, {KeyAction::StickUp, "STICK_UP", "Stick Up"},
    {KeyAction::StickRight, "STICK_RIGHT", "Stick Right"}, {KeyAction::StickDown, "STICK_DOWN", "Stick Down"},
    {KeyAction::StickL, "L3", "L3"}, {KeyAction::StickR, "R3", "R3"},
};

const ActionInfo* find_action(KeyAction a) {
    for (const ActionInfo& i : kActions)
        if (i.a == a) return &i;
    return nullptr;
}

struct PadInfo {
    PadControl c;
    const char* name;
    const char* display;
};

const PadInfo kPadControls[] = {
    {PadControl::A, "A", "A"},          {PadControl::B, "B", "B"},
    {PadControl::X, "X", "X"},          {PadControl::Y, "Y", "Y"},
    {PadControl::L, "L", "LB"},         {PadControl::R, "R", "RB"},
    {PadControl::ZL, "ZL", "LT"},       {PadControl::ZR, "ZR", "RT"},
    {PadControl::Plus, "PLUS", "Start"},{PadControl::Minus, "MINUS", "Back"},
    {PadControl::Left, "LEFT", "D-Pad Left"}, {PadControl::Up, "UP", "D-Pad Up"},
    {PadControl::Right, "RIGHT", "D-Pad Right"}, {PadControl::Down, "DOWN", "D-Pad Down"},
    {PadControl::StickL, "L3", "L3"},   {PadControl::StickR, "R3", "R3"},
};

const PadInfo* find_pad_control(PadControl c) {
    for (const PadInfo& i : kPadControls)
        if (i.c == c) return &i;
    return nullptr;
}

std::vector<KeyEntry> g_entries;
std::vector<KeyEntry> g_entries2;
std::vector<MacroEntry> g_macros(kMacroSlotCount);
PadControl g_pad_map[kKeyActionCount];  // action -> physical controller control (Count = unbound)
std::atomic<int> g_gamepad_slot{2};     // player slot owned by the controller (1 or 2); keyboard gets the other
std::mutex g_keymap_mutex;
std::atomic<uint64_t> g_keymap_generation{1};

void set_pad_defaults_locked() {
    for (size_t i = 0; i < kKeyActionCount; i++) g_pad_map[i] = PadControl::Count;
    auto set = [&](KeyAction a, PadControl c) { g_pad_map[size_t(a)] = c; };
    set(KeyAction::A, PadControl::A);
    set(KeyAction::B, PadControl::B);
    set(KeyAction::X, PadControl::X);
    set(KeyAction::Y, PadControl::Y);
    set(KeyAction::L, PadControl::L);
    set(KeyAction::R, PadControl::R);
    set(KeyAction::ZL, PadControl::ZL);
    set(KeyAction::ZR, PadControl::ZR);
    set(KeyAction::Plus, PadControl::Plus);
    set(KeyAction::Minus, PadControl::Minus);
    set(KeyAction::Left, PadControl::Left);
    set(KeyAction::Up, PadControl::Up);
    set(KeyAction::Right, PadControl::Right);
    set(KeyAction::Down, PadControl::Down);
    set(KeyAction::StickL, PadControl::StickL);
    set(KeyAction::StickR, PadControl::StickR);
}

void bump_keymap_generation() { g_keymap_generation.fetch_add(1, std::memory_order_relaxed); }

void clear_macro_for_key_locked(uint32_t scancode) {
    for (MacroEntry& m : g_macros)
        if (m.scancode == scancode) m = MacroEntry{};
}

bool valid_macro_slot(int slot) { return slot >= 0 && slot < kMacroSlotCount; }

void set_defaults() {
    // The layout platform_linux.cpp had hardcoded: WASD and the arrows move, Space A, Shift B (run), J X, K Y, Q/E L/R,
    // Z/C ZL/ZR, Enter +, Esc -.
    struct Default {
        uint32_t sc;
        KeyAction a;
    };
    static const Default kDefaults[] = {
        {80, KeyAction::Left},   {79, KeyAction::Right},  {82, KeyAction::Up},     {81, KeyAction::Down},
        {4, KeyAction::Left},    {7, KeyAction::Right},   {26, KeyAction::Up},     {22, KeyAction::Down},
        {44, KeyAction::A},      {225, KeyAction::B},     {229, KeyAction::B},     {13, KeyAction::X},
        {14, KeyAction::Y},      {20, KeyAction::L},      {8, KeyAction::R},       {29, KeyAction::ZL},
        {6, KeyAction::ZR},      {40, KeyAction::Plus},   {41, KeyAction::Minus},
    };
    g_entries.clear();
    for (const Default& d : kDefaults) g_entries.push_back({d.sc, key_action_bind(d.a)});
}

// Player 2 defaults: SAME as player 1 (WASD/arrows move, Space A, Shift B, J X, K Y, Q/E L/R,
// Z/C ZL/ZR, Enter +, Esc -). This way both players have identical keyboard layouts.
void set_defaults2() {
    // Exact same defaults as player 1
    struct Default {
        uint32_t sc;
        KeyAction a;
    };
    static const Default kDefaults2[] = {
        {80, KeyAction::Left},   {79, KeyAction::Right},  {82, KeyAction::Up},     {81, KeyAction::Down},
        {4, KeyAction::Left},    {7, KeyAction::Right},   {26, KeyAction::Up},     {22, KeyAction::Down},
        {44, KeyAction::A},      {225, KeyAction::B},     {229, KeyAction::B},     {13, KeyAction::X},
        {14, KeyAction::Y},      {20, KeyAction::L},      {8, KeyAction::R},       {29, KeyAction::ZL},
        {6, KeyAction::ZR},      {40, KeyAction::Plus},   {41, KeyAction::Minus},
    };
    g_entries2.clear();
    for (const Default& d : kDefaults2) g_entries2.push_back({d.sc, key_action_bind(d.a)});
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) e--;
    return s.substr(b, e - b);
}

}  // namespace

const char* key_action_name(KeyAction a) {
    const ActionInfo* i = find_action(a);
    return i ? i->name : "";
}

const char* key_action_display(KeyAction a) {
    const ActionInfo* i = find_action(a);
    return i ? i->display : "";
}

KeyBind key_action_bind(KeyAction a) {
    switch (a) {
    case KeyAction::A: return {kA};
    case KeyAction::B: return {kB};
    case KeyAction::X: return {kX};
    case KeyAction::Y: return {kY};
    case KeyAction::L: return {kL};
    case KeyAction::R: return {kR};
    case KeyAction::ZL: return {kZL};
    case KeyAction::ZR: return {kZR};
    case KeyAction::Plus: return {kPlus};
    case KeyAction::Minus: return {kMinus};
    case KeyAction::Left: return {kLeft, 1, -kStickMax};
    case KeyAction::Up: return {kUp, 2, kStickMax};
    case KeyAction::Right: return {kRight, 1, kStickMax};
    case KeyAction::Down: return {kDown, 2, -kStickMax};
    case KeyAction::StickLeft: return {0, 1, -kStickMax};
    case KeyAction::StickUp: return {0, 2, kStickMax};
    case KeyAction::StickRight: return {0, 1, kStickMax};
    case KeyAction::StickDown: return {0, 2, -kStickMax};
    case KeyAction::StickL: return {kStickL};
    case KeyAction::StickR: return {kStickR};
    case KeyAction::Count: break;
    }
    return {};
}

bool key_action_from_bind(const KeyBind& bind, KeyAction* out) {
    for (const ActionInfo& i : kActions)
        if (key_action_bind(i.a) == bind) {
            if (out) *out = i.a;
            return true;
        }
    return false;
}

bool key_action_parse(const char* name, KeyAction* out) {
    if (!name || !out) return false;
    for (const ActionInfo& i : kActions)
        if (std::strcmp(name, i.name) == 0) {
            *out = i.a;
            return true;
        }
    return false;
}

KeyEffect keymap_effect_for(uint32_t scancode) {
    KeyEffect out;
    std::lock_guard lk(g_keymap_mutex);
    for (const MacroEntry& m : g_macros) {
        if (m.scancode != scancode || !m.actions) continue;
        for (KeyAction a : kMacroActions) {
            if (!(m.actions & key_action_bit(a))) continue;
            const KeyBind b = key_action_bind(a);
            out.buttons |= b.bit;
            if (b.axis == 1) out.lx = b.value;
            else if (b.axis == 2) out.ly = b.value;
        }
        return out;
    }
    for (const KeyEntry& e : g_entries)
        if (e.scancode == scancode) {
            out.buttons |= e.bind.bit;
            if (e.bind.axis == 1) out.lx = e.bind.value;
            else if (e.bind.axis == 2) out.ly = e.bind.value;
            break;
        }
    return out;
}

uint64_t keymap_generation() { return g_keymap_generation.load(std::memory_order_relaxed); }

void keymap_reset_defaults() {
    std::lock_guard lk(g_keymap_mutex);
    set_defaults();
    for (const KeyEntry& e : g_entries) clear_macro_for_key_locked(e.scancode);
    bump_keymap_generation();
}

bool keymap_load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    std::vector<KeyEntry> parsed;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq)), action = trim(line.substr(eq + 1));
        uint32_t sc = 0;
        KeyAction a;
        if (!key_scancode_parse(key.c_str(), &sc)) continue;
        bool known = false;
        for (const ActionInfo& i : kActions)
            if (action == i.name) {
                a = i.a;
                known = true;
                break;
            }
        if (!known) continue;
        parsed.erase(std::remove_if(parsed.begin(), parsed.end(),
                                    [sc](const KeyEntry& e) { return e.scancode == sc; }),
                     parsed.end());
        parsed.push_back({sc, key_action_bind(a)});
    }
    if (parsed.empty()) return false;  // all comments or garbage: keep the defaults
    {
        std::lock_guard lk(g_keymap_mutex);
        g_entries = std::move(parsed);
        for (const KeyEntry& e : g_entries) clear_macro_for_key_locked(e.scancode);
        bump_keymap_generation();
    }
    return true;
}

bool keymap_save(const std::string& path) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# P4AU PC keyboard map: <key>=<action>. Edited in-game: Opciones -> Ajustes de botones / F1.\n";
    f << "# Actions: A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN STICK_LEFT STICK_UP STICK_RIGHT STICK_DOWN L3 R3\n";
    std::vector<KeyEntry> entries;
    {
        std::lock_guard lk(g_keymap_mutex);
        entries = g_entries;
    }
    for (const KeyEntry& e : entries) {
        KeyAction a;
        if (!key_action_from_bind(e.bind, &a)) continue;
        f << key_scancode_name(e.scancode) << '=' << key_action_name(a) << '\n';
    }
    return f.good();
}

std::vector<KeyEntry> keymap_entries() {
    std::lock_guard lk(g_keymap_mutex);
    return g_entries;
}

std::vector<uint32_t> keymap_keys(KeyAction a) {
    KeyBind b = key_action_bind(a);
    std::vector<uint32_t> out;
    std::lock_guard lk(g_keymap_mutex);
    for (const KeyEntry& e : g_entries)
        if (e.bind == b) out.push_back(e.scancode);
    return out;
}

KeyBind keymap_bind_for(uint32_t scancode) {
    std::lock_guard lk(g_keymap_mutex);
    for (const KeyEntry& e : g_entries)
        if (e.scancode == scancode) return e.bind;
    return {};
}

void keymap_assign(KeyAction a, uint32_t scancode) {
    KeyBind b = key_action_bind(a);
    if (b.empty()) return;
    // A rebind replaces what the action had (the menu shows one key per row afterwards) and takes the key away from
    // whatever action held it, so no scancode drives two pad buttons.
    {
        std::lock_guard lk(g_keymap_mutex);
        g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                       [b, scancode](const KeyEntry& e) {
                                           return e.scancode == scancode || e.bind == b;
                                       }),
                        g_entries.end());
        clear_macro_for_key_locked(scancode);
        g_entries.push_back({scancode, b});
        bump_keymap_generation();
    }
}

void keymap_unbind(KeyAction a) {
    KeyBind b = key_action_bind(a);
    {
        std::lock_guard lk(g_keymap_mutex);
        g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                       [b](const KeyEntry& e) { return e.bind == b; }),
                        g_entries.end());
        bump_keymap_generation();
    }
}

// Player 2 keymap functions
void keymap2_reset_defaults() { set_defaults2(); }

bool keymap2_load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    std::vector<KeyEntry> parsed;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq)), action = trim(line.substr(eq + 1));
        uint32_t sc = 0;
        KeyAction a;
        if (!key_scancode_parse(key.c_str(), &sc)) continue;
        bool known = false;
        for (const ActionInfo& i : kActions)
            if (action == i.name) {
                a = i.a;
                known = true;
                break;
            }
        if (!known) continue;
        parsed.erase(std::remove_if(parsed.begin(), parsed.end(),
                                    [sc](const KeyEntry& e) { return e.scancode == sc; }),
                     parsed.end());
        parsed.push_back({sc, key_action_bind(a)});
    }
    if (parsed.empty()) return false;
    g_entries2 = std::move(parsed);
    return true;
}

bool keymap2_save(const std::string& path) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# P4AU legacy keymap2 (Player 2): <key>=<action>.\n";
    f << "# Actions: A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN STICK_LEFT STICK_UP STICK_RIGHT STICK_DOWN L3 R3\n";
    for (const KeyEntry& e : g_entries2) {
        KeyAction a;
        if (!key_action_from_bind(e.bind, &a)) continue;
        f << key_scancode_name(e.scancode) << '=' << key_action_name(a) << '\n';
    }
    return f.good();
}

std::vector<KeyEntry> keymap2_entries() { return g_entries2; }

std::vector<uint32_t> keymap2_keys(KeyAction a) {
    KeyBind b = key_action_bind(a);
    std::vector<uint32_t> out;
    for (const KeyEntry& e : g_entries2)
        if (e.bind == b) out.push_back(e.scancode);
    return out;
}

KeyBind keymap2_bind_for(uint32_t scancode) {
    for (const KeyEntry& e : g_entries2)
        if (e.scancode == scancode) return e.bind;
    return {};
}

void keymap2_assign(KeyAction a, uint32_t scancode) {
    KeyBind b = key_action_bind(a);
    if (b.empty()) return;
    g_entries2.erase(std::remove_if(g_entries2.begin(), g_entries2.end(),
                                    [b, scancode](const KeyEntry& e) {
                                        return e.scancode == scancode || e.bind == b;
                                    }),
                     g_entries2.end());
    g_entries2.push_back({scancode, b});
}

void keymap2_unbind(KeyAction a) {
    KeyBind b = key_action_bind(a);
    g_entries2.erase(std::remove_if(g_entries2.begin(), g_entries2.end(),
                                    [b](const KeyEntry& e) { return e.bind == b; }),
                     g_entries2.end());
}

void macro_reset_defaults() {
    {
        std::lock_guard lk(g_keymap_mutex);
        for (MacroEntry& m : g_macros) m = MacroEntry{};
        bump_keymap_generation();
    }
}

bool macro_load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    std::vector<MacroEntry> parsed(kMacroSlotCount);
    bool any = false;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const size_t colon = line.find(':', eq + 1);
        if (colon == std::string::npos) continue;
        const int slot = std::atoi(trim(line.substr(0, eq)).c_str()) - 1;
        if (!valid_macro_slot(slot)) continue;
        uint32_t sc = 0;
        if (!key_scancode_parse(trim(line.substr(eq + 1, colon - eq - 1)).c_str(), &sc)) continue;
        const std::string actions = trim(line.substr(colon + 1));
        uint32_t mask = 0;
        size_t pos = 0;
        while (pos <= actions.size()) {
            const size_t plus = actions.find('+', pos);
            const std::string token =
                trim(actions.substr(pos, plus == std::string::npos ? std::string::npos : plus - pos));
            KeyAction a = KeyAction::Count;
            if (key_action_parse(token.c_str(), &a) && (macro_action_mask() & key_action_bit(a)))
                mask |= key_action_bit(a);
            if (plus == std::string::npos) break;
            pos = plus + 1;
        }
        if (!sc || !mask) continue;
        for (MacroEntry& m : parsed)
            if (m.scancode == sc) m = MacroEntry{};
        parsed[size_t(slot)] = {sc, mask};
        any = true;
    }
    if (!any) return false;
    {
        std::lock_guard lk(g_keymap_mutex);
        g_macros = std::move(parsed);
        for (const MacroEntry& m : g_macros) {
            if (!m.scancode) continue;
            g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                           [&m](const KeyEntry& e) { return e.scancode == m.scancode; }),
                            g_entries.end());
        }
        bump_keymap_generation();
    }
    return true;
}

bool macro_save(const std::string& path) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# P4AU PC keyboard macros: <slot>=<key>:<ACTION>+<ACTION>...\n";
    f << "# Edited in-game: F1 -> CONFIGURAR MACROS.\n";
    f << "# Actions: A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN L3 R3\n";
    std::vector<MacroEntry> macros;
    {
        std::lock_guard lk(g_keymap_mutex);
        macros = g_macros;
    }
    for (int i = 0; i < kMacroSlotCount; i++) {
        const MacroEntry& m = macros[size_t(i)];
        if (!m.scancode || !m.actions) continue;
        const char* key = key_scancode_name(m.scancode);
        if (std::strcmp(key, "UNKNOWN") == 0) continue;
        std::string combo;
        for (KeyAction a : kMacroActions) {
            if (!(m.actions & key_action_bit(a))) continue;
            if (!combo.empty()) combo += '+';
            combo += key_action_name(a);
        }
        if (combo.empty()) continue;
        f << (i + 1) << '=' << key << ':' << combo << '\n';
    }
    return f.good();
}

std::vector<MacroEntry> macro_entries() {
    std::lock_guard lk(g_keymap_mutex);
    return g_macros;
}

MacroEntry macro_entry(int slot) {
    if (!valid_macro_slot(slot)) return {};
    std::lock_guard lk(g_keymap_mutex);
    return g_macros[size_t(slot)];
}

bool macro_set(int slot, uint32_t scancode, uint32_t actions) {
    if (!valid_macro_slot(slot) || !scancode || !actions || (actions & ~macro_action_mask())) return false;
    {
        std::lock_guard lk(g_keymap_mutex);
        for (int i = 0; i < kMacroSlotCount; i++)
            if (i != slot && g_macros[size_t(i)].scancode == scancode) g_macros[size_t(i)] = MacroEntry{};
        g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
                                       [scancode](const KeyEntry& e) { return e.scancode == scancode; }),
                        g_entries.end());
        g_macros[size_t(slot)] = {scancode, actions};
        bump_keymap_generation();
    }
    return true;
}

void macro_clear(int slot) {
    if (!valid_macro_slot(slot)) return;
    std::lock_guard lk(g_keymap_mutex);
    if (g_macros[size_t(slot)].scancode || g_macros[size_t(slot)].actions) {
        g_macros[size_t(slot)] = MacroEntry{};
        bump_keymap_generation();
    }
}

uint32_t macro_actions_for_scancode(uint32_t scancode) {
    std::lock_guard lk(g_keymap_mutex);
    for (const MacroEntry& m : g_macros)
        if (m.scancode == scancode) return m.actions;
    return 0;
}

const char* key_scancode_name(uint32_t scancode) {
    const ScName* n = find_sc(scancode);
    return n ? n->name : "UNKNOWN";
}

const char* key_scancode_display(uint32_t scancode) {
    const ScName* n = find_sc(scancode);
    return n ? n->display : "?";
}

bool key_scancode_parse(const char* name, uint32_t* out) {
    if (!name || !out) return false;
    for (const ScName& n : kScNames)
        if (std::strcmp(name, n.name) == 0) {
            *out = n.sc;
            return true;
        }
    return false;
}

int key_scancode_windows_vk(uint32_t sc) {
    if (sc >= 4 && sc <= 29) return int('A' + (sc - 4));
    if (sc >= 30 && sc <= 38) return int('1' + (sc - 30));
    if (sc == 39) return '0';
    if (sc == 40) return 0x0D;  // VK_RETURN
    if (sc == 41) return 0x1B;  // VK_ESCAPE
    if (sc == 42) return 0x08;
    if (sc == 43) return 0x09;
    if (sc == 44) return 0x20;
    switch (sc) {
    case 45: return 0xBD;  // VK_OEM_MINUS
    case 46: return 0xBB;  // VK_OEM_PLUS
    case 47: return 0xDB;  // VK_OEM_4
    case 48: return 0xDD;  // VK_OEM_6
    case 49: return 0xDC;  // VK_OEM_5
    case 51: return 0xBA;  // VK_OEM_1
    case 52: return 0xDE;  // VK_OEM_7
    case 53: return 0xC0;  // VK_OEM_3
    case 54: return 0xBC;  // VK_OEM_COMMA
    case 55: return 0xBE;  // VK_OEM_PERIOD
    case 56: return 0xBF;  // VK_OEM_2
    case 57: return 0x14;  // VK_CAPITAL
    case 58: case 59: case 60: case 61: case 62: case 63:
    case 64: case 65: case 66: case 67: case 68: case 69:
        return 0x70 + int(sc - 58);  // VK_F1..VK_F12
    case 70: return 0x2C;
    case 71: return 0x91;
    case 72: return 0x13;
    case 73: return 0x2D;
    case 74: return 0x24;
    case 75: return 0x21;
    case 76: return 0x2E;
    case 77: return 0x23;
    case 78: return 0x22;
    case 79: return 0x27;
    case 80: return 0x25;
    case 81: return 0x28;
    case 82: return 0x26;
    case 83: return 0x90;
    case 84: return 0x6F;
    case 85: return 0x6A;
    case 86: return 0x6D;
    case 87: return 0x6B;
    case 88: return 0x0D;
    case 89: return 0x61;  // VK_NUMPAD1
    case 90: return 0x62;
    case 91: return 0x63;
    case 92: return 0x64;
    case 93: return 0x65;
    case 94: return 0x66;
    case 95: return 0x67;
    case 96: return 0x68;
    case 97: return 0x69;  // VK_NUMPAD9
    case 98: return 0x60;  // VK_NUMPAD0
    case 99: return 0x6E;
    case 100: return 0xE2;  // VK_OEM_102
    case 103: return 0x92;
    case 118: return 0x5D;
    case 224: return 0xA2;
    case 225: return 0xA0;
    case 226: return 0xA4;
    case 227: return 0x5B;
    case 228: return 0xA3;
    case 229: return 0xA1;
    case 230: return 0xA5;
    case 231: return 0x5C;
    default: return 0;
    }
}

uint32_t key_scancode_from_windows_vk(int vk) {
    if (vk <= 0 || vk >= 256) return 0;
    static const std::vector<uint32_t> table = [] {
        // Prefer the main key over keypad alternates (both map to VK_RETURN etc.).
        std::vector<uint32_t> out(256, 0);
        for (uint32_t sc = 4; sc < 232; sc++) {
            const int v = key_scancode_windows_vk(sc);
            if (v > 0 && v < 256 && out[size_t(v)] == 0) out[size_t(v)] = sc;
        }
        return out;
    }();
    return table[size_t(vk)];
}

const char* pad_control_name(PadControl c) {
    const PadInfo* i = find_pad_control(c);
    return i ? i->name : "NONE";
}

const char* pad_control_display(PadControl c) {
    const PadInfo* i = find_pad_control(c);
    return i ? i->display : "Sin asignar";
}

bool pad_control_parse(const char* name, PadControl* out) {
    if (!name || !out) return false;
    if (std::strcmp(name, "NONE") == 0) {
        *out = PadControl::Count;
        return true;
    }
    for (const PadInfo& i : kPadControls)
        if (std::strcmp(name, i.name) == 0) {
            *out = i.c;
            return true;
        }
    return false;
}

void gamepad_reset_defaults() {
    std::lock_guard lk(g_keymap_mutex);
    set_pad_defaults_locked();
    bump_keymap_generation();
}

bool gamepad_load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    PadControl parsed[kKeyActionCount];
    for (PadControl& p : parsed) p = PadControl::Count;
    bool any = false;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string a = trim(line.substr(0, eq)), c = trim(line.substr(eq + 1));
        KeyAction act = KeyAction::Count;
        for (int k = 0; k < int(KeyAction::Count); k++) {
            KeyAction cand = KeyAction(k);
            if (a == key_action_name(cand)) {
                act = cand;
                break;
            }
        }
        PadControl ctl;
        if (act == KeyAction::Count || !pad_control_parse(c.c_str(), &ctl)) continue;
        // A physical control can only drive one action.
        if (ctl != PadControl::Count)
            for (PadControl& p : parsed)
                if (p == ctl) p = PadControl::Count;
        parsed[size_t(act)] = ctl;
        any = true;
    }
    if (!any) return false;
    {
        std::lock_guard lk(g_keymap_mutex);
        for (size_t i = 0; i < kKeyActionCount; i++) g_pad_map[i] = parsed[i];
        bump_keymap_generation();
    }
    return true;
}

bool gamepad_save(const std::string& path) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# P4AU PC gamepad map: <action>=<control>. Edited in-game: Opciones -> Ajustes de botones.\n";
    f << "# Controls: NONE A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN L3 R3\n";
    std::lock_guard lk(g_keymap_mutex);
    for (int k = 0; k < int(KeyAction::Count); k++) {
        KeyAction a = KeyAction(k);
        f << key_action_name(a) << '=' << pad_control_name(g_pad_map[k]) << '\n';
    }
    return f.good();
}

PadControl gamepad_binding(KeyAction a) {
    if (int(a) < 0 || size_t(a) >= kKeyActionCount) return PadControl::Count;
    std::lock_guard lk(g_keymap_mutex);
    return g_pad_map[size_t(a)];
}

bool gamepad_assign(KeyAction a, PadControl c) {
    if (int(a) < 0 || size_t(a) >= kKeyActionCount) return false;
    if (int(c) < 0 || size_t(c) > kPadControlCount) return false;
    std::lock_guard lk(g_keymap_mutex);
    const size_t slot = size_t(a);
    if (c == PadControl::Count) {
        g_pad_map[slot] = PadControl::Count;
    } else {
        for (size_t i = 0; i < kKeyActionCount; i++)
            if (i != slot && g_pad_map[i] == c) g_pad_map[i] = PadControl::Count;
        g_pad_map[slot] = c;
    }
    bump_keymap_generation();
    return true;
}

void gamepad_unbind(KeyAction a) {
    if (int(a) < 0 || size_t(a) >= kKeyActionCount) return;
    std::lock_guard lk(g_keymap_mutex);
    g_pad_map[size_t(a)] = PadControl::Count;
    bump_keymap_generation();
}

bool gamepad_bind_for_control(PadControl c, KeyBind* out) {
    if (c == PadControl::Count) return false;
    std::lock_guard lk(g_keymap_mutex);
    for (int k = 0; k < int(KeyAction::Count); k++) {
        if (g_pad_map[k] == c) {
            if (out) *out = key_action_bind(KeyAction(k));
            return true;
        }
    }
    return false;
}

int gamepad_slot() {
    const int s = g_gamepad_slot.load(std::memory_order_relaxed);
    return s == 1 ? 1 : 2;
}

int keyboard_slot() { return 3 - gamepad_slot(); }

void set_gamepad_slot(int slot) {
    const int s = slot == 1 ? 1 : 2;
    if (g_gamepad_slot.exchange(s, std::memory_order_relaxed) != s) bump_keymap_generation();
}

void controls_load(const std::string& data_root) {
    keymap_reset_defaults();
    if (!keymap_load(data_root + "/keymap.txt")) keymap_save(data_root + "/keymap.txt");
    macro_reset_defaults();
    if (!macro_load(data_root + "/macros.txt")) macro_save(data_root + "/macros.txt");
    gamepad_reset_defaults();
    if (!gamepad_load(data_root + "/gamepad.txt")) gamepad_save(data_root + "/gamepad.txt");
    int slot = 2;
    {
        std::ifstream f(data_root + "/controls.txt");
        std::string line;
        while (std::getline(f, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            if (trim(line.substr(0, eq)) == "gamepad_slot") {
                int v = std::atoi(trim(line.substr(eq + 1)).c_str());
                if (v == 1 || v == 2) slot = v;
            }
        }
    }
    set_gamepad_slot(slot);
    controls_save(data_root);
}

bool controls_save(const std::string& data_root) {
    bool ok = keymap_save(data_root + "/keymap.txt");
    ok = macro_save(data_root + "/macros.txt") && ok;
    ok = gamepad_save(data_root + "/gamepad.txt") && ok;
    std::ofstream f(data_root + "/controls.txt", std::ios::trunc);
    if (!f) return false;
    f << "# P4AU PC control routing.\n";
    f << "# The keyboard takes the other player slot; defaults: keyboard J1, controller J2.\n";
    f << "gamepad_slot=" << gamepad_slot() << '\n';
    return f.good() && ok;
}

void controls_reset_defaults() {
    keymap_reset_defaults();
    macro_reset_defaults();
    gamepad_reset_defaults();
    set_gamepad_slot(2);
}

uint64_t controls_generation() { return keymap_generation(); }

}  // namespace nx
