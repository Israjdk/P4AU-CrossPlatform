#if defined(_WIN32)
#include "win_menu.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <nx/runtime.h>

#include "keymap.h"

namespace nx::winmenu {

namespace {

struct Entry {
    int vk = 0;
    KeyBind bind;
};

struct VkInfo {
    int vk;
    const char* name;
    const char* display;
};

const VkInfo kVks[] = {
    {'A', "A", "A"}, {'B', "B", "B"}, {'C', "C", "C"}, {'D', "D", "D"}, {'E', "E", "E"},
    {'F', "F", "F"}, {'G', "G", "G"}, {'H', "H", "H"}, {'I', "I", "I"}, {'J', "J", "J"},
    {'K', "K", "K"}, {'L', "L", "L"}, {'M', "M", "M"}, {'N', "N", "N"}, {'O', "O", "O"},
    {'P', "P", "P"}, {'Q', "Q", "Q"}, {'R', "R", "R"}, {'S', "S", "S"}, {'T', "T", "T"},
    {'U', "U", "U"}, {'V', "V", "V"}, {'W', "W", "W"}, {'X', "X", "X"}, {'Y', "Y", "Y"},
    {'Z', "Z", "Z"}, {'0', "0", "0"}, {'1', "1", "1"}, {'2', "2", "2"}, {'3', "3", "3"},
    {'4', "4", "4"}, {'5', "5", "5"}, {'6', "6", "6"}, {'7', "7", "7"}, {'8', "8", "8"},
    {'9', "9", "9"},
    {VK_SPACE, "SPACE", "Space"}, {VK_RETURN, "RETURN", "Enter"}, {VK_ESCAPE, "ESCAPE", "Esc"},
    {VK_BACK, "BACKSPACE", "Backspace"}, {VK_TAB, "TAB", "Tab"}, {VK_LSHIFT, "LSHIFT", "Left Shift"},
    {VK_RSHIFT, "RSHIFT", "Right Shift"}, {VK_LCONTROL, "LCTRL", "Left Ctrl"},
    {VK_RCONTROL, "RCTRL", "Right Ctrl"}, {VK_LMENU, "LALT", "Left Alt"}, {VK_RMENU, "RALT", "Right Alt"},
    {VK_LEFT, "LEFT", "Left"}, {VK_UP, "UP", "Up"}, {VK_RIGHT, "RIGHT", "Right"}, {VK_DOWN, "DOWN", "Down"},
    {VK_INSERT, "INSERT", "Insert"}, {VK_DELETE, "DELETE", "Delete"}, {VK_HOME, "HOME", "Home"},
    {VK_END, "END", "End"}, {VK_PRIOR, "PAGEUP", "Page Up"}, {VK_NEXT, "PAGEDOWN", "Page Down"},
    {VK_CAPITAL, "CAPSLOCK", "Caps Lock"}, {VK_NUMLOCK, "NUMLOCK", "Num Lock"},
    {VK_SCROLL, "SCROLLLOCK", "Scroll Lock"}, {VK_PAUSE, "PAUSE", "Pause"},
    {VK_SNAPSHOT, "PRINTSCREEN", "Print Screen"}, {VK_APPS, "MENU", "Menu"},
    {VK_NUMPAD0, "KP_0", "Keypad 0"}, {VK_NUMPAD1, "KP_1", "Keypad 1"}, {VK_NUMPAD2, "KP_2", "Keypad 2"},
    {VK_NUMPAD3, "KP_3", "Keypad 3"}, {VK_NUMPAD4, "KP_4", "Keypad 4"}, {VK_NUMPAD5, "KP_5", "Keypad 5"},
    {VK_NUMPAD6, "KP_6", "Keypad 6"}, {VK_NUMPAD7, "KP_7", "Keypad 7"}, {VK_NUMPAD8, "KP_8", "Keypad 8"},
    {VK_NUMPAD9, "KP_9", "Keypad 9"}, {VK_MULTIPLY, "KP_MULTIPLY", "Keypad *"},
    {VK_ADD, "KP_PLUS", "Keypad +"}, {VK_SUBTRACT, "KP_MINUS", "Keypad -"},
    {VK_DECIMAL, "KP_PERIOD", "Keypad ."}, {VK_DIVIDE, "KP_DIVIDE", "Keypad /"},
    {VK_OEM_1, "SEMICOLON", ";"}, {VK_OEM_PLUS, "EQUALS", "="}, {VK_OEM_COMMA, "COMMA", ","},
    {VK_OEM_MINUS, "MINUS", "-"}, {VK_OEM_PERIOD, "PERIOD", "."}, {VK_OEM_2, "SLASH", "/"},
    {VK_OEM_3, "GRAVE", "`"}, {VK_OEM_4, "LBRACKET", "["}, {VK_OEM_5, "BACKSLASH", "\\"},
    {VK_OEM_6, "RBRACKET", "]"}, {VK_OEM_7, "APOSTROPHE", "'"},
    {VK_F1, "F1", "F1"}, {VK_F2, "F2", "F2"}, {VK_F3, "F3", "F3"}, {VK_F4, "F4", "F4"},
    {VK_F5, "F5", "F5"}, {VK_F6, "F6", "F6"}, {VK_F7, "F7", "F7"}, {VK_F8, "F8", "F8"},
    {VK_F9, "F9", "F9"}, {VK_F10, "F10", "F10"}, {VK_F11, "F11", "F11"}, {VK_F12, "F12", "F12"},
};

const VkInfo* vk_info(int vk) {
    for (const auto& v : kVks)
        if (v.vk == vk) return &v;
    return nullptr;
}

std::string vk_name(int vk) {
    if (const VkInfo* i = vk_info(vk)) return i->name;
    char b[24];
    std::snprintf(b, sizeof b, "VK_%02X", vk & 0xFF);
    return b;
}

std::string vk_display(int vk) {
    if (const VkInfo* i = vk_info(vk)) return i->display;
    return vk_name(vk);
}

bool vk_parse(const std::string& name, int* out) {
    for (const auto& v : kVks)
        if (name == v.name) {
            *out = v.vk;
            return true;
        }
    if (name.rfind("VK_", 0) == 0) {
        char* end = nullptr;
        long v = std::strtol(name.c_str() + 3, &end, 16);
        if (end && *end == 0 && v > 0 && v < 256) {
            *out = int(v);
            return true;
        }
    }
    return false;
}

const char* action_display(KeyAction a) { return key_action_display(a); }

bool action_from_name(const std::string& name, KeyAction* out) {
    for (int k = 0; k < int(KeyAction::Count); k++) {
        KeyAction a = KeyAction(k);
        if (name == key_action_name(a)) {
            *out = a;
            return true;
        }
    }
    return false;
}

bool action_from_bind(const KeyBind& b, KeyAction* out) {
    for (int k = 0; k < int(KeyAction::Count); k++) {
        KeyAction a = KeyAction(k);
        if (key_action_bind(a) == b) {
            *out = a;
            return true;
        }
    }
    return false;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) e--;
    return s.substr(b, e - b);
}

std::mutex g_mtx;
bool g_loaded = false;
std::vector<Entry> g_keys[2];
std::atomic<int> g_layout{0};  // 0 Nintendo, 1 Xbox/PC
std::atomic<bool> g_visible{false};

void add_defaults(std::vector<Entry>& v, int player) {
    v.clear();
    if (player == 1) return;  // P2 keyboard starts empty; configure it from the F1 menu
    auto add = [&](KeyAction a, int vk) { v.push_back({vk, key_action_bind(a)}); };
    add(KeyAction::Left, VK_LEFT);
    add(KeyAction::Left, 'A');
    add(KeyAction::Right, VK_RIGHT);
    add(KeyAction::Right, 'D');
    add(KeyAction::Up, VK_UP);
    add(KeyAction::Up, 'W');
    add(KeyAction::Down, VK_DOWN);
    add(KeyAction::Down, 'S');
    add(KeyAction::A, VK_SPACE);
    add(KeyAction::B, VK_LSHIFT);
    add(KeyAction::B, VK_RSHIFT);
    add(KeyAction::X, 'J');
    add(KeyAction::Y, 'K');
    add(KeyAction::L, 'Q');
    add(KeyAction::R, 'E');
    add(KeyAction::ZL, 'Z');
    add(KeyAction::ZR, 'C');
    add(KeyAction::Plus, VK_RETURN);
    add(KeyAction::Minus, VK_ESCAPE);
}

bool load_map(const std::string& path, int player) {
    std::ifstream f(path);
    if (!f) return false;
    std::vector<Entry> parsed;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), a = trim(line.substr(eq + 1));
        int vk = 0;
        KeyAction act;
        if (!vk_parse(k, &vk) || !action_from_name(a, &act)) continue;
        KeyBind b = key_action_bind(act);
        parsed.erase(std::remove_if(parsed.begin(), parsed.end(),
                                    [vk, b](const Entry& e) { return e.vk == vk || e.bind == b; }),
                     parsed.end());
        parsed.push_back({vk, b});
    }
    if (parsed.empty()) return false;
    g_keys[player] = std::move(parsed);
    return true;
}

bool save_map(const std::string& path, int player) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "# P4AU Windows keymap" << (player ? " P2" : " P1") << ": <key>=<action>\n";
    f << "# Actions: A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN STICK_LEFT STICK_UP STICK_RIGHT STICK_DOWN L3 R3\n";
    for (const Entry& e : g_keys[player]) {
        KeyAction a;
        if (!action_from_bind(e.bind, &a)) continue;
        f << vk_name(e.vk) << '=' << key_action_name(a) << '\n';
    }
    return f.good();
}

void load_gamepad(const std::string& path) {
    std::ifstream f(path);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line == "xbox" || line == "layout=xbox" || line == "layout = xbox") g_layout = 1;
        else if (line == "nintendo" || line == "layout=nintendo" || line == "layout = nintendo") g_layout = 0;
    }
}

void save_gamepad(const std::string& path) {
    std::ofstream f(path, std::ios::trunc);
    if (f) f << (g_layout.load() ? "xbox" : "nintendo") << '\n';
}

std::string map_path(int player) {
    return nx::plat::data_root() + (player ? "/keymap2_win.txt" : "/keymap_win.txt");
}

std::string gamepad_path() { return nx::plat::data_root() + "/gamepad_win.txt"; }

// ---- native menu window ----------------------------------------------------------------------------------------

constexpr int kW = 940, kH = 660;
const COLORREF kBg = RGB(18, 18, 24), kPanel = RGB(28, 28, 38), kPanelHi = RGB(42, 42, 58),
               kBorder = RGB(60, 60, 82), kText = RGB(233, 233, 242), kDim = RGB(154, 154, 176),
               kAccent = RGB(255, 210, 74), kGood = RGB(127, 224, 138), kBad = RGB(232, 106, 106),
               kDark = RGB(16, 16, 20);

struct Hit {
    RECT r;
    int id;
};

HWND g_menu = nullptr;
HWND g_game = nullptr;
HFONT g_font = nullptr, g_font_b = nullptr, g_font_s = nullptr;
std::vector<Hit> g_hits;
int g_tab = 0;      // 0 keys P1, 1 keys P2, 2 gamepad
int g_capture = -1;
std::string g_status;

enum {
    kIdTabKeys = 1,
    kIdTabKeys2 = 2,
    kIdTabPad = 3,
    kIdPadLayout = 4,
    kIdDefaults = 5,
    kIdReload = 6,
    kIdClose = 7,
    kIdActionBase = 100,
};

std::wstring ws(const std::string& s) { return std::wstring(s.begin(), s.end()); }

std::string keys_text(int player, KeyAction a) {
    KeyBind b = key_action_bind(a);
    std::string out;
    for (const Entry& e : g_keys[player]) {
        if (!(e.bind == b)) continue;
        if (!out.empty()) out += ", ";
        out += vk_display(e.vk);
    }
    return out.empty() ? "(sin tecla)" : out;
}

void fill_rect(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void box(HDC dc, int x, int y, int w, int h, COLORREF c) {
    RECT r{x, y, x + w, y + h};
    HBRUSH old = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HPEN op = (HPEN)SelectObject(dc, p);
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, op);
    DeleteObject(p);
    SelectObject(dc, old);
}

void draw_text(HDC dc, int x, int y, int w, int h, const std::string& s, COLORREF c, HFONT font,
               UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    RECT r{x, y, x + w, y + h};
    HFONT old = (HFONT)SelectObject(dc, font ? font : g_font);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, ws(s).c_str(), -1, &r, flags);
    SelectObject(dc, old);
}

void add_hit(int x, int y, int w, int h, int id) {
    g_hits.push_back({RECT{x, y, x + w, y + h}, id});
}

void paint(HDC target) {
    g_hits.clear();
    fill_rect(target, 0, 0, kW, kH, kBg);
    draw_text(target, 20, 12, 600, 34, "P4AU - CONFIGURACION", kAccent, g_font_b);
    draw_text(target, kW - 200, 18, 180, 24, "F1 cierra el menu", kDim, g_font_s,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Tabs
    struct Tab { int id, x, w; const char* label; };
    const Tab tabs[] = {
        {kIdTabKeys, 20, 180, "TECLADO P1"},
        {kIdTabKeys2, 208, 180, "TECLADO P2"},
        {kIdTabPad, 396, 140, "MANDO"},
    };
    for (const auto& t : tabs) {
        bool active = (g_tab == 0 && t.id == kIdTabKeys) || (g_tab == 1 && t.id == kIdTabKeys2) ||
                      (g_tab == 2 && t.id == kIdTabPad);
        fill_rect(target, t.x, 56, t.w, 36, active ? kAccent : kPanel);
        box(target, t.x, 56, t.w, 36, active ? kAccent : kBorder);
        draw_text(target, t.x, 56, t.w, 36, t.label, active ? kDark : kDim, g_font,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        add_hit(t.x, 56, t.w, 36, t.id);
    }

    if (g_tab == 0 || g_tab == 1) {
        const int player = g_tab;
        const int rows = (int(KeyAction::Count) + 1) / 2;
        for (int i = 0; i < int(KeyAction::Count); i++) {
            KeyAction a = KeyAction(i);
            bool capture = (g_capture == i);
            int x = (i / rows) ? 480 : 20;
            int y = 112 + (i % rows) * 42;
            int w = 440, h = 36;
            fill_rect(target, x, y, w, h, kPanel);
            box(target, x, y, w, h, capture ? kAccent : kBorder);
            draw_text(target, x + 12, y, 130, h, action_display(a), kText, g_font);
            if (capture) {
                draw_text(target, x + 145, y, w - 230, h, "Pulsa una tecla... (ESC cancela)", kAccent, g_font_s);
            } else {
                std::string kt = keys_text(player, a);
                bool none = kt == "(sin tecla)";
                draw_text(target, x + 145, y, w - 230, h, kt, none ? kBad : kDim, g_font_s);
            }
            fill_rect(target, x + w - 92, y + 6, 80, h - 12, capture ? kAccent : kPanelHi);
            box(target, x + w - 92, y + 6, 80, h - 12, capture ? kAccent : kBorder);
            draw_text(target, x + w - 92, y + 6, 80, h - 12, capture ? "..." : "CAMBIAR", capture ? kDark : kText,
                      g_font_s, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            add_hit(x, y, w, h, kIdActionBase + i);
        }
        draw_text(target, 20, 540, 500, 24,
                  g_tab == 0 ? "Mapa guardado en keymap_win.txt" : "Mapa guardado en keymap2_win.txt",
                  kDim, g_font_s);
    } else {
        draw_text(target, 20, 112, 900, 34, "CONTROLES XINPUT (hasta 2 mandos: P1 = XInput 0, P2 = XInput 1)", kText,
                  g_font_b);
        draw_text(target, 20, 156, 900, 26,
                  "Sticks y cruceta: movimiento / direcciones. Gatillos: ZL/ZR. L3/R3: clic en los sticks.",
                  kDim, g_font);
        draw_text(target, 20, 188, 900, 26, "Start = +, Back = -, LB/RB = L/R. El mando siempre funciona; el teclado",
                  kDim, g_font);
        draw_text(target, 20, 216, 900, 26, "se configura en las pestanas TECLADO P1 / TECLADO P2.", kDim, g_font);
        bool xbox = g_layout.load() == 1;
        fill_rect(target, 20, 270, 900, 76, kPanel);
        box(target, 20, 270, 900, 76, kBorder);
        draw_text(target, 40, 278, 620, 28, "LAYOUT DE MANDO", kDim, g_font_s);
        draw_text(target, 40, 304, 620, 30,
                  xbox ? "XBOX / PC: A=A, B=B, X=X, Y=Y (botones directos)"
                       : "NINTENDO: B=A, A=B, Y=X, X=Y (intercambia A/B y X/Y)",
                  kText, g_font);
        fill_rect(target, 700, 286, 200, 44, kAccent);
        box(target, 700, 286, 200, 44, kAccent);
        draw_text(target, 700, 286, 200, 44, xbox ? "CAMBIAR A NINTENDO" : "CAMBIAR A XBOX/PC", kDark, g_font,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        add_hit(700, 286, 200, 44, kIdPadLayout);
        draw_text(target, 20, 378, 900, 28,
                  "El layout se guarda al instante en gamepad_win.txt y se aplica en el siguiente frame.", kDim,
                  g_font_s);
        draw_text(target, 20, 420, 900, 28,
                  "Nota: el juego usa los botones de Switch; en un mando Xbox el layout Nintendo mantiene la posicion",
                  kDim, g_font_s);
        draw_text(target, 20, 446, 900, 28,
                  "de los botones de un mando de Switch (A derecha, B abajo).", kDim, g_font_s);
    }

    // Bottom buttons and status
    fill_rect(target, 0, kH - 72, kW, 72, kPanel);
    fill_rect(target, 20, 556, 190, 38, kPanelHi);
    box(target, 20, 556, 190, 38, kBorder);
    draw_text(target, 20, 556, 190, 38, "POR DEFECTO", kText, g_font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    add_hit(20, 556, 190, 38, kIdDefaults);
    fill_rect(target, 220, 556, 160, 38, kPanelHi);
    box(target, 220, 556, 160, 38, kBorder);
    draw_text(target, 220, 556, 160, 38, "RECARGAR", kText, g_font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    add_hit(220, 556, 160, 38, kIdReload);
    fill_rect(target, kW - 170, 556, 150, 38, kPanelHi);
    box(target, kW - 170, 556, 150, 38, kBorder);
    draw_text(target, kW - 170, 556, 150, 38, "CERRAR", kText, g_font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    add_hit(kW - 170, 556, 150, 38, kIdClose);

    const std::string msg = g_status.empty()
                                ? "Los cambios se guardan al instante. F1 cierra el menu."
                                : g_status;
    draw_text(target, 20, 612, 900, 28, msg, kGood, g_font_s);
}

void set_status(const std::string& s) {
    g_status = s;
    if (g_menu) InvalidateRect(g_menu, nullptr, FALSE);
}

void refresh() {
    if (g_menu) InvalidateRect(g_menu, nullptr, FALSE);
}

void assign_capture(int vk) {
    if (g_capture < 0 || (g_tab != 0 && g_tab != 1)) return;
    KeyAction a = KeyAction(g_capture);
    KeyBind b = key_action_bind(a);
    {
        std::lock_guard lk(g_mtx);
        auto& v = g_keys[g_tab];
        v.erase(std::remove_if(v.begin(), v.end(),
                               [vk, b](const Entry& e) { return e.vk == vk || e.bind == b; }),
                v.end());
        v.push_back({vk, b});
        save_map(map_path(g_tab), g_tab);
    }
    std::string msg = std::string(action_display(a)) + " -> " + vk_display(vk);
    g_capture = -1;
    set_status(msg);
}

void hide_menu() {
    if (!g_visible.exchange(false)) return;
    g_capture = -1;
    if (g_menu) ShowWindow(g_menu, SW_HIDE);
    if (g_game) SetForegroundWindow(g_game);
    nx::log("win_menu: close");
}

LRESULT CALLBACK menu_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CREATE: {
            HDC dc = GetDC(h);
            int dpi = GetDeviceCaps(dc, LOGPIXELSY);
            ReleaseDC(h, dc);
            auto make_font = [&](int px, int weight) {
                return CreateFontW(-MulDiv(px, dpi, 96), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                   L"Segoe UI");
            };
            g_font = make_font(15, FW_NORMAL);
            g_font_b = make_font(20, FW_BOLD);
            g_font_s = make_font(12, FW_NORMAL);
            return 0;
        }
        case WM_DESTROY:
            if (g_font) DeleteObject(g_font), g_font = nullptr;
            if (g_font_b) DeleteObject(g_font_b), g_font_b = nullptr;
            if (g_font_s) DeleteObject(g_font_s), g_font_s = nullptr;
            g_menu = nullptr;
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, kW, kH);
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            paint(mem);
            BitBlt(dc, 0, 0, kW, kH, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            int x = int(short(LOWORD(l))), y = int(short(HIWORD(l)));
            int hit = 0;
            for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it) {
                if (x >= it->r.left && x < it->r.right && y >= it->r.top && y < it->r.bottom) {
                    hit = it->id;
                    break;
                }
            }
            if (!hit) return 0;
            if (hit == kIdTabKeys) { g_tab = 0; g_capture = -1; refresh(); return 0; }
            if (hit == kIdTabKeys2) { g_tab = 1; g_capture = -1; refresh(); return 0; }
            if (hit == kIdTabPad) { g_tab = 2; g_capture = -1; refresh(); return 0; }
            if (hit == kIdPadLayout) {
                g_layout = g_layout.load() ? 0 : 1;
                std::lock_guard lk(g_mtx);
                save_gamepad(gamepad_path());
                set_status(g_layout.load() ? "Layout Xbox/PC guardado" : "Layout Nintendo guardado");
                return 0;
            }
            if (hit == kIdDefaults) {
                {
                    std::lock_guard lk(g_mtx);
                    if (g_tab == 0) add_defaults(g_keys[0], 0);
                    else if (g_tab == 1) add_defaults(g_keys[1], 1);
                    else g_layout = 0;
                    if (g_tab == 0) save_map(map_path(0), 0);
                    else if (g_tab == 1) save_map(map_path(1), 1);
                    else save_gamepad(gamepad_path());
                }
                g_capture = -1;
                set_status("Valores por defecto restaurados");
                return 0;
            }
            if (hit == kIdReload) {
                {
                    std::lock_guard lk(g_mtx);
                    if (g_tab == 0) { add_defaults(g_keys[0], 0); load_map(map_path(0), 0); }
                    else if (g_tab == 1) { add_defaults(g_keys[1], 1); load_map(map_path(1), 1); }
                    else { g_layout = 0; load_gamepad(gamepad_path()); }
                }
                g_capture = -1;
                set_status("Configuracion recargada");
                return 0;
            }
            if (hit == kIdClose) { hide_menu(); return 0; }
            if (hit >= kIdActionBase && hit < kIdActionBase + int(KeyAction::Count) && (g_tab == 0 || g_tab == 1)) {
                g_capture = hit - kIdActionBase;
                set_status(std::string("Pulsa una tecla para ") +
                           action_display(KeyAction(g_capture)) + " (ESC cancela)");
                return 0;
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (w == VK_F1) {
                if (!(l & 0x40000000)) hide_menu();  // ignore key repeat
                return 0;
            }
            if (g_capture >= 0) {
                if (w == VK_ESCAPE) {
                    g_capture = -1;
                    set_status("Asignacion cancelada");
                    return 0;
                }
                if (l & 0x40000000) return 0;  // key repeat
                UINT sc = UINT((l >> 16) & 0xFF);
                UINT vk = MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX);
                if (!vk) vk = UINT(w);
                if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
                    // MapVirtualKeyEx resolves left/right for modifiers; keep the fallback if it failed.
                    if (vk == VK_SHIFT) vk = VK_LSHIFT;
                    else if (vk == VK_CONTROL) vk = VK_LCONTROL;
                    else if (vk == VK_MENU) vk = VK_LMENU;
                }
                if (vk > 0 && vk < 256) assign_capture(int(vk));
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            hide_menu();
            return 0;
        case WM_COMMAND:
        default:
            return DefWindowProcW(h, msg, w, l);
    }
}

void create_menu_window() {
    if (g_menu) return;
    static bool registered = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!registered) {
        registered = true;
        WNDCLASSW wc{};
        wc.lpfnWndProc = menu_wndproc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"P4AUConfigMenuWin";
        RegisterClassW(&wc);
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT r{0, 0, kW, kH};
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    g_menu = CreateWindowExW(0, L"P4AUConfigMenuWin", L"P4AU - Configuracion (F1)", style, std::max(0, x),
                             std::max(0, y), w, h, nullptr, nullptr, hi, nullptr);
    if (!g_menu) nx::log("win_menu: CreateWindow failed (%lu)", GetLastError());
}

}  // namespace

void init() {
    std::lock_guard lk(g_mtx);
    if (g_loaded) return;
    g_loaded = true;
    add_defaults(g_keys[0], 0);
    add_defaults(g_keys[1], 1);
    load_map(map_path(0), 0);
    load_map(map_path(1), 1);
    load_gamepad(gamepad_path());
    nx::log("win_menu: loaded keymap_win.txt (%zu), keymap2_win.txt (%zu), gamepad=%s", g_keys[0].size(),
            g_keys[1].size(), g_layout.load() ? "xbox" : "nintendo");
}

void toggle(void* game_hwnd) {
    init();
    if (game_hwnd) g_game = static_cast<HWND>(game_hwnd);
    if (g_visible.load()) {
        hide_menu();
        return;
    }
    create_menu_window();
    if (!g_menu) return;
    g_visible = true;
    g_capture = -1;
    std::string name = g_tab == 0 ? "TECLADO P1" : (g_tab == 1 ? "TECLADO P2" : "MANDO");
    set_status("Configuracion abierta: " + name + ". F1 cierra.");
    ShowWindow(g_menu, SW_SHOW);
    SetForegroundWindow(g_menu);
    SetFocus(g_menu);
    InvalidateRect(g_menu, nullptr, FALSE);
    nx::log("win_menu: open");
}

void close() { hide_menu(); }

bool visible() { return g_visible.load(); }

int gamepad_layout() { return g_layout.load(); }

void apply_keyboard(int player, nx::plat::PadState& p, bool (*is_down)(int vk)) {
    if (player < 0 || player > 1 || !is_down) return;
    init();
    std::lock_guard lk(g_mtx);
    for (const Entry& e : g_keys[player]) {
        if (!is_down(e.vk)) continue;
        p.buttons |= e.bind.bit;
        if (e.bind.axis == 1) p.lx = e.bind.value;
        else if (e.bind.axis == 2) p.ly = e.bind.value;
    }
}

}  // namespace nx::winmenu
#endif  // _WIN32
