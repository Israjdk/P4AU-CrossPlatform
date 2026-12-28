#include "controller_icons.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__linux__)
#include "keymap.h"
#endif

namespace nx::plat {

namespace {

constexpr uint32_t kCell = 28;
constexpr uint32_t kCols = 18;

bool contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return false;
    std::string h(haystack), n(needle);
    for (char& c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

uint64_t fnv1a(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

uint64_t cell_hash(const uint8_t* rgba, uint32_t stride, int c, int r) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t y = 0; y < kCell; y++) {
        const uint8_t* row = rgba + size_t(r * kCell + y) * stride + size_t(c * kCell) * 4;
        for (uint32_t i = 0; i < kCell * 4; i++) h = (h ^ row[i]) * 0x100000001b3ull;
    }
    return h;
}

// FNV-1a of the original Switch icon cells (from P4AU Switch 1.0.2), so another 512x1024 texture is never touched.
constexpr uint64_t kSigSwitchA = 0xa6a5b702bb2512d1ull;  // row 31, col 5
constexpr uint64_t kSigLogoA = 0x841b29e10d853551ull;    // row 16, col 0

void copy_cell(uint8_t* rgba, uint32_t stride, int sc, int sr, int dc, int dr) {
    for (uint32_t y = 0; y < kCell; y++) {
        const uint8_t* src = rgba + size_t(sr * kCell + y) * stride + size_t(sc * kCell) * 4;
        uint8_t* dst = rgba + size_t(dr * kCell + y) * stride + size_t(dc * kCell) * 4;
        std::memcpy(dst, src, kCell * 4);
    }
}

void clear_cell(uint8_t* rgba, uint32_t stride, int c, int r) {
    for (uint32_t y = 0; y < kCell; y++)
        std::memset(rgba + size_t(r * kCell + y) * stride + size_t(c * kCell) * 4, 0, kCell * 4);
}

void px(uint8_t* rgba, uint32_t stride, int bx, int by, int x, int y, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    if (x < 0 || y < 0 || x >= int(kCell) || y >= int(kCell)) return;
    uint8_t* p = rgba + size_t(by + y) * stride + size_t(bx + x) * 4;
    p[0] = cr, p[1] = cg, p[2] = cb, p[3] = ca;
}

void rect_fill(uint8_t* rgba, uint32_t stride, int bx, int by, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g,
               uint8_t b, uint8_t a) {
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) px(rgba, stride, bx, by, x, y, r, g, b, a);
}

void rect_outline(uint8_t* rgba, uint32_t stride, int bx, int by, int x0, int y0, int x1, int y1, int t, uint8_t r,
                  uint8_t g, uint8_t b, uint8_t a) {
    rect_fill(rgba, stride, bx, by, x0, y0, x1, y0 + t - 1, r, g, b, a);
    rect_fill(rgba, stride, bx, by, x0, y1 - t + 1, x1, y1, r, g, b, a);
    rect_fill(rgba, stride, bx, by, x0, y0, x0 + t - 1, y1, r, g, b, a);
    rect_fill(rgba, stride, bx, by, x1 - t + 1, y0, x1, y1, r, g, b, a);
}

void line(uint8_t* rgba, uint32_t stride, int bx, int by, int x0, int y0, int x1, int y1, int t, uint8_t r, uint8_t g,
          uint8_t b, uint8_t a) {
    int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        rect_fill(rgba, stride, bx, by, x0 - t / 2, y0 - t / 2, x0 + (t - 1) / 2, y0 + (t - 1) / 2, r, g, b, a);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) err += dy, x0 += sx;
        if (e2 <= dx) err += dx, y0 += sy;
    }
}

void circle_outline(uint8_t* rgba, uint32_t stride, int bx, int by, int cx, int cy, int rad, int t, uint8_t r,
                    uint8_t g, uint8_t b, uint8_t a) {
    for (int y = 0; y < int(kCell); y++)
        for (int x = 0; x < int(kCell); x++) {
            float d = std::hypot(float(x - cx), float(y - cy));
            if (d >= float(rad) - float(t) * 0.5f && d <= float(rad) + float(t) * 0.5f - 0.15f)
                px(rgba, stride, bx, by, x, y, r, g, b, a);
        }
}

// Small white glyphs with a dark drop shadow, matching the atlas prompt style.
void draw_cell(uint8_t* rgba, uint32_t stride, int c, int r, int kind) {
    clear_cell(rgba, stride, c, r);
    const int bx = c * int(kCell), by = r * int(kCell);
    auto shapes = [&](int ox, int oy, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
        if (kind == 0) {  // Menu / Start: three horizontal bars
            for (int y : {8, 13, 18}) rect_fill(rgba, stride, bx, by, 6 + ox, y + oy, 21 + ox, y + 1 + oy, cr, cg, cb, ca);
        } else if (kind == 1) {  // View / Back: two overlapping rectangles
            rect_outline(rgba, stride, bx, by, 6 + ox, 6 + oy, 16 + ox, 16 + oy, 2, cr, cg, cb, ca);
            rect_outline(rgba, stride, bx, by, 11 + ox, 11 + oy, 21 + ox, 21 + oy, 2, cr, cg, cb, ca);
        } else {  // Guide / Home: ring with an X
            circle_outline(rgba, stride, bx, by, 14 + ox, 14 + oy, 9, 2, cr, cg, cb, ca);
            line(rgba, stride, bx, by, 9 + ox, 9 + oy, 19 + ox, 19 + oy, 2, cr, cg, cb, ca);
            line(rgba, stride, bx, by, 19 + ox, 9 + oy, 9 + ox, 19 + oy, 2, cr, cg, cb, ca);
        }
    };
    shapes(1, 1, 0, 0, 0, 170);
    shapes(0, 0, 255, 255, 255, 255);
}

struct CellCopy {
    int sc, sr, dc, dr;
};

#if defined(__linux__)
// ---- generated keyboard keycaps (Linux/Android only; no game/PC assets involved) --------------------------------

struct Glyph4x6 {
    char c;
    uint8_t r[6];
};

// 4x6 pixel glyphs: A-Z, 0-9, punctuation and arrow keys. Kept compact so SPACE/SHIFT/ENTER/PRTSC fit in a 28px
// prompt cell.
const Glyph4x6 kGlyphs[] = {
    {' ', {0, 0, 0, 0, 0, 0}},     {'A', {0x6, 0x9, 0x9, 0xF, 0x9, 0x9}},
    {'B', {0xE, 0x9, 0x9, 0xE, 0x9, 0xE}}, {'C', {0x7, 0x8, 0x8, 0x8, 0x8, 0x7}},
    {'D', {0xE, 0x9, 0x9, 0x9, 0x9, 0xE}}, {'E', {0xF, 0x8, 0x8, 0xE, 0x8, 0xF}},
    {'F', {0xF, 0x8, 0x8, 0xE, 0x8, 0x8}}, {'G', {0x7, 0x8, 0x8, 0xB, 0x9, 0x7}},
    {'H', {0x9, 0x9, 0x9, 0xF, 0x9, 0x9}}, {'I', {0xF, 0x6, 0x6, 0x6, 0x6, 0xF}},
    {'J', {0x3, 0x1, 0x1, 0x1, 0x9, 0x6}}, {'K', {0x9, 0xA, 0xC, 0xA, 0x9, 0x9}},
    {'L', {0x8, 0x8, 0x8, 0x8, 0x8, 0xF}}, {'M', {0x9, 0xF, 0xF, 0x9, 0x9, 0x9}},
    {'N', {0x9, 0xD, 0xF, 0xB, 0x9, 0x9}}, {'O', {0x6, 0x9, 0x9, 0x9, 0x9, 0x6}},
    {'P', {0xE, 0x9, 0x9, 0xE, 0x8, 0x8}}, {'Q', {0x6, 0x9, 0x9, 0x9, 0xB, 0x7}},
    {'R', {0xE, 0x9, 0x9, 0xE, 0xA, 0x9}}, {'S', {0x7, 0x8, 0x6, 0x1, 0x1, 0xE}},
    {'T', {0xF, 0x6, 0x6, 0x6, 0x6, 0x6}}, {'U', {0x9, 0x9, 0x9, 0x9, 0x9, 0x6}},
    {'V', {0x9, 0x9, 0x9, 0x9, 0x6, 0x6}}, {'W', {0x9, 0x9, 0x9, 0xF, 0xF, 0x9}},
    {'X', {0x9, 0x9, 0x6, 0x6, 0x9, 0x9}}, {'Y', {0x9, 0x9, 0x6, 0x6, 0x6, 0x6}},
    {'Z', {0xF, 0x1, 0x2, 0x4, 0x8, 0xF}}, {'0', {0x6, 0x9, 0x9, 0x9, 0x9, 0x6}},
    {'1', {0x4, 0xC, 0x4, 0x4, 0x4, 0xE}}, {'2', {0xE, 0x1, 0x1, 0x6, 0x8, 0xF}},
    {'3', {0xE, 0x1, 0x1, 0x6, 0x1, 0xE}}, {'4', {0x2, 0x6, 0xA, 0xF, 0x2, 0x2}},
    {'5', {0xF, 0x8, 0xE, 0x1, 0x1, 0xE}}, {'6', {0x6, 0x8, 0x8, 0xE, 0x9, 0x6}},
    {'7', {0xF, 0x1, 0x2, 0x4, 0x4, 0x4}}, {'8', {0x6, 0x9, 0x6, 0x9, 0x9, 0x6}},
    {'9', {0x6, 0x9, 0x7, 0x1, 0x1, 0x6}}, {'-', {0, 0, 0xF, 0, 0, 0}},
    {'/', {0x1, 0x2, 0x2, 0x4, 0x4, 0x8}}, {'\\', {0x8, 0x4, 0x4, 0x2, 0x2, 0x1}},
    {';', {0, 0x4, 0, 0, 0x4, 0x8}},       {'\'', {0x4, 0x4, 0, 0, 0, 0}},
    {',', {0, 0, 0, 0, 0x4, 0x8}},          {'.', {0, 0, 0, 0, 0, 0x4}},
    {'=', {0, 0xF, 0, 0xF, 0, 0}},          {'[', {0xE, 0x8, 0x8, 0x8, 0x8, 0xE}},
    {']', {0x7, 0x1, 0x1, 0x1, 0x1, 0x7}},  {'`', {0x8, 0x4, 0, 0, 0, 0}},
    {'^', {0x4, 0xE, 0xE, 0x4, 0x4, 0}},    {'v', {0, 0x4, 0x4, 0x4, 0xE, 0x4}},
    {'<', {0x1, 0x2, 0x4, 0x8, 0x4, 0x2}},  {'>', {0x8, 0x4, 0x2, 0x1, 0x2, 0x4}},
};

const Glyph4x6* find_glyph(char ch) {
    for (const Glyph4x6& g : kGlyphs)
        if (g.c == ch) return &g;
    if (ch >= 'a' && ch <= 'z') {
        char up = char(ch - 'a' + 'A');
        for (const Glyph4x6& g : kGlyphs)
            if (g.c == up) return &g;
    }
    return nullptr;
}

std::string key_label(uint32_t sc) {
    if (sc >= 4 && sc <= 29) return std::string(1, char('A' + (sc - 4)));
    if (sc >= 30 && sc <= 39) {
        static const char digits[] = "1234567890";
        return std::string(1, digits[sc - 30]);
    }
    switch (sc) {
        case 40: return "ENTER";
        case 41: return "ESC";
        case 42: return "BKSP";
        case 43: return "TAB";
        case 44: return "SPACE";
        case 45: return "-";
        case 46: return "=";
        case 47: return "[";
        case 48: return "]";
        case 49: return "\\";
        case 51: return ";";
        case 52: return "'";
        case 53: return "`";
        case 54: return ",";
        case 55: return ".";
        case 56: return "/";
        case 57: return "CAPS";
        case 58: return "F1";
        case 59: return "F2";
        case 60: return "F3";
        case 61: return "F4";
        case 62: return "F5";
        case 63: return "F6";
        case 64: return "F7";
        case 65: return "F8";
        case 66: return "F9";
        case 67: return "F10";
        case 68: return "F11";
        case 69: return "F12";
        case 70: return "PRTSC";
        case 71: return "SCRLK";
        case 72: return "PAUSE";
        case 73: return "INS";
        case 74: return "HOME";
        case 75: return "PGUP";
        case 76: return "DEL";
        case 77: return "END";
        case 78: return "PGDN";
        case 79: return ">";
        case 80: return "<";
        case 81: return "v";
        case 82: return "^";
        case 233: return "MENU";
        case 224: case 228: return "CTRL";
        case 225: case 229: return "SHIFT";
        case 226: case 230: return "ALT";
        case 227: case 231: return "SUPER";
        default: break;
    }
    if (sc >= 89 && sc <= 98) return "KP" + std::string(1, char('1' + (sc - 89 < 9 ? sc - 89 : -1)));
    return "";
}

// Short label of a bound action (prefer a one-character letter/digit key over an arrow when both are bound).
std::string action_label(nx::KeyAction action, const char* fallback) {
    std::vector<uint32_t> keys = nx::keymap_keys(action);
    std::string first, single;
    for (uint32_t sc : keys) {
        std::string l = key_label(sc);
        if (l.empty()) continue;
        if (first.empty()) first = l;
        if (l.size() == 1 && std::isalnum(static_cast<unsigned char>(l[0]))) single = l;
    }
    if (!single.empty()) return single;
    if (!first.empty()) return first;
    return fallback;
}

std::string compact_label(const std::string& in) {
    static const struct {
        const char* from;
        const char* to;
    } kAbbr[] = {
        {"SPACE", "SPC"}, {"SHIFT", "SHF"}, {"ENTER", "ENT"}, {"BKSP", "BKS"}, {"CAPS", "CAP"},
        {"PRTSC", "PRT"}, {"SCRLK", "SCR"}, {"PAUSE", "PAU"}, {"HOME", "HOM"},  {"PGUP", "PGU"},
        {"PGDN", "PGD"},  {"MENU", "MNU"},  {"NONE", "N/A"},  {"DIRS", "DIR"},  {"CTRL", "CTL"},
        {"SUPER", "SUP"}, {"NUMLOCK", "NUM"},
    };
    for (const auto& a : kAbbr)
        if (in == a.from) return a.to;
    if (in.size() > 4) return in.substr(0, 4);
    return in;
}

void draw_keycap(uint8_t* rgba, uint32_t stride, int c, int r, const std::string& raw_label) {
    clear_cell(rgba, stride, c, r);
    const int bx = c * int(kCell), by = r * int(kCell);
    const uint8_t br = 117, bg = 117, bb = 117;  // gray outline, same palette as the game's own gray prompt icons
    const uint8_t tr = 255, tg = 255, tb = 255;  // white symbols
    // Dark gray keycap matching the original L2/R2/LS/RS prompt sprites (56 fill, 117 outline, white label).
    for (int y = 2; y <= 25; y++) {
        int inset = (y == 2 || y == 25) ? 1 : 0;
        for (int x = 1 + inset; x <= 26 - inset; x++) px(rgba, stride, bx, by, x, y, br, bg, bb, 255);
    }
    for (int y = 3; y <= 24; y++) {
        int inset = (y == 3 || y == 24) ? 1 : 0;
        for (int x = 2 + inset; x <= 25 - inset; x++) px(rgba, stride, bx, by, x, y, 56, 56, 56, 255);
    }
    px(rgba, stride, bx, by, 2, 3, 0, 0, 0, 0);
    px(rgba, stride, bx, by, 25, 3, 0, 0, 0, 0);
    px(rgba, stride, bx, by, 2, 24, 0, 0, 0, 0);
    px(rgba, stride, bx, by, 25, 24, 0, 0, 0, 0);
    const std::string label = compact_label(raw_label);
    if (label.empty()) return;
    const int n = int(label.size());
    const int gw = n <= 2 ? 8 : n == 3 ? 6 : 5;  // 1-2 chars: 2x, 3 chars: 1.5x, 4 chars: 1.25x
    const int gap = n <= 2 ? 2 : n == 3 ? 2 : 1;
    const int w = n * gw + (n - 1) * gap;
    const int x0 = (int(kCell) - w) / 2;
    const int y0 = 8;  // 12px tall labels (2x vertical)
    for (int i = 0; i < n; i++) {
        const Glyph4x6* g = find_glyph(label[i]);
        if (!g) continue;
        const int gx0 = x0 + i * (gw + gap);
        for (int gy = 0; gy < 12; gy++)
            for (int gx = 0; gx < gw; gx++) {
                int sx = gx * 4 / gw, sy = gy * 6 / 12;
                if (g->r[sy] & (1u << (3 - sx)))
                    px(rgba, stride, bx, by, gx0 + gx, y0 + gy, tr, tg, tb, 255);
            }
    }
}

void apply_keyboard_atlas(uint8_t* rgba, uint32_t stride) {
    using nx::KeyAction;
    auto L = [&](KeyAction a, const char* fallback) { return action_label(a, fallback); };
    const std::string kUp = L(KeyAction::Up, "W"), kDown = L(KeyAction::Down, "S");
    const std::string kLeft = L(KeyAction::Left, "A"), kRight = L(KeyAction::Right, "D");
    auto combo = [](const std::string& a, const std::string& b) {
        if (a.size() == 1 && b.size() == 1 && std::isalnum(static_cast<unsigned char>(a[0])) &&
            std::isalnum(static_cast<unsigned char>(b[0])))
            return a + "/" + b;
        return std::string("DIRS");
    };
    const std::string vert = combo(kUp, kDown), horiz = combo(kLeft, kRight);
    std::string neutral = "DIRS";
    if (kUp.size() == 1 && kLeft.size() == 1 && kDown.size() == 1 && kRight.size() == 1 &&
        std::isalnum(static_cast<unsigned char>(kUp[0])) && std::isalnum(static_cast<unsigned char>(kLeft[0])) &&
        std::isalnum(static_cast<unsigned char>(kDown[0])) && std::isalnum(static_cast<unsigned char>(kRight[0])))
        neutral = kUp + kLeft + kDown + kRight;
    const std::string kX = L(KeyAction::X, "J"), kA = L(KeyAction::A, "SPACE");
    const std::string kB = L(KeyAction::B, "SHIFT"), kY = L(KeyAction::Y, "K");
    const std::string kZL = L(KeyAction::ZL, "Z"), kZR = L(KeyAction::ZR, "C");
    const std::string kLb = L(KeyAction::L, "Q"), kRb = L(KeyAction::R, "E");
    const std::string kPlus = L(KeyAction::Plus, "ENTER"), kMinus = L(KeyAction::Minus, "ESC");
    const std::string kStickL = L(KeyAction::StickL, "NONE"), kStickR = L(KeyAction::StickR, "NONE");
    // Row 31: directions, face buttons, shoulders
    draw_keycap(rgba, stride, 0, 31, kUp);
    draw_keycap(rgba, stride, 1, 31, kDown);
    draw_keycap(rgba, stride, 2, 31, kLeft);
    draw_keycap(rgba, stride, 3, 31, kRight);
    draw_keycap(rgba, stride, 4, 31, kX);
    draw_keycap(rgba, stride, 5, 31, kA);
    draw_keycap(rgba, stride, 6, 31, kB);
    draw_keycap(rgba, stride, 7, 31, kY);
    draw_keycap(rgba, stride, 8, 31, kZL);
    draw_keycap(rgba, stride, 9, 31, kZR);
    draw_keycap(rgba, stride, 10, 31, kLb);
    draw_keycap(rgba, stride, 11, 31, kRb);
    // Row 32: SL/SR, start/select, directions, right stick, home
    draw_keycap(rgba, stride, 0, 32, "NONE");
    draw_keycap(rgba, stride, 1, 32, "NONE");
    draw_keycap(rgba, stride, 2, 32, kPlus);
    draw_keycap(rgba, stride, 3, 32, kMinus);
    draw_keycap(rgba, stride, 4, 32, vert);
    draw_keycap(rgba, stride, 5, 32, horiz);
    draw_keycap(rgba, stride, 6, 32, neutral);
    for (int c = 7; c <= 10; c++) draw_keycap(rgba, stride, c, 32, "NONE");
    draw_keycap(rgba, stride, 11, 32, "HOME");
    // Row 33: d-pad/cursor directions, stick clicks, capture
    draw_keycap(rgba, stride, 0, 33, kUp);
    draw_keycap(rgba, stride, 1, 33, kDown);
    draw_keycap(rgba, stride, 2, 33, kLeft);
    draw_keycap(rgba, stride, 3, 33, kRight);
    draw_keycap(rgba, stride, 4, 33, vert);
    draw_keycap(rgba, stride, 5, 33, horiz);
    draw_keycap(rgba, stride, 6, 33, neutral);
    draw_keycap(rgba, stride, 7, 33, kStickL);
    draw_keycap(rgba, stride, 8, 33, kStickR);
    draw_keycap(rgba, stride, 9, 33, "PRTSC");
}
#endif

}  // namespace

int controller_layout_override() {
    static const int v = [] {
        const char* e = std::getenv("NX_GAMEPAD_LAYOUT");
        if (!e || !*e || std::strcmp(e, "auto") == 0) return -1;
        if (std::strcmp(e, "0") == 0 || std::strcmp(e, "nintendo") == 0 || std::strcmp(e, "switch") == 0) return 0;
        if (std::strcmp(e, "1") == 0 || std::strcmp(e, "xbox") == 0 || std::strcmp(e, "xbox-pc") == 0 ||
            std::strcmp(e, "pc") == 0)
            return 1;
        if (std::strcmp(e, "2") == 0 || std::strcmp(e, "playstation") == 0 || std::strcmp(e, "ps") == 0 ||
            std::strcmp(e, "dualshock") == 0 || std::strcmp(e, "dualsense") == 0)
            return 2;
#if defined(__linux__)
        if (std::strcmp(e, "3") == 0 || std::strcmp(e, "keyboard") == 0 || std::strcmp(e, "teclado") == 0) return 3;
#endif
        return -1;
    }();
    return v;
}

int controller_layout_from_name(const char* name) {
    if (!name || !*name) return -1;
    if (contains_ci(name, "dualshock") || contains_ci(name, "dualsense") || contains_ci(name, "playstation") ||
        contains_ci(name, "ps3") || contains_ci(name, "ps4") || contains_ci(name, "ps5") ||
        contains_ci(name, "sony") || contains_ci(name, "wireless controller"))
        return 2;
    if (contains_ci(name, "nintendo") || contains_ci(name, "joy-con") || contains_ci(name, "joycon") ||
        contains_ci(name, "switch pro") || contains_ci(name, "pro controller"))
        return 0;
    if (contains_ci(name, "xbox") || contains_ci(name, "xinput") || contains_ci(name, "x-box") ||
        contains_ci(name, "microsoft"))
        return 1;
    return -1;
}

uint64_t controller_keyboard_keymap_generation() {
#if defined(__linux__)
    return nx::keymap_generation();
#else
    return 0;
#endif
}

bool controller_icon_atlas_match(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride) {
    if (!rgba || width != 512 || height != 1024 || stride < width * 4) return false;
    return cell_hash(rgba, stride, 5, 31) == kSigSwitchA && cell_hash(rgba, stride, 0, 16) == kSigLogoA;
}

void controller_icon_atlas_apply(uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride, int layout) {
#if defined(__linux__)
    if (layout == 3) {
        (void)width, (void)height;
        apply_keyboard_atlas(rgba, stride);
        return;
    }
#endif
    if (layout != 1 && layout != 2) return;
    (void)width, (void)height;
    static const CellCopy ps[] = {
        // Face buttons: game A/B/X/Y -> Cross/Circle/Square/Triangle (same logical button as the host mapping)
        {6, 0, 5, 31}, {5, 0, 6, 31}, {7, 0, 4, 31}, {4, 0, 7, 31},
        // Shoulder buttons: ZL/ZR/L/R -> L2/R2/L1/R1
        {8, 0, 8, 31}, {9, 0, 9, 31}, {10, 0, 10, 31}, {11, 0, 11, 31},
        // Start/Select, Home/Share
        {2, 1, 2, 32}, {3, 1, 3, 32}, {11, 1, 11, 32},
        // Stick clicks: L/R -> L3/R3
        {0, 1, 7, 33}, {1, 1, 8, 33},
    };
    static const CellCopy xbox[] = {
        // Face buttons: game A/B/X/Y -> A/B/X/Y (same logical button as the host mapping)
        {6, 2, 5, 31}, {5, 2, 6, 31}, {7, 2, 4, 31}, {4, 2, 7, 31},
        {8, 2, 8, 31}, {9, 2, 9, 31}, {10, 2, 10, 31}, {11, 2, 11, 31},
        // Stick clicks: L/R -> LS/RS
        {0, 3, 7, 33}, {1, 3, 8, 33},
    };
    const CellCopy* table = layout == 2 ? ps : xbox;
    const size_t n = layout == 2 ? sizeof(ps) / sizeof(ps[0]) : sizeof(xbox) / sizeof(xbox[0]);
    for (size_t i = 0; i < n; i++) {
        const CellCopy& c = table[i];
        if (c.dc < int(kCols) && c.dr * int(kCell) < int(height)) copy_cell(rgba, stride, c.sc, c.sr, c.dc, c.dr);
    }
    if (layout == 1) {
        draw_cell(rgba, stride, 2, 32, 0);   // Menu / Start
        draw_cell(rgba, stride, 3, 32, 1);   // View / Back
        draw_cell(rgba, stride, 11, 32, 2);  // Xbox Guide / Home
    }
}

}  // namespace nx::plat
