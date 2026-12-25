#version 450
#extension GL_GOOGLE_include_directive : require
// One touch-control shape (../present/overlay.glsl); blended premultiplied over the picture by the present pass.
layout(location = 0) in vec2 v_local;
layout(location = 1) in vec4 v_info;
layout(location = 0) out vec4 color;

#include "../present/overlay.glsl"

void main() {
    vec4 c = overlay_shape(v_local, v_info.x, v_info.y, uint(v_info.z + 0.5));
    if (c.a <= 0.0) discard;
    color = c;
}
