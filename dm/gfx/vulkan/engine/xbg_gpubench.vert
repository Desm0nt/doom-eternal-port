#version 450
// [ETERNAL gpucost] DM_GFX_GPUBENCH vertex shader: a small triangle per draw on a 32 x 32 grid (gl_InstanceIndex = the draw's firstInstance),
// moved by the push constant and by the dynamic UBO (so offset rebinds are real inputs).
layout(push_constant) uniform PC { vec4 p; } pc;          // xy offset (NDC), z size (cells), w depth
layout(set = 0, binding = 0) uniform U { vec4 o; } u;      // dynamic offset per draw in the rebind cases
void main() {
    const vec2 v[3] = vec2[3](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0));
    int i = gl_InstanceIndex & 1023;
    vec2 cell = vec2(float(i & 31), float(i >> 5)) * (2.0 / 32.0) - 1.0;
    vec2 xy = cell + pc.p.xy + u.o.xy + v[gl_VertexIndex % 3] * (pc.p.z * (2.0 / 32.0));
    gl_Position = vec4(xy, pc.p.w + u.o.z, 1.0);
}
