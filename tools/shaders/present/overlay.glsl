// One touch-control shape (a circle button, the stick ring/knob, or the FPS label), drawn by the overlay pipeline
// (tools/shaders/overlay/overlay.vert + overlay.frag) as a small quad: the fragment shader runs only on the pixels
// around each shape instead of looping over every shape on every pixel of the screen.
//
// label is up to two 5x7 glyphs of kFont (first + 32 * second); a label is drawn in the middle of the circle with a
// shadow. Alpha 0 with a label: the label alone, fully opaque (the FPS counter).

// One row per entry, bit 4 = the left column: 0 none, 1 A, 2 B, 3 X, 4 Y, 5 L, 6 R, 7 Z, 8 +, 9 -, 10 up, 11 down,
// 12 left, 13 right, 14 3, 15..24 the digits 0..9 (the FPS counter).
const uint kFont[25 * 7] = uint[](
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
    0x0Eu, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x02u, 0x0Cu);

// Glyph `g` at q (cells: x 0..5 left to right, y 0..7 top to bottom): 1 inside a lit cell.
float glyph(uint g, vec2 q) {
    if (g == 0u || g >= 25u || q.x < 0.0 || q.y < 0.0 || q.x >= 5.0 || q.y >= 7.0) return 0.0;
    uint row = kFont[g * 7u + uint(q.y)];
    return float((row >> (4u - uint(q.x))) & 1u);
}

float label(uint g1, uint g2, vec2 q) {
    return max(glyph(g1, q), glyph(g2, q - vec2(6.0, 0.0)));
}

// Premultiplied source-over: src over dst.
vec4 over(vec4 src, vec4 dst) {
    return src + dst * (1.0 - src.a);
}

// The shape at local coordinates `v = ((up - centre) * vec2(aspect, 1))`, with radius `r` (fraction of the target
// height), fill/outline opacity `a` and glyph label `id`. Returns premultiplied RGBA.
vec4 overlay_shape(vec2 v, float r, float a, uint id) {
    float lim = r + 0.005;
    if (abs(v.x) >= lim || abs(v.y) >= lim) return vec4(0.0);
    float z2 = r * r, d2 = dot(v, v);
    vec4 c = vec4(0.0);
    if (d2 < z2) {
        if (a > 0.0) c = vec4(a, a, a, a);
        uint g1 = id & 31u, g2 = id >> 5u;
        if (g1 != 0u) {
            vec2 q = v / (r * 0.1) + vec2(g2 != 0u ? 5.5 : 2.5, 3.5);
            float k = a > 0.0 ? min(1.0, a * 3.5) : 1.0;
            float sa = 0.6 * k * label(g1, g2, q - vec2(0.35));
            if (sa > 0.0) c = over(vec4(0.0, 0.0, 0.0, sa), c);
            float la = k * label(g1, g2, q);
            if (la > 0.0) c = over(vec4(la, la, la, la), c);
        }
    } else if (d2 < lim * lim) {
        float ra = min(1.0, a * 3.0);
        c = vec4(ra, ra, ra, ra);
    }
    return c;
}
