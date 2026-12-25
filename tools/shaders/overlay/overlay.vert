#version 450
// The touch-control overlay (nvn_present.cpp): one small quad per shape, so the fragment shader only runs around the
// buttons instead of on every pixel of the screen.
layout(location = 0) in vec2 pos;   // framebuffer NDC
layout(location = 1) in vec2 local; // ((up - centre) * vec2(aspect, 1)), in target-height fractions
layout(location = 2) in vec4 info;  // x: radius, y: opacity, z: label id, w: unused
layout(location = 0) out vec2 v_local;
layout(location = 1) out vec4 v_info;

void main() {
    v_local = local;
    v_info = info;
    gl_Position = vec4(pos, 0.0, 1.0);
}
