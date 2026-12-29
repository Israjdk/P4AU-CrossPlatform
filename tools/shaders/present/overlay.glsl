// One touch-control shape (a button, the stick ring/knob, or the FPS label), drawn by the overlay pipeline
// (tools/shaders/overlay/overlay.vert + overlay.frag) as a small quad: the fragment shader runs only on the pixels
// around each shape instead of looping over every shape on every pixel of the screen.
//
// flags: bits 0..3 style (0 classic circles, 1 CRT Midnight Channel, 2 sumi-e ink, 3 TV glitch static), bits 4..7
// shape kind (1 button, 2 wide, 3 small, 4 d-pad, 5 stick ring, 6 stick knob), bit 8 pressed. label packs up to six
// 5-bit glyphs of kFont (zero-padded); alpha 0 with a label draws the label alone, fully opaque (the FPS counter).

// One row per entry, bit 4 = the left column: 0 none, 1 A, 2 B, 3 X, 4 Y, 5 L, 6 R, 7 Z, 8 +, 9 -, 10 up, 11 down,
// 12 left, 13 right, 14 3, 15..24 the digits 0..9, 25 O, 26 M, 27 C, 28 U, 29 S, 30 T (OMC, BURST), 31 P, 32 I,
// 33 N, 34 G, 35 K, 36 F (PING / ROLLBACK / frames HUD).
const uint kFont[81 * 7] = uint[](
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x0Eu, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u,
    0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x11u, 0x11u, 0x1Eu,
    0x11u, 0x11u, 0x0Au, 0x04u, 0x0Au, 0x11u, 0x11u,
    0x11u, 0x11u, 0x0Au, 0x04u, 0x04u, 0x04u, 0x04u,
    0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x1Fu,
    0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x14u, 0x12u, 0x11u,
    0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x1Fu,
    0x00u, 0x04u, 0x04u, 0x1Fu, 0x04u, 0x04u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x1Fu, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x04u, 0x0Eu, 0x1Fu, 0x00u, 0x00u,
    0x00u, 0x00u, 0x1Fu, 0x0Eu, 0x04u, 0x00u, 0x00u,
    0x00u, 0x02u, 0x06u, 0x0Eu, 0x06u, 0x02u, 0x00u,
    0x00u, 0x08u, 0x0Cu, 0x0Eu, 0x0Cu, 0x08u, 0x00u,
    0x1Eu, 0x01u, 0x01u, 0x0Eu, 0x01u, 0x01u, 0x1Eu,
    0x0Eu, 0x11u, 0x13u, 0x15u, 0x19u, 0x11u, 0x0Eu,
    0x04u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu,
    0x0Eu, 0x11u, 0x01u, 0x02u, 0x04u, 0x08u, 0x1Fu,
    0x1Fu, 0x02u, 0x04u, 0x02u, 0x01u, 0x11u, 0x0Eu,
    0x02u, 0x06u, 0x0Au, 0x12u, 0x1Fu, 0x02u, 0x02u,
    0x1Fu, 0x10u, 0x1Eu, 0x01u, 0x01u, 0x11u, 0x0Eu,
    0x06u, 0x08u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x0Eu,
    0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x08u, 0x08u,
    0x0Eu, 0x11u, 0x11u, 0x0Eu, 0x11u, 0x11u, 0x0Eu,
    0x0Eu, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x02u, 0x0Cu,
    0x0Eu, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu,
    0x11u, 0x1Bu, 0x15u, 0x15u, 0x11u, 0x11u, 0x11u,
    0x0Eu, 0x11u, 0x10u, 0x10u, 0x10u, 0x11u, 0x0Eu,
    0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu,
    0x0Fu, 0x10u, 0x10u, 0x0Eu, 0x01u, 0x01u, 0x1Eu,
    0x1Fu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u,
    0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x10u, 0x10u, 0x10u,
    0x0Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu,
    0x11u, 0x19u, 0x15u, 0x13u, 0x11u, 0x11u, 0x11u,
    0x0Eu, 0x11u, 0x10u, 0x13u, 0x11u, 0x11u, 0x0Eu,
    0x11u, 0x12u, 0x14u, 0x18u, 0x14u, 0x12u, 0x11u,
    0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x10u,
    0x1Cu, 0x12u, 0x11u, 0x11u, 0x11u, 0x12u, 0x1Cu,  // 37 D
    0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x1Fu,  // 38 E
    0x11u, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u,  // 39 H
    0x0Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x14u, 0x08u,  // 40 J
    0x0Eu, 0x11u, 0x11u, 0x11u, 0x15u, 0x12u, 0x0Du,  // 41 Q
    0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Au, 0x04u,  // 42 V
    0x11u, 0x11u, 0x11u, 0x15u, 0x15u, 0x15u, 0x0Au,  // 43 W
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x04u,  // 44 .
    0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x04u, 0x08u,  // 45 ,
    0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x00u, 0x04u,  // 46 !
    0x0Eu, 0x11u, 0x01u, 0x02u, 0x04u, 0x00u, 0x04u,  // 47 ?
    0x00u, 0x04u, 0x04u, 0x00u, 0x04u, 0x04u, 0x00u,  // 48 :
    0x01u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x10u,  // 49 /
    0x02u, 0x04u, 0x08u, 0x08u, 0x08u, 0x04u, 0x02u,  // 50 (
    0x08u, 0x04u, 0x02u, 0x02u, 0x02u, 0x04u, 0x08u,  // 51 )
    0x04u, 0x04u, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u,  // 52 '
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Fu,  // 53 _
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,  // 54 space
    0x00u, 0x00u, 0x0Eu, 0x01u, 0x0Fu, 0x11u, 0x0Fu,  // 55 a
    0x10u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x1Eu,  // 56 b
    0x00u, 0x00u, 0x0Eu, 0x11u, 0x10u, 0x11u, 0x0Eu,  // 57 c
    0x01u, 0x01u, 0x0Fu, 0x11u, 0x11u, 0x11u, 0x0Fu,  // 58 d
    0x00u, 0x00u, 0x0Eu, 0x11u, 0x1Fu, 0x10u, 0x0Eu,  // 59 e
    0x06u, 0x09u, 0x08u, 0x1Cu, 0x08u, 0x08u, 0x08u,  // 60 f
    0x00u, 0x00u, 0x0Fu, 0x11u, 0x0Fu, 0x01u, 0x0Eu,  // 61 g
    0x10u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x11u,  // 62 h
    0x04u, 0x00u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0x0Eu,  // 63 i
    0x02u, 0x00u, 0x06u, 0x02u, 0x02u, 0x12u, 0x0Cu,  // 64 j
    0x10u, 0x10u, 0x12u, 0x14u, 0x18u, 0x14u, 0x12u,  // 65 k
    0x0Cu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu,  // 66 l
    0x00u, 0x00u, 0x1Au, 0x15u, 0x15u, 0x15u, 0x15u,  // 67 m
    0x00u, 0x00u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x11u,  // 68 n
    0x00u, 0x00u, 0x0Eu, 0x11u, 0x11u, 0x11u, 0x0Eu,  // 69 o
    0x00u, 0x00u, 0x1Eu, 0x11u, 0x1Eu, 0x10u, 0x10u,  // 70 p
    0x00u, 0x00u, 0x0Fu, 0x11u, 0x0Fu, 0x01u, 0x01u,  // 71 q
    0x00u, 0x00u, 0x16u, 0x19u, 0x10u, 0x10u, 0x10u,  // 72 r
    0x00u, 0x00u, 0x0Eu, 0x10u, 0x0Eu, 0x01u, 0x1Eu,  // 73 s
    0x08u, 0x08u, 0x1Cu, 0x08u, 0x08u, 0x09u, 0x06u,  // 74 t
    0x00u, 0x00u, 0x11u, 0x11u, 0x11u, 0x13u, 0x0Du,  // 75 u
    0x00u, 0x00u, 0x11u, 0x11u, 0x11u, 0x0Au, 0x04u,  // 76 v
    0x00u, 0x00u, 0x11u, 0x11u, 0x15u, 0x15u, 0x0Au,  // 77 w
    0x00u, 0x00u, 0x11u, 0x0Au, 0x04u, 0x0Au, 0x11u,  // 78 x
    0x00u, 0x00u, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x0Eu,  // 79 y
    0x00u, 0x00u, 0x1Fu, 0x02u, 0x04u, 0x08u, 0x1Fu);  // 80 z

const float kTwoPi = 6.28318530718;

// Glyph `g` at q (cells: x 0..5 left to right, y 0..7 top to bottom): 1 inside a lit cell.
float glyph(uint g, vec2 q) {
    if (g == 0u || g >= 81u || q.x < 0.0 || q.y < 0.0 || q.x >= 5.0 || q.y >= 7.0) return 0.0;
    uint row = kFont[g * 7u + uint(q.y)];
    return float((row >> (4u - uint(q.x))) & 1u);
}

uint label_glyph(uint lbl, int i) { return (lbl >> uint(5 * i)) & 31u; }

int label_count(uint lbl) {
    int n = 0;
    for (int i = 0; i < 6; i++)
        if (label_glyph(lbl, i) != 0u) n = i + 1;
    return n;
}

// Lit pixels of a packed label at q (cell coordinates, first glyph at x 0..5, y 0..7).
float label_mask(uint lbl, vec2 q) {
    float m = 0.0;
    for (int i = 0; i < 6; i++) {
        uint g = label_glyph(lbl, i);
        if (g == 0u) continue;
        m = max(m, glyph(g, q - vec2(float(i) * 6.0, 0.0)));
    }
    return m;
}

// HUD labels (style 4) pack up to four glyphs of 8 bits each, so new glyphs past index 31 can be drawn.
uint hud_glyph(uint lbl, int i) { return (lbl >> uint(8 * i)) & 255u; }

float hud_text(uint lbl, vec2 v, float cell) {
    int n = 0;
    for (int i = 0; i < 4; i++)
        if (hud_glyph(lbl, i) != 0u) n = i + 1;
    if (n <= 0 || cell <= 0.0) return 0.0;
    float width = float(n * 6 - 1);
    vec2 q = vec2(v.x / cell + width * 0.5, v.y / cell + 3.5);
    float m = 0.0;
    for (int i = 0; i < 4; i++) {
        uint g = hud_glyph(lbl, i);
        if (g != 0u) m = max(m, glyph(g, q - vec2(float(i) * 6.0, 0.0)));
    }
    return m;
}

// The label centred on the origin at `cell` size (fraction of the target height per font cell).
float label_text(uint lbl, vec2 v, float cell) {
    int n = label_count(lbl);
    if (n <= 0 || cell <= 0.0) return 0.0;
    float width = float(n * 6 - 1);
    vec2 q = vec2(v.x / cell + width * 0.5, v.y / cell + 3.5);
    return label_mask(lbl, q);
}

// Font cell size for a label: base_cell, shrunk so the whole label fits into half_w x half_h.
float fit_cell(uint lbl, float base_cell, float half_w, float half_h) {
    int n = label_count(lbl);
    if (n <= 0) return base_cell;
    float cw = 2.0 * half_w / float(n * 6 - 1);
    float ch = 2.0 * half_h * 0.92 / 7.0;
    return min(base_cell, min(cw, ch));
}

// Premultiplied source-over: src over dst.
vec4 over(vec4 src, vec4 dst) {
    return src + dst * (1.0 - src.a);
}

vec4 solid(vec3 rgb, float a) {
    return vec4(rgb * a, a);
}

// Signed distance to a rounded box centred at the origin; negative inside.
float sd_round_box(vec2 p, vec2 b, float rad) {
    vec2 q = abs(p) - b + rad;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
}

// Anti-aliased coverage of the inside of a shape (d < 0) and of a band around its boundary.
float cov_inside(float d, float aa) {
    return 1.0 - smoothstep(-aa, aa, d);
}

float cov_band(float d, float width, float aa) {
    float h = width * 0.5;
    return 1.0 - smoothstep(h - aa, h + aa, abs(d));
}

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

// Half extents (in target-height fractions) of each button kind.
vec2 shape_half(float r, uint kind) {
    if (kind == 2u) return vec2(r * 1.18, r * 0.67);   // wide (OMC, BURST, macros)
    if (kind == 3u) return vec2(r * 0.875, r * 0.594);  // small (-, +)
    if (kind == 4u) return vec2(r * 0.857, r * 0.743);  // d-pad direction
    if (kind == 5u) return vec2(r, r);                  // stick ring
    if (kind == 6u) return vec2(r * 0.78, r * 0.78);    // stick knob
    return vec2(r, r);                                  // face button
}

// A few faint static specks inside the shape (the glitch style's minimalist TV dust).
vec4 glitch_noise(vec4 c, vec2 v, float r, float a) {
    float cs = r * 0.085;
    vec2 g = floor(v / cs);
    float h = hash21(g);
    if (h > 0.988) c = over(solid(vec3(1.0), 0.15 * a), c);
    else if (h < 0.012) c = over(solid(vec3(0.302, 0.882, 1.0), 0.13 * a), c);
    return c;
}

// The shape at local coordinates `v = ((up - centre) * vec2(aspect, 1))`, with radius `r` (fraction of the target
// height), fill/outline opacity `a`, packed flags, glyph label and `px` (one target pixel in the same v units, for
// anti-aliasing without fwidth: derivatives at the quad edge pixels are unreliable on Mali and drew a frame around
// every shape). Returns premultiplied RGBA.
vec4 overlay_shape(vec2 v, float r, float a, uint flags, uint lbl, float px) {
    uint style = flags & 15u;
    uint kind = (flags >> 4u) & 15u;
    bool pressed = ((flags >> 8u) & 1u) != 0u;

    if (style == 0u) {  // classic translucent circles
        float lim = r + 0.005;
        if (abs(v.x) >= lim || abs(v.y) >= lim) return vec4(0.0);
        float d2 = dot(v, v);
        vec4 c = vec4(0.0);
        if (d2 < r * r) {
            if (a > 0.0) c = vec4(a, a, a, a);
            if (lbl != 0u) {
                float cell = fit_cell(lbl, r * 0.1, r * 0.82, r * 0.78);
                float k = a > 0.0 ? min(1.0, a * 3.5) : 1.0;
                float sa = 0.6 * k * label_text(lbl, v - vec2(0.35 * cell), cell);
                if (sa > 0.0) c = over(vec4(0.0, 0.0, 0.0, sa), c);
                float la = k * label_text(lbl, v, cell);
                if (la > 0.0) c = over(vec4(la, la, la, la), c);
            }
        } else if (d2 < lim * lim) {
            float ra = min(1.0, a * 3.0);
            c = vec4(ra, ra, ra, ra);
        }
        return c;
    }

    if (style == 4u) {  // in-game online HUD (rollback / RED P2P): small blue text, bottom centre (PC look)
        if (lbl == 0u) return vec4(0.0);
        float o = clamp(a, 0.0, 1.0);
        float cell = r * 0.11;
        float shadow = hud_text(lbl, v - vec2(cell * 0.5), cell);
        float txt = hud_text(lbl, v, cell);
        if (shadow <= 0.0 && txt <= 0.0) return vec4(0.0);
        vec4 c = solid(vec3(0.0), 0.5 * o * shadow);
        c = over(solid(vec3(0.43, 0.78, 1.0), o * txt), c);
        return c;
    }

    if (style == 5u) {  // in-game text prompt panel (normalized panel coordinates)
        if (abs(v.x) > 1.0 || abs(v.y) > 1.0) return vec4(0.0);
        float o = clamp(a, 0.0, 1.0);
        float edge = min(1.0 - abs(v.x), 1.0 - abs(v.y));
        float b = 1.0 - smoothstep(0.0, 0.045, edge);
        vec4 c = solid(vec3(0.025, 0.035, 0.06), 0.88 * o);
        c = over(solid(vec3(0.43, 0.78, 1.0), 0.9 * o * b), c);
        return c;
    }

    vec2 half_ext = shape_half(r, kind);
    float ext = max(half_ext.x, half_ext.y) + r * 0.12 + 0.004;
    if (abs(v.x) >= ext || abs(v.y) >= ext) return vec4(0.0);
    float aa = max(px, 1e-5);
    float op = clamp(a * 5.0, 0.0, 1.0);

    if (style == 1u) {  // Midnight Channel CRT
        if (kind == 5u) {  // stick ring
            float rop = clamp(a * 9.0, 0.0, 1.0);
            float d = length(v);
            if (d > r + r * 0.10) return vec4(0.0);
            vec4 c = vec4(0.0);
            float fill = cov_inside(d - r, aa);
            c = over(solid(vec3(0.031, 0.063, 0.094), 0.50 * rop * fill), c);
            float stroke = cov_band(d - r, max(r * 0.034, aa * 1.8), aa);
            c = over(solid(vec3(1.0, 0.824, 0.290), rop * stroke), c);
            float ang = atan(v.y, v.x);
            float f = fract(ang / kTwoPi * 34.0);
            float dash = 1.0 - smoothstep(0.36, 0.44, f);
            float ring = cov_band(d - r * 0.76, max(r * 0.018, aa * 1.4), aa);
            c = over(solid(vec3(1.0, 0.824, 0.290), 0.45 * rop * dash * ring), c);
            // 12 radial ticks around the rim
            float sa = kTwoPi / 12.0;
            float ta = mod(ang + sa * 0.5, sa) - sa * 0.5;
            float tick = (abs(ta) < 0.028) ? 1.0 : 0.0;
            float tr = cov_band(d - r * 0.90, max(r * 0.075, aa * 1.5), aa);
            c = over(solid(vec3(1.0, 0.824, 0.290), 0.65 * rop * tick * tr), c);
            return c;
        }
        if (kind == 6u) {  // stick knob
            float kop = clamp(a * 2.2, 0.0, 1.0);
            float kr = r * 0.78;
            float d = length(v);
            if (d > kr + kr * 0.15) return vec4(0.0);
            float fill = cov_inside(d - kr, aa);
            vec4 c = over(solid(vec3(0.043, 0.078, 0.110), 0.90 * kop * fill), vec4(0.0));
            c = over(solid(vec3(1.0, 0.824, 0.290), kop * cov_band(d - kr, max(kr * 0.085, aa * 1.8), aa)), c);
            c = over(solid(vec3(0.369, 0.949, 1.0), kop * cov_band(d - kr * 0.36, max(kr * 0.075, aa * 1.5), aa)), c);
            return c;
        }
        vec2 hb = half_ext;
        float rad = r * ((kind == 3u || kind == 4u) ? 0.30 : 0.26);
        float d = sd_round_box(v, hb, rad);
        if (d > aa) return vec4(0.0);
        float fill = cov_inside(d, aa);
        vec4 c = vec4(0.0);
        if (pressed) {
            c = over(solid(vec3(1.0, 0.824, 0.290), 0.88 * op * fill), c);
            float ph = fract(v.y / (r * 0.08));
            float line = 1.0 - smoothstep(0.12, 0.32, abs(ph - 0.25));
            c = over(solid(vec3(0.035, 0.063, 0.094), 0.14 * op * line * fill), c);
        } else {
            // Like the stick, the CRT keys are see-through: the scene shows through the dark glass.
            c = over(solid(vec3(0.031, 0.063, 0.094), 0.42 * op * fill), c);
            float inner = sd_round_box(v, hb - vec2(r * 0.10), max(rad - r * 0.10, r * 0.04));
            float inside_in = cov_inside(inner, aa);
            float ph = fract(v.y / (r * 0.08));
            float line = 1.0 - smoothstep(0.12, 0.32, abs(ph - 0.25));
            c = over(solid(vec3(1.0, 0.824, 0.290), 0.13 * op * line * inside_in), c);
            float iline = cov_band(inner, max(r * 0.018, aa * 1.3), aa);
            c = over(solid(vec3(1.0, 0.824, 0.290), 0.13 * op * iline), c);
        }
        float bw = max(r * 0.048, aa * 1.6);
        float border = cov_band(d + bw * 0.5, bw, aa);
        c = over(solid(vec3(1.0, 0.824, 0.290), op * border), c);
        if (lbl != 0u) {
            float base = r * (kind == 2u ? 0.082 : kind == 3u ? 0.10 : kind == 4u ? 0.088 : 0.105);
            float cell = fit_cell(lbl, base, max(hb.x - r * 0.18, r * 0.15), max(hb.y - r * 0.14, r * 0.15));
            vec3 tcol = pressed ? vec3(0.035, 0.063, 0.094)
                                : kind == 3u ? vec3(0.369, 0.949, 1.0) : vec3(1.0, 0.824, 0.290);
            c = over(solid(tcol, op * label_text(lbl, v, cell)), c);
        }
        return c;
    }

    if (style == 2u) {  // sumi-e ink (enso brush rings, paper strokes, red seals)
        vec3 ink = vec3(0.047, 0.043, 0.039);
        vec3 paper = vec3(0.953, 0.925, 0.851);
        vec3 seal = vec3(0.780, 0.216, 0.216);
        if (kind == 5u) {  // stick ring
            float rop = clamp(a * 9.0, 0.0, 1.0);
            float d = length(v);
            float eff = r * 0.98;
            if (d > r + r * 0.16) return vec4(0.0);
            vec4 c = over(solid(ink, 0.50 * rop * cov_inside(d - eff * 1.02, aa)), vec4(0.0));
            float ang = atan(v.y, v.x);
            float ad = abs(mod(ang + 2.35 + 3.14159265, kTwoPi) - 3.14159265);
            float gap = smoothstep(0.55, 0.80, ad);
            float wob = 1.0 + 0.16 * sin(ang * 3.0 + 1.3);
            float ring = cov_band(d - eff, r * 0.075 * wob, aa) * gap;
            float ring2 = cov_band(d - eff * 0.80, r * 0.026, aa) * smoothstep(0.9, 1.3, ad);
            c = over(solid(paper, 0.88 * rop * ring), c);
            c = over(solid(paper, 0.38 * rop * ring2), c);
            return c;
        }
        if (kind == 6u) {  // stick knob
            float kop = clamp(a * 2.2, 0.0, 1.0);
            float kr = r * 0.78;
            float d = length(v);
            if (d > kr + kr * 0.15) return vec4(0.0);
            vec4 c = over(solid(vec3(0.078, 0.071, 0.059), 0.78 * kop * cov_inside(d - kr, aa)), vec4(0.0));
            c = over(solid(paper, 0.92 * kop * cov_band(d - kr, max(kr * 0.08, aa * 1.8), aa)), c);
            c = over(solid(seal, kop * cov_inside(d - kr * 0.23, aa)), c);
            return c;
        }
        if (kind == 2u) {  // wide buttons: red seal
            float eff = r * 0.68;
            vec2 hb = vec2(eff * 1.12, eff * 0.98);
            float rad = eff * 0.20;
            float d = sd_round_box(v, hb, rad);
            if (d > aa) return vec4(0.0);
            float fill = cov_inside(d, aa);
            vec4 c = over(solid(seal, 0.94 * op * fill), vec4(0.0));
            c = over(solid(paper, 0.75 * op * cov_band(d, max(r * 0.022, aa * 1.2), aa)), c);
            float din = sd_round_box(v, hb - vec2(eff * 0.16), max(rad - eff * 0.12, 0.0));
            c = over(solid(paper, 0.55 * op * cov_band(din, max(r * 0.018, aa * 1.1), aa)), c);
            if (pressed) c = over(solid(paper, 0.35 * op * fill), c);
            if (lbl != 0u) {
                float cell = fit_cell(lbl, r * 0.080, hb.x * 0.72, hb.y * 0.70);
                c = over(solid(vec3(1.0, 0.969, 0.902), op * label_text(lbl, v, cell)), c);
            }
            return c;
        }
        // round enso buttons (face, d-pad, -/+)
        float eff = r * (kind == 4u ? 0.82 : kind == 3u ? 0.74 : 1.0);
        float d = length(v);
        if (d > eff + r * 0.22) return vec4(0.0);
        vec4 c = over(solid(ink, 0.55 * op * cov_inside(d - eff * 1.02, aa)), vec4(0.0));
        float ang = atan(v.y, v.x);
        float phase = -2.5 + float(lbl & 7u) * 0.35;
        float ad = abs(mod(ang - phase + 3.14159265, kTwoPi) - 3.14159265);
        float gap = smoothstep(0.55, 0.78, ad);
        float wdt = max(eff * 0.105, aa * 3.0);
        float wob = 1.0 + 0.16 * sin(ang * 3.0 + phase);
        float ring = cov_band(d - eff, wdt * wob, aa) * gap;
        float ring2 = cov_band(d - eff * 0.78, max(eff * 0.04, aa * 1.3), aa) * smoothstep(1.0, 1.5, ad);
        c = over(solid(paper, 0.86 * op * ring), c);
        c = over(solid(paper, 0.36 * op * ring2), c);
        if (pressed) {
            float red = cov_band(d - eff * 0.94, max(eff * 0.09, aa * 2.0), aa);
            c = over(solid(seal, 0.72 * op * red), c);
        }
        if (lbl != 0u) {
            float base = eff * (kind == 4u ? 0.115 : kind == 3u ? 0.125 : 0.105);
            float cell = fit_cell(lbl, base, eff * 0.62, eff * 0.62);
            c = over(solid(vec3(1.0, 0.969, 0.902), op * label_text(lbl, v, cell)), c);
        }
        return c;
    }

    // style 3: minimalist TV glitch (clean dark keys, a thin chromatic edge and sparse static dust)
    if (kind == 5u) {  // stick ring
        float rop = clamp(a * 9.0, 0.0, 1.0);
        float d = length(v);
        if (d > r + r * 0.12) return vec4(0.0);
        vec2 off = vec2(r * 0.026, 0.0);
        vec4 c = vec4(0.0);
        float fill = cov_inside(d - r, aa);
        c = over(solid(vec3(0.302, 0.882, 1.0), 0.34 * rop * cov_band(length(v + off) - r, max(r * 0.026, aa * 1.2), aa)), c);
        c = over(solid(vec3(1.0, 0.302, 0.427), 0.34 * rop * cov_band(length(v - off) - r, max(r * 0.026, aa * 1.2), aa)), c);
        c = over(solid(vec3(0.024, 0.039, 0.063), 0.58 * rop * fill), c);
        c = glitch_noise(c, v, r, rop * fill);
        c = over(solid(vec3(0.949, 0.965, 1.0), 0.88 * rop * cov_band(d - r, max(r * 0.026, aa * 1.3), aa)), c);
        float ang = atan(v.y, v.x);
        float f = fract(ang / kTwoPi * 28.0);
        float dash = 1.0 - smoothstep(0.38, 0.46, f);
        float ring = cov_band(d - r * 0.76, max(r * 0.020, aa * 1.1), aa);
        c = over(solid(vec3(0.302, 0.882, 1.0), 0.38 * rop * dash * ring), c);
        return c;
    }
    if (kind == 6u) {  // stick knob
        float kop = clamp(a * 2.2, 0.0, 1.0);
        float kr = r * 0.78;
        float d = length(v);
        if (d > kr + kr * 0.15) return vec4(0.0);
        vec4 c = over(solid(vec3(0.043, 0.067, 0.094), 0.85 * kop * cov_inside(d - kr, aa)), vec4(0.0));
        c = over(solid(vec3(0.949, 0.965, 1.0), 0.88 * kop * cov_band(d - kr, max(kr * 0.075, aa * 1.5), aa)), c);
        c = over(solid(vec3(1.0, 0.302, 0.427), 0.85 * kop * cov_band(d - kr * 0.26, max(kr * 0.065, aa * 1.3), aa)), c);
        return c;
    }
    vec2 hb = half_ext;
    float rad = r * (kind == 3u ? 0.20 : kind == 4u ? 0.24 : kind == 2u ? 0.22 : 0.25);
    vec2 off = vec2(r * 0.026, 0.0);
    float d = sd_round_box(v, hb, rad);
    if (abs(v.x) > hb.x + r * 0.12 || abs(v.y) > hb.y + r * 0.12) return vec4(0.0);
    float bw = max(r * 0.030, aa * 1.25);
    vec4 c = vec4(0.0);
    // a thin chromatic fringe on both sides of the outline
    float d1 = sd_round_box(v + off, hb, rad);
    float d2 = sd_round_box(v - off, hb, rad);
    c = over(solid(vec3(0.302, 0.882, 1.0), 0.38 * op * cov_band(d1, bw, aa)), c);
    c = over(solid(vec3(1.0, 0.302, 0.427), 0.38 * op * cov_band(d2, bw, aa)), c);
    if (d > aa) return c;
    float fill = cov_inside(d, aa);
    if (pressed) {
        c = over(solid(vec3(0.933, 0.957, 1.0), 0.92 * op * fill), c);
    } else {
        c = over(solid(vec3(0.024, 0.039, 0.063), 0.82 * op * fill), c);
        c = glitch_noise(c, v, r, op * fill);
    }
    c = over(solid(vec3(0.949, 0.965, 1.0), 0.88 * op * cov_band(d, bw, aa)), c);
    if (lbl != 0u) {
        float base = r * (kind == 2u ? 0.078 : kind == 3u ? 0.10 : kind == 4u ? 0.088 : 0.10);
        float cell = fit_cell(lbl, base, max(hb.x - r * 0.15, r * 0.12), max(hb.y - r * 0.14, r * 0.12));
        if (pressed) {
            vec2 so = vec2(r * 0.024, 0.0);
            c = over(solid(vec3(0.302, 0.882, 1.0), 0.75 * op * label_text(lbl, v + so, cell)), c);
            c = over(solid(vec3(1.0, 0.302, 0.427), 0.75 * op * label_text(lbl, v - so, cell)), c);
            c = over(solid(vec3(0.024, 0.035, 0.055), op * label_text(lbl, v, cell)), c);
        } else {
            c = over(solid(vec3(0.949, 0.965, 1.0), op * label_text(lbl, v, cell)), c);
        }
    }
    return c;
}
