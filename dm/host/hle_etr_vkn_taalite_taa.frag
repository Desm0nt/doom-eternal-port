#version 450
// [ETERNAL route B, roadmap 5.7 2.12] DM_VK_NATIVE_TAALITE: our own fragment stage for the game's TAA resolve `drawtaa` (fragment key
// 878e6df8b2c02192, POST_PROCESS_GUI, one full-screen draw into the R11G11B10F history). Same interface as the translated module
// (set 0, the same bindings and block types; binding 16 - the same image as 10, read by the module once more - and the support block
// are not used), same texels read (3x3 colour by texelFetchOffset, the four corner depths by one gather, the velocity at the closest
// corner, the opaque colour, the history by the 5-tap Catmull-Rom), same arithmetic of the algorithm (id's TAA: tone map
// x / (2 + 0.95 max), variance box mu +- k sigma of the 3x3, the game's 3x3 filter weights, blend weight from the translucency and the
// velocity, inverse tone map). What changes, so that it no longer spills (Mali-G52: 64 registers + 104 bytes of stack, load/store
// bound 57 cycles a pixel -> no stack, 10 cycles; A750: 12 -> 8 registers, 8 -> 12 waves):
//   - the neighbourhood is fetched, tone-mapped and folded one texel at a time into three sums (sum, sum of squares, the filter)
//     instead of 27 live values; the sums are taken around the centre (d = n - M; mu = M + sum d / 9, var = sum d^2 / 9 - (sum d / 9)^2,
//     the same numbers, small where the picture is flat - so 16 bits keep them); the squares are of 64 d (a 16-bit square below 2^-14
//     flushes to zero: a flat area's small sigma became 0 and the box shut - up to 25 display steps in the host test), the variance and
//     the box are 32-bit;
//   - the neighbourhood is mediump (RelaxedPrecision): its texels are R11G11B10F (exact in fp16) and tone-mapped into [0, 1];
//     the depths, the velocity, every coordinate, the history sum, the blend and the inverse tone map stay 32-bit;
//   - the render-scale terms of the translator (support block _m5, always 1 on route B: draw.c support_of) are left out;
//   - no NoContraction (the translator's `precise`): an fma may fuse.
// Regenerate hle_etr_vkn_taalite_spv.inc: python dm/host/tests/taalite/gen.py (the host test checks it is current).
layout(set = 0, binding = 46, std140) uniform fp_c5 { vec4 c5[4096]; };   // the view block (bank 5): filter weights 33..35, uv scale 36, TAA 249 / 250
layout(set = 0, binding = 52, std140) uniform fp_c1 { vec4 c1[4096]; };   // the module's own constants: 0.95, 1/9, -0.5, 1; -0.95
layout(set = 0, binding = 58, std140) uniform fp_c3 { vec4 c3[4096]; };   // the instance block: size + 1 / size of the view (0) and of the history (1)
layout(set = 0, binding = 10) uniform mediump sampler2D t_color;           // the scene (#38)
layout(set = 0, binding = 22) uniform highp sampler2D t_depth;             // depth (D24S8)
layout(set = 0, binding = 28) uniform highp sampler2D t_vel;               // velocity (RG16F)
layout(set = 0, binding = 34) uniform mediump sampler2D t_opaque;          // the scene before the translucent pass
layout(set = 0, binding = 40) uniform mediump sampler2D t_hist;            // the previous result (linear filter: texels are fp16-exact, the filter is the unit's)
layout(location = 0) out vec4 o_color;

vec2 nan0(vec2 p) { return mix(p, vec2(0.0), isnan(p)); }   // the translator's rule for sample coordinates (Maxwell: NaN -> 0)

mediump vec3 tmap(mediump vec3 c) {
    mediump float m = max(c.x, max(c.y, c.z));
    mediump float k = c1[0].x;
    return clamp(c * (1.0 / fma(m, k, 2.0)), 0.0, 1.0);
}

void main() {
    const vec2 fc = vec2(gl_FragCoord.x, gl_FragCoord.y);   // (.x / .y, not .xy: the class of the compute form reads components 0 / 1 only)
    const ivec2 ip = ivec2(fc);
    const vec2 uv = fc * c5[36].xy;
    // the closest of the four corner depths (stored as 1 - depth), in the module's order with strict compares
    const vec4 d = 1.0 - textureGatherOffsets(t_depth, nan0(uv), ivec2[](ivec2(-1), ivec2(1, -1), ivec2(-1, 1), ivec2(1)));
    float z = d.x; vec2 o = vec2(-1.0);
    if (d.y < z) { z = d.y; o = vec2(1.0, -1.0); }
    if (d.z < z) { z = d.z; o = vec2(-1.0, 1.0); }
    if (d.w < z) { o = vec2(1.0); }
    const vec2 vel = textureLod(t_vel, nan0(fma(o, c3[0].zw, uv)), 0.0).xy;
    const vec2 vt = vel * c3[0].xy;
    const float vk = clamp(fma(vt.y, vt.y, vt.x * vt.x), 0.0, 1.0);
    // the history: five bilinear taps of the Catmull-Rom filter
    vec3 prev;
    {
        const vec2 rz = 1.0 / c3[1].zw;
        const vec2 tcp = uv - vel;
        const vec2 iuv = floor(fma(rz, tcp, vec2(c1[0].z))) + 0.5;
        const vec2 f = fma(rz, tcp, -iuv);
        const vec2 f2 = f * f;
        const vec2 w0 = fma(fma(f, f2, f), vec2(-0.5), f2);
        const vec2 w1 = fma(f2, fma(f, vec2(1.5), vec2(-2.5)), vec2(c1[0].w));
        const vec2 w3 = fma(f, f2, -f2) * 0.5;
        const vec2 w2 = (-w0 - w1) - w3 + 1.0;
        const vec2 wm = w1 + w2;
        const vec2 t0 = fma(iuv, c3[1].zw, -c3[1].zw);
        const vec2 t1 = fma(w2, 1.0 / wm, iuv) * c3[1].zw;
        const vec2 t2 = (iuv + 2.0) * c3[1].zw;
        const float s0 = wm.x * w0.y, s1 = w0.x * wm.y, s2 = wm.x * wm.y, s3 = w3.x * wm.y, s4 = wm.x * w3.y;
        const float rs = 1.0 / ((((s1 + s0) + s2) + s3) + s4);
        prev  = textureLod(t_hist, nan0(vec2(t0.x, t1.y)), 0.0).xyz * (s1 * rs);
        prev += textureLod(t_hist, nan0(vec2(t1.x, t0.y)), 0.0).xyz * (s0 * rs);
        prev += textureLod(t_hist, nan0(t1), 0.0).xyz * (s2 * rs);
        prev += textureLod(t_hist, nan0(vec2(t2.x, t1.y)), 0.0).xyz * (s3 * rs);
        prev += textureLod(t_hist, nan0(vec2(t1.x, t2.y)), 0.0).xyz * (s4 * rs);
    }
    // the neighbourhood: tone-mapped 3x3 folded one texel at a time
    const mediump vec3 cc = texelFetch(t_color, ip, 0).xyz;
    const mediump vec3 dob = clamp(cc - texelFetch(t_opaque, ip, 0).xyz, 0.0, 1.0);
    const mediump float tk = max(dob.x, max(dob.y, dob.z));
    const mediump vec3 M = tmap(cc);
    mediump vec3 s1 = vec3(0.0), s2 = vec3(0.0);
    mediump float wc = c5[34].x;
    mediump vec3 cur = M * wc;
#define NB(OFF, W) { const mediump vec3 n = tmap(texelFetchOffset(t_color, ip, 0, OFF).xyz); const mediump vec3 dd = n - M; s1 += dd; const mediump vec3 de = dd * 64.0; s2 = fma(de, de, s2); \
                     mediump float ww = W; cur = fma(n, vec3(ww), cur); }
    NB(ivec2(-1, 0), c5[33].w)
    NB(ivec2(0, -1), c5[33].y)
    NB(ivec2(1, 0), c5[34].y)
    NB(ivec2(0, 1), c5[34].w)
    NB(ivec2(-1, -1), c5[33].x)
    NB(ivec2(1, -1), c5[33].z)
    NB(ivec2(-1, 1), c5[34].z)
    NB(ivec2(1, 1), c5[35].x)
#undef NB
    const highp vec3 m1 = vec3(s1) * c1[0].y;
    const vec3 mu = vec3(M) + vec3(m1);
    const vec3 sg = sqrt(max(vec3(0.0), fma(-m1, m1, vec3(s2) * (c1[0].y * (1.0 / 4096.0)))));
    const vec3 cmin = fma(sg, vec3(-c5[250].x), mu), cmax = fma(sg, vec3(c5[250].x), mu);
    // the history into the tone-mapped space, clamped to the box (the module's max(lo, min(hi, x))), blended, back
    const float pm = max(prev.z, max(prev.x, prev.y));
    const vec3 pt = clamp(prev * (1.0 / fma(pm, c1[0].x, 2.0)), 0.0, 1.0);
    const vec3 pc = max(cmin, min(cmax, pt));
    const float w = clamp(fma(vk, c5[249].z, fma(float(tk), c5[249].w, c5[249].y)), 0.0, 1.0);
    const vec3 fr = fma(vec3(cur) - pc, vec3(w), pc);
    const float fm = max(fr.z, max(fr.x, fr.y));
    o_color = vec4((fr * 2.0) * (1.0 / fma(fm, c1[1].x, 1.0)), 0.0);
}
