#version 450
// [ETERNAL gpucost] DM_GFX_GPUBENCH geometry cases: a 14 x 14 grid mesh per draw from a real vertex buffer (vec4 position in cell units),
// placed in its cell like xbg_gpubench.vert; the dynamic UBO offset is an input as there.
layout(location = 0) in vec4 pos;
layout(push_constant) uniform PC { vec4 p; } pc;
layout(set = 0, binding = 0) uniform U { vec4 o; } u;
void main() {
    int i = gl_InstanceIndex & 1023;
    vec2 cell = vec2(float(i & 31), float(i >> 5)) * (2.0 / 32.0) - 1.0;
    vec2 xy = cell + pc.p.xy + u.o.xy + pos.xy * (2.0 / 32.0);
    gl_Position = vec4(xy, pc.p.w + u.o.z + pos.z, 1.0);
}
