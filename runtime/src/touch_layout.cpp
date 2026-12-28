// Drawn touch controls (docs/nvn/ANDROID-PORT.md A4): a layout of buttons per game, hit-tested by
// platform_android_input.cpp and drawn by the NVN present pass (nvn_present.cpp, tools/shaders/present/overlay.glsl)
// over the picture, each with its label.
//
// Super Mario Bros. Wonder, landscape: A (jump, the big one) at the bottom right with B (jump), Y (dash, action) and
// X (action) around it; ZR (roll), R, L, + and - along the top. The left half is the stick (platform_android_input.cpp):
// it appears where the thumb lands, and pushed nearly all the way it also holds Y, so running needs no second thumb.
//
// Persona 5 Royal, landscape: the four face buttons in the Switch diamond at the bottom right (A confirm/talk, B back,
// X menu, Y), L / ZL and R / ZR stacked in the top corners, - and + at the top centre, the d-pad on the left above
// the stick, with a gap (the d-pad's down arrow touched the stick's ring). The left half is the stick; the rest of
// the right half drags the right stick (the camera). The launcher's editor (games/p5r/java: ControlsEditor.java, which
// has a copy of this table) moves any of them, the stick's ring included (NX_TOUCH_LAYOUT).
//
// Persona 4 Arena Ultimax, landscape: a fighting game, so the face buttons are an arcade six-button panel at the
// bottom right: Y X (the game's A and B attacks) over B A (C and D, the Persona ones), with R and ZR (the game's
// shortcuts) at the left of each row, slanted like an arcade stick's. L3 (One More Cancel, OMC) and R3 (Burst) sit in
// a column just left of that panel, aligned with its two rows, so the right thumb reaches them during a combo.
// L / ZL in the top-left corner, - and + at the top centre, the d-pad on the left above the stick (menus). The left
// half is the stick (8 directions for the moves); no camera. The launcher's editor (games/p4au/java: ControlsEditor.java)
// moves every piece separately (the d-pad as a whole), resizes them, adds/removes buttons and makes macros (A+B) with
// the v2 layout format (NX_TOUCH_LAYOUT=v2;NAME:x,y,r,mask,label;...). The style (NX_TOUCH_STYLE) picks the classic
// circles or one of the themed overlays (CRT, sumi-e ink, glitch).
//
// Games without a layout here keep their own touch handling (Hades: zones around the thumb).
//
// Elsewhere touch_overlay() draws nothing, except with NX_OVERLAY_DEMO=1 (the buttons at rest; =press or =active for a
// pressed first button / an active stick), to check the look on the PC or the Mac with NX_PRESENT_TEST.
#include "touch_layout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <nx/game.h>

namespace nx::plat {

namespace {

struct Named {
    const char* name;  // for NX_TOUCH_LAYOUT
    TouchButton b;
};

// x, y: 0..1 across the landscape screen; r: a fraction of the screen height.
const Named kWonder[] = {
    {"A", {0.905f, 0.74f, 0.105f, kA, touch_label(kGlyphA)}},
    {"B", {0.775f, 0.86f, 0.085f, kB, touch_label(kGlyphB)}},
    {"Y", {0.775f, 0.60f, 0.085f, kY, touch_label(kGlyphY)}},
    {"X", {0.905f, 0.47f, 0.075f, kX, touch_label(kGlyphX)}},
    {"ZR", {0.955f, 0.25f, 0.055f, kZR, touch_label(kGlyphZ, kGlyphR)}},
    {"R", {0.955f, 0.07f, 0.045f, kR, touch_label(kGlyphR)}},
    {"L", {0.045f, 0.07f, 0.045f, kL, touch_label(kGlyphL)}},
    {"PLUS", {0.545f, 0.07f, 0.040f, kPlus, touch_label(kGlyphPlus)}},
    {"MINUS", {0.455f, 0.07f, 0.040f, kMinus, touch_label(kGlyphMinus)}},
};

const Named kP5R[] = {
    {"A", {0.940f, 0.66f, 0.068f, kA, touch_label(kGlyphA)}},
    {"B", {0.875f, 0.80f, 0.068f, kB, touch_label(kGlyphB)}},
    {"X", {0.875f, 0.52f, 0.068f, kX, touch_label(kGlyphX)}},
    {"Y", {0.810f, 0.66f, 0.068f, kY, touch_label(kGlyphY)}},
    {"R", {0.945f, 0.08f, 0.052f, kR, touch_label(kGlyphR)}},
    {"ZR", {0.945f, 0.24f, 0.052f, kZR, touch_label(kGlyphZ, kGlyphR)}},
    {"L", {0.055f, 0.08f, 0.052f, kL, touch_label(kGlyphL)}},
    {"ZL", {0.055f, 0.24f, 0.052f, kZL, touch_label(kGlyphZ, kGlyphL)}},
    {"MINUS", {0.440f, 0.07f, 0.045f, kMinus, touch_label(kGlyphMinus)}},
    {"PLUS", {0.560f, 0.07f, 0.045f, kPlus, touch_label(kGlyphPlus)}},
    {"UP", {0.135f, 0.31f, 0.048f, kUp, touch_label(kGlyphUp)}},
    {"DOWN", {0.135f, 0.49f, 0.048f, kDown, touch_label(kGlyphDown)}},
    {"LEFT", {0.085f, 0.40f, 0.048f, kLeft, touch_label(kGlyphLeft)}},
    {"RIGHT", {0.185f, 0.40f, 0.048f, kRight, touch_label(kGlyphRight)}},
    {"L3", {0.055f, 0.58f, 0.046f, kStickL, touch_label(kGlyphL, kGlyph3)}},
    {"R3", {0.740f, 0.82f, 0.046f, kStickR, touch_label(kGlyphR, kGlyph3)}},
};

const Named kP4AU[] = {
    {"A", {0.950f, 0.80f, 0.070f, kA, touch_label(kGlyphA)}},
    {"B", {0.855f, 0.80f, 0.070f, kB, touch_label(kGlyphB)}},
    {"X", {0.925f, 0.58f, 0.070f, kX, touch_label(kGlyphX)}},
    {"Y", {0.830f, 0.58f, 0.070f, kY, touch_label(kGlyphY)}},
    {"R", {0.735f, 0.58f, 0.060f, kR, touch_label(kGlyphR)}},
    {"ZR", {0.760f, 0.80f, 0.060f, kZR, touch_label(kGlyphZ, kGlyphR)}},
    {"L", {0.055f, 0.08f, 0.052f, kL, touch_label(kGlyphL)}},
    {"ZL", {0.055f, 0.24f, 0.052f, kZL, touch_label(kGlyphZ, kGlyphL)}},
    {"MINUS", {0.440f, 0.07f, 0.045f, kMinus, touch_label(kGlyphMinus)}},
    {"PLUS", {0.560f, 0.07f, 0.045f, kPlus, touch_label(kGlyphPlus)}},
    {"UP", {0.135f, 0.31f, 0.048f, kUp, touch_label(kGlyphUp)}},
    {"DOWN", {0.135f, 0.49f, 0.048f, kDown, touch_label(kGlyphDown)}},
    {"LEFT", {0.085f, 0.40f, 0.048f, kLeft, touch_label(kGlyphLeft)}},
    {"RIGHT", {0.185f, 0.40f, 0.048f, kRight, touch_label(kGlyphRight)}},
    {"L3", {0.645f, 0.58f, 0.052f, kStickL, touch_label(kGlyphO, kGlyphM, kGlyphC)}},
    {"R3", {0.670f, 0.80f, 0.052f, kStickR, touch_label(kGlyphB, kGlyphU, kGlyphR, kGlyphS, kGlyphT)}},
};

struct Layout {
    const char* game;
    const Named* buttons;
    size_t count;
    bool right_stick;
    uint64_t stick_full;
    float stick_x, stick_y;  // where the stick's ring is drawn at rest (radius kStickRing)
};

const Layout kLayouts[] = {
    {"wonder", kWonder, std::size(kWonder), false, kY, 0.15f, 0.72f},
    {"p5r", kP5R, std::size(kP5R), true, 0, 0.15f, 0.76f},
    {"p4au", kP4AU, std::size(kP4AU), false, 0, 0.15f, 0.76f},
};

const Layout* layout() {
    static const Layout* l = [] () -> const Layout* {
        for (const auto& k : kLayouts)
            if (std::strcmp(game::kInfo.id, k.game) == 0) return &k;
        return nullptr;
    }();
    return l;
}

int glyph_count(uint32_t label) {
    int n = 0;
    for (int i = 0; i < 6; i++)
        if (((label >> (5 * i)) & 31u) != 0) n = i + 1;
    return n;
}

// Label for a macro mask (A+B): each button's glyphs with "+" between them; if that does not fit six glyphs, the
// short names (L3/R3) or the glyphs without separators are used.
uint32_t label_for_mask(uint64_t mask) {
    struct Part {
        uint64_t bit;
        uint32_t full, brief;
    };
    static const Part kParts[] = {
        {kA, touch_label(kGlyphA), touch_label(kGlyphA)},
        {kB, touch_label(kGlyphB), touch_label(kGlyphB)},
        {kX, touch_label(kGlyphX), touch_label(kGlyphX)},
        {kY, touch_label(kGlyphY), touch_label(kGlyphY)},
        {kL, touch_label(kGlyphL), touch_label(kGlyphL)},
        {kR, touch_label(kGlyphR), touch_label(kGlyphR)},
        {kZL, touch_label(kGlyphZ, kGlyphL), touch_label(kGlyphZ, kGlyphL)},
        {kZR, touch_label(kGlyphZ, kGlyphR), touch_label(kGlyphZ, kGlyphR)},
        {kPlus, touch_label(kGlyphPlus), touch_label(kGlyphPlus)},
        {kMinus, touch_label(kGlyphMinus), touch_label(kGlyphMinus)},
        {kUp, touch_label(kGlyphUp), touch_label(kGlyphUp)},
        {kDown, touch_label(kGlyphDown), touch_label(kGlyphDown)},
        {kLeft, touch_label(kGlyphLeft), touch_label(kGlyphLeft)},
        {kRight, touch_label(kGlyphRight), touch_label(kGlyphRight)},
        {kStickL, touch_label(kGlyphO, kGlyphM, kGlyphC), touch_label(kGlyphL, kGlyph3)},
        {kStickR, touch_label(kGlyphB, kGlyphU, kGlyphR, kGlyphS, kGlyphT), touch_label(kGlyphR, kGlyph3)},
    };
    std::vector<const Part*> on;
    for (const Part& p : kParts)
        if (mask & p.bit) on.push_back(&p);
    if (on.empty()) return 0;
    if (on.size() == 1) return on[0]->full;
    auto total = [&](bool brief) {
        int n = int(on.size()) - 1;  // "+" between the buttons
        for (const Part* p : on) n += glyph_count(brief ? p->brief : p->full);
        return n;
    };
    auto build = [&](bool brief, bool separators) {
        std::vector<Glyph> gs;
        for (size_t k = 0; k < on.size(); k++) {
            const uint32_t g = brief ? on[k]->brief : on[k]->full;
            if (separators && k > 0) gs.push_back(kGlyphPlus);
            for (int i = 0; i < 6; i++) {
                const uint32_t c = (g >> (5 * i)) & 31u;
                if (c) gs.push_back(Glyph(c));
            }
        }
        uint32_t out = 0;
        for (size_t i = 0; i < gs.size() && i < 6; i++) out |= uint32_t(gs[i]) << (5 * i);
        return out;
    };
    if (total(false) <= 6) return build(false, true);
    if (total(true) <= 6) return build(true, true);
    return build(false, false);
}

// NX_TOUCH_LAYOUT=A:x,y,r;B:... (legacy partial override): the launcher's place for `name` (x, y across the screen, r
// a fraction of its height).
bool layout_entry(const char* name, float& x, float& y, float& r) {
    const char* e = std::getenv("NX_TOUCH_LAYOUT");
    if (!e) return false;
    const std::string all = e;
    const size_t len = std::strlen(name);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t end = all.find(';', pos);
        if (end == std::string::npos) end = all.size();
        const std::string item = all.substr(pos, end - pos);
        pos = end + 1;
        float ix, iy, ir;
        if (item.size() <= len || item.compare(0, len, name) != 0 || item[len] != ':' ||
            std::sscanf(item.c_str() + len + 1, "%f,%f,%f", &ix, &iy, &ir) != 3)
            continue;
        if (ix < 0 || ix > 1 || iy < 0 || iy > 1 || ir <= 0.01f || ir >= 0.3f) return false;
        x = ix, y = iy, r = ir;
        return true;
    }
    return false;
}

uint8_t shape_for(const char* name, uint64_t mask) {
    if (mask == kUp || mask == kDown || mask == kLeft || mask == kRight) {
        // Only the four named d-pad arrows slide between directions; a custom button bound to one direction is a
        // normal button (the editor's arrow pieces keep the d-pad group's names).
        if (std::strcmp(name, "UP") == 0 || std::strcmp(name, "DOWN") == 0 ||
            std::strcmp(name, "LEFT") == 0 || std::strcmp(name, "RIGHT") == 0)
            return kShapeDpad;
        return kShapeButton;
    }
    if (mask == kMinus || mask == kPlus) return kShapeSmall;
    if (mask == kStickL || mask == kStickR) return kShapeWide;
    if ((mask & (mask - 1)) != 0) return kShapeWide;  // macro: two or more buttons
    return kShapeButton;
}

int env_int(const char* name, int fallback) {
    const char* e = std::getenv(name);
    return e && *e ? std::atoi(e) : fallback;
}

struct ActiveLayout {
    std::vector<TouchButton> buttons;
    float stick_x = 0.15f, stick_y = 0.76f, stick_r = kStickRing;
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t end = s.find(sep, pos);
        if (end == std::string::npos) end = s.size();
        out.push_back(s.substr(pos, end - pos));
        if (end == s.size()) break;
        pos = end + 1;
    }
    return out;
}

// v2 entry: KEY:x,y,r,mask,label (mask and label in decimal or 0x hex). STICK is the stick's ring, mask 0.
void parse_v2_entry(const std::string& item, ActiveLayout& out) {
    const size_t colon = item.find(':');
    if (colon == std::string::npos || colon == 0) return;
    const std::string key = item.substr(0, colon);
    const std::vector<std::string> f = split(item.substr(colon + 1), ',');
    if (f.size() < 4) return;
    char* ex = nullptr;
    char* ey = nullptr;
    char* er = nullptr;
    const float x = std::strtof(f[0].c_str(), &ex);
    const float y = std::strtof(f[1].c_str(), &ey);
    const float r = std::strtof(f[2].c_str(), &er);
    if (ex == f[0].c_str() || ey == f[1].c_str() || er == f[2].c_str()) return;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(r)) return;
    if (x < 0 || x > 1 || y < 0 || y > 1 || r <= 0.01f || r >= 0.3f) return;
    const uint64_t mask = std::strtoull(f[3].c_str(), nullptr, 0);
    uint32_t label = f.size() > 4 ? uint32_t(std::strtoul(f[4].c_str(), nullptr, 0)) : 0;
    if (key == "STICK") {
        out.stick_x = x, out.stick_y = y, out.stick_r = r;
        return;
    }
    if (!mask) return;
    if (!label) label = label_for_mask(mask);
    TouchButton b;
    b.x = x, b.y = y, b.r = r;
    b.button = mask;
    b.label = label;
    b.shape = shape_for(key.c_str(), mask);
    out.buttons.push_back(b);
}

// The layout as the launcher set it (config.txt, which becomes the environment): NX_TOUCH_LAYOUT replaces the
// defaults (v2;KEY:x,y,r,mask,label;...) or, in the legacy format, overrides the positions and radii of the named
// buttons; NX_TOUCH_SIZE (50..160, percent) scales every button's radius (not the stick's). Read once.
const ActiveLayout& active() {
    static const ActiveLayout v = [] {
        ActiveLayout out;
        const Layout* l = layout();
        if (!l) return out;
        out.stick_x = l->stick_x, out.stick_y = l->stick_y, out.stick_r = kStickRing;
        if (touch_mirrored()) out.stick_x = 1 - out.stick_x;
        const char* e = std::getenv("NX_TOUCH_LAYOUT");
        if (e && std::strncmp(e, "v2;", 3) == 0) {
            size_t pos = 3;
            const std::string all = e;
            while (pos < all.size()) {
                size_t end = all.find(';', pos);
                if (end == std::string::npos) end = all.size();
                if (end > pos) parse_v2_entry(all.substr(pos, end - pos), out);
                pos = end + 1;
            }
        } else {
            out.buttons.reserve(l->count);
            for (size_t k = 0; k < l->count; k++) {
                TouchButton b = l->buttons[k].b;
                layout_entry(l->buttons[k].name, b.x, b.y, b.r);
                b.shape = shape_for(l->buttons[k].name, b.button);
                out.buttons.push_back(b);
            }
            layout_entry("STICK", out.stick_x, out.stick_y, out.stick_r);
        }
        const float scale = float(std::clamp(env_int("NX_TOUCH_SIZE", 100), 50, 160)) / 100.0f;
        for (auto& b : out.buttons) b.r *= scale;
        return out;
    }();
    return v;
}

}  // namespace

// NX_TOUCH_SHOW=0 (launcher: On-screen buttons off): nothing is drawn and touches are ignored.
bool touch_enabled() {
    static const bool on = [] {
        const char* e = std::getenv("NX_TOUCH_SHOW");
        return !(e && e[0] == '0');
    }();
    return on;
}

// NX_TOUCH_HIDE=1: on-screen controls are invisible (not drawn), but touch inputs continue to register.
bool touch_hidden() {
    static const bool h = [] {
        const char* e_hide = std::getenv("NX_TOUCH_HIDE");
        if (e_hide && e_hide[0] == '1') return true;
        const char* e_show = std::getenv("NX_TOUCH_SHOW");
        if (e_show && (e_show[0] == '2' || std::strcmp(e_show, "hide") == 0 || std::strcmp(e_show, "hidden") == 0)) return true;
        const char* e_op = std::getenv("NX_TOUCH_OPACITY");
        if (e_op && std::strcmp(e_op, "0") == 0) return true;
        return false;
    }();
    return h;
}

// NX_TOUCH_MIRROR=1 (left-handed): the stick takes the right half of the screen instead of the left.
bool touch_mirrored() {
    static const bool on = [] {
        const char* e = std::getenv("NX_TOUCH_MIRROR");
        return e && e[0] == '1';
    }();
    return on;
}

// NX_TOUCH_OPACITY (10..100, default 85): the drawn buttons' brightness relative to the original look.
float touch_opacity_scale() {
    static const float s = float(std::clamp(env_int("NX_TOUCH_OPACITY", 85), 10, 100)) / 85.0f;
    return s;
}

// NX_TOUCH_STICK_FIXED=1 (launcher: "Joystick fijo"): the left stick stays where the editor placed its ring and the
// touch is read as an offset from that fixed centre instead of moving the ring under every touch.
bool touch_stick_fixed() {
    static const bool on = [] {
        const char* e = std::getenv("NX_TOUCH_STICK_FIXED");
        return e && (e[0] == '1' || std::strcmp(e, "true") == 0 || std::strcmp(e, "on") == 0);
    }();
    return on;
}

// NX_TOUCH_STYLE: classic (default), crt, sumi (sumi-e ink) or glitch (TV static). The launcher's choices write the
// names; 0/1/6/10 match the mockup numbers too.
TouchStyle touch_style() {
    static const TouchStyle s = [] {
        const char* e = std::getenv("NX_TOUCH_STYLE");
        if (!e || !*e) return kTouchStyleClassic;
        if (std::strcmp(e, "crt") == 0 || std::strcmp(e, "1") == 0) return kTouchStyleCrt;
        if (std::strcmp(e, "sumi") == 0 || std::strcmp(e, "sumi-e") == 0 || std::strcmp(e, "6") == 0)
            return kTouchStyleSumi;
        if (std::strcmp(e, "glitch") == 0 || std::strcmp(e, "10") == 0) return kTouchStyleGlitch;
        return kTouchStyleClassic;
    }();
    return s;
}

float touch_overlay_extent(float r, uint8_t shape) {
    switch (shape) {
        case kShapeWide: return r * 1.32f;
        case kShapeSmall: return r * 1.04f;
        case kShapeDpad: return r * 1.00f;
        case kShapeStickRing: return r * 1.12f;
        case kShapeStickKnob: return r * 1.14f;
        default: return r * 1.14f;
    }
}

const TouchButton* touch_buttons(size_t& count) {
    const ActiveLayout& a = active();
    count = a.buttons.size();
    return count ? a.buttons.data() : nullptr;
}

bool touch_has_layout() { return layout() != nullptr; }

bool touch_right_stick() { return layout() && layout()->right_stick; }

// The stick's ring at rest: the layout's place (NX_TOUCH_MIRROR=1: mirrored, unless the layout sets STICK), or the
// launcher's (STICK:x,y,r in either format).
void touch_stick_rest(float& x, float& y, float& r) {
    const ActiveLayout& a = active();
    x = a.stick_x, y = a.stick_y, r = a.stick_r;
}

bool touch_stick_side(float x) {
    float sx, sy, sr;
    touch_stick_rest(sx, sy, sr);
    return sx < 0.5f ? x < 0.5f : x >= 0.5f;
}

uint64_t touch_stick_full_button() { return layout() ? layout()->stick_full : 0; }

TouchHit touch_hit(float x, float y, float aspect) {
    size_t n = 0;
    const TouchButton* b = touch_buttons(n);
    TouchHit hit;
    float best_d = 1e9f;
    for (size_t k = 0; k < n; k++) {
        const float d = std::hypot((x - b[k].x) * aspect, y - b[k].y) / b[k].r;
        // A little past the drawn edge still counts; the d-pad arrows a bit more, so the gaps between them on wide
        // phones still give the diagonal when the thumb lands between two arrows.
        const float lim = b[k].shape == kShapeDpad ? 1.55f : 1.35f;
        if (d < lim && d < best_d) {
            best_d = d;
            hit.index = int(k);
            hit.buttons = b[k].button;
            hit.dpad = b[k].shape == kShapeDpad;
        }
    }
    if (hit.dpad) {  // between two arrows: the diagonal holds both
        const uint64_t v = kUp | kDown, h = kLeft | kRight;
        const uint64_t ortho_mask = (hit.buttons & v) ? h : v;
        uint64_t ortho = 0;
        float ortho_d = 1.55f;
        for (size_t k = 0; k < n; k++) {
            if (b[k].shape != kShapeDpad || !(b[k].button & ortho_mask)) continue;
            const float d = std::hypot((x - b[k].x) * aspect, y - b[k].y) / b[k].r;
            if (d < ortho_d) ortho = b[k].button, ortho_d = d;
        }
        hit.buttons |= ortho;
    }
    return hit;
}

#if !defined(__ANDROID__)
size_t touch_overlay(OverlayShape* out, size_t max) {
    const char* demo = std::getenv("NX_OVERLAY_DEMO");
    if (!demo) return 0;
    size_t n = 0, k = 0;
    const TouchButton* b = touch_buttons(n);
    const uint8_t style = uint8_t(touch_style());
    const bool active = std::strcmp(demo, "active") == 0;
    const bool press = active || std::strcmp(demo, "press") == 0;
    for (size_t i = 0; i < n && k < max; i++, k++)
        out[k] = {b[i].x, b[i].y, b[i].r, 0.2f, b[i].label, style, b[i].shape, uint8_t(press && i == 0)};
    float sx, sy, sr;
    touch_stick_rest(sx, sy, sr);
    if (active) {
        if (k < max) out[k++] = {sx, sy, sr, 0.14f, 0, style, kShapeStickRing, 0};
        if (k < max) out[k++] = {sx + 0.05f, sy - 0.02f, sr * 0.458f, 0.45f, 0, style, kShapeStickKnob, 0};
    } else if (k < max) {
        out[k++] = {sx, sy, sr, 0.08f, 0, style, kShapeStickRing, 0};
    }
    return k;
}
#endif

}  // namespace nx::plat
