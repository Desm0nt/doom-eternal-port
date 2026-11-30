#version 450
// [ETERNAL route B 5.3a] negative fixture (the target also sampled) of etr_vkn_onchip_spv_test.cpp: the light 4d47d50a08522a1c's G-buffer reads in the translator's form
// (register variables stored once, the texel-scale helper _96 with pointer parameters, the support block's render scales)
layout(set = 0, binding = 4, std140) uniform support_buffer { uint _m0; uint _m1[8]; vec4 _m2; vec4 _m3; int _m4; float _m5[73]; ivec4 _m6; int _m7; } support_buffer_1;
layout(set = 0, binding = 118, std140) uniform fp_c5 { vec4 _m0[64]; } fp_c5_1;
layout(set = 0, binding = 40) uniform sampler2D t_depth;
layout(set = 0, binding = 46) uniform sampler2D t_n;
layout(set = 0, binding = 52) uniform sampler2D t_a;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
int _96(int c, int k, int axis) {
    int i = 1 + k;
    float s = support_buffer_1._m5[i];
    bool one = s == 1.0;
    if (one) { return c; }
    bool neg = s < 0.0;
    if (neg) { float ns = -s; float fc = float(c); float a = fc * ns; float p = axis != 0 ? gl_FragCoord.y : gl_FragCoord.x; float md = mod(p, ns); return int(a + md); }
    float fc2 = float(c); float b = fc2 * s; return int(b);
}
void main() {
    float fx = gl_FragCoord.x; float sx = support_buffer_1._m5[0]; float px = fx / sx;
    float fy = gl_FragCoord.y; float sy = support_buffer_1._m5[0]; float py = fy / sy;
    float tx = trunc(px); int ix = int(tx); float ty = trunc(py); int iy = int(ty);
    float ux = px * fp_c5_1._m0[36].x; float uy = py * fp_c5_1._m0[36].y;
    float d = textureLod(t_depth, vec2(ux, uy), 0.0).x;
    int a0 = ix; int a1 = 1; int a2 = 0; int cx = _96(a0, a1, a2);
    int b0 = iy; int b1 = 1; int b2 = 1; int cy = _96(b0, b1, b2);
    vec4 n = texelFetch(t_n, ivec2(cx, cy), 0);
    int e0 = ix; int e1 = 2; int e2 = 0; int dx = _96(e0, e1, e2);
    int f0 = iy; int f1 = 2; int f2 = 1; int dy = _96(f0, f1, f2);
    vec4 a = texelFetch(t_a, ivec2(dx, dy), 0);
    o0 = vec4(n.xy * d, a.z, 1.0) + a * 0.5;
    o1 = n * a + vec4(d) + texture(t_a, vec2(ux, uy));
}
