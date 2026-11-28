#version 450
// [2.5] the culling GS's shape: s0 records (binding 9) counted with an atomic, s1 (binding 15) a 16-bit insert by a CAS loop, a plain
// store and a load; the triangle is emitted unchanged on every path.
layout(triangles) in; layout(triangle_strip, max_vertices = 3) out;
layout(location = 9) in vec4 a[]; layout(location = 9) out vec4 oa;
layout(std430, binding = 9) buffer S0 { uint r[]; } s0;
layout(std430, binding = 15) buffer S1 { uint d[]; } s1;
layout(binding = 21) uniform C4 { uvec4 c; } c4;
void ins(uint at, uint v) {
    const uint i = at >> 1, sh = (at & 1u) << 4;
    uint old, got;
    do { old = s1.d[i]; got = atomicCompSwap(s1.d[i], old, bitfieldInsert(old, v, int(sh), 16)); } while (got != old);
}
void main() {
    if (c4.c.y != 0u) {
        const uint base = atomicAdd(s0.r[(c4.c.y & 0x3fffu) * 5u], 3u);
        const uint first = s0.r[(c4.c.y & 0x3fffu) * 5u + 2u];
        ins(first + base, 1u); ins(first + base + 1u, 2u); ins(first + base + 2u, 3u);
        s1.d[first] = s1.d[first + 1u] + atomicOr(s1.d[first + 2u], 4u);
    }
    gl_Position = gl_in[0].gl_Position; oa = a[0]; EmitVertex();
    gl_Position = gl_in[1].gl_Position; oa = a[1]; EmitVertex();
    gl_Position = gl_in[2].gl_Position; oa = a[2]; EmitVertex(); EndPrimitive();
}
