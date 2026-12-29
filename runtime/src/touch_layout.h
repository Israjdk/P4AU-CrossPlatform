// Drawn touch controls: the per-game button layout (touch_layout.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include "platform.h"

namespace nx::plat {

// Labels drawn on the buttons: glyphs of kFont in tools/shaders/present/overlay.glsl (up to six glyphs per label,
// 5 bits each, zero-padded; 0 = no label).
enum Glyph : uint32_t {
    kGlyphNone, kGlyphA, kGlyphB, kGlyphX, kGlyphY, kGlyphL, kGlyphR, kGlyphZ, kGlyphPlus, kGlyphMinus,
    kGlyphUp, kGlyphDown, kGlyphLeft, kGlyphRight, kGlyph3, kGlyphDigit0,  // ..kGlyphDigit0 + 9
    kGlyphDigit9 = kGlyphDigit0 + 9,
    kGlyphO, kGlyphM, kGlyphC, kGlyphU, kGlyphS, kGlyphT,
    kGlyphP, kGlyphI, kGlyphN, kGlyphG, kGlyphK, kGlyphF,  // PING / ROLLBACK / F (netplay HUD)
};
constexpr uint32_t touch_label(Glyph a, Glyph b = kGlyphNone, Glyph c = kGlyphNone, Glyph d = kGlyphNone,
                               Glyph e = kGlyphNone, Glyph f = kGlyphNone) {
    return uint32_t(a) | uint32_t(b) << 5 | uint32_t(c) << 10 | uint32_t(d) << 15 | uint32_t(e) << 20 |
           uint32_t(f) << 25;
}

// How a button is shaped in the overlay's themed styles (nvn_present.cpp); the classic style draws every button as
// a circle.
enum TouchShape : uint8_t {
    kShapeButton = 1,  // round / square face button (A, B, X, Y, R, ZR, L, ZL, custom single buttons)
    kShapeWide = 2,    // wide tag (One More Cancel, Burst, macros)
    kShapeSmall = 3,   // small tag (-, +)
    kShapeDpad = 4,    // one d-pad direction (joins the d-pad's sliding hit test)
    kShapeStickRing = 5,
    kShapeStickKnob = 6,
};

struct TouchButton {
    float x, y, r;  // centre across the landscape screen (0..1), radius as a fraction of its height
    uint64_t button;  // NpadButton mask: one button, or several for a macro (A+B)
    uint32_t label = 0;  // touch_label()
    uint8_t shape = kShapeButton;
};

// Visual theme of the drawn controls: NX_TOUCH_STYLE=classic|crt|sumi|glitch (also 0|1|6|10).
enum TouchStyle : uint8_t { kTouchStyleClassic = 0, kTouchStyleCrt = 1, kTouchStyleSumi = 2, kTouchStyleGlitch = 3 };
TouchStyle touch_style();
// The quad half extent (fraction of the target height) covering a shape of radius r and this kind; nvn_present fits
// each overlay quad to it so the fragment shader only runs near the shape.
float touch_overlay_extent(float r, uint8_t shape);

// The active layout (it replaces the game table when NX_TOUCH_LAYOUT starts with "v2;"). Count 0: no buttons left
// or the game handles touch its own way.
const TouchButton* touch_buttons(size_t& count);
// True when the game has a drawn layout, even if the player deleted every button: touch input then uses the
// layout's rules (stick on its side, no fallback zones).
bool touch_has_layout();
// Launcher settings (config.txt NX_TOUCH_*): drawn and accepted at all, stick on the right half, brightness scale.
bool touch_enabled();
bool touch_hidden();
bool touch_mirrored();
float touch_opacity_scale();
// NX_TOUCH_STICK_FIXED=1: the left stick stays at its ring's place instead of appearing under each new touch; the
// touch is read as an offset from that fixed centre, and double-tapping its left/right side sends a quick double tap
// of that direction (the game's forward/backward dash).
bool touch_stick_fixed();
// What is under (x, y) (0..1 across the screen; aspect = width / height): the button mask (OR of both directions
// on a d-pad diagonal), the piece's index in touch_buttons() (-1 none) and whether it is a d-pad direction.
struct TouchHit {
    int index = -1;
    uint64_t buttons = 0;
    bool dpad = false;
};
TouchHit touch_hit(float x, float y, float aspect);
// The other half of the screen (not the stick's), where no button is, drags the right stick (P5R: the camera).
bool touch_right_stick();
constexpr float kStickRing = 0.12f;  // the stick ring's default radius, a fraction of the screen height
// Where the stick's ring is drawn at rest (x, y across the screen, r a fraction of its height). The left stick takes
// the touches of that half of the screen that miss the buttons.
void touch_stick_rest(float& x, float& y, float& r);
bool touch_stick_side(float x);  // x (0..1 across the screen) is on the stick's half
// What the left stick pushed nearly all the way also holds (Wonder: Y, dash), or 0.
uint64_t touch_stick_full_button();

}  // namespace nx::plat
