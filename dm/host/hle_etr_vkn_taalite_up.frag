#version 450
// [ETERNAL route B, roadmap 5.7 2.12] DM_VK_NATIVE_TAALITE: our own fragment stage for the game's last pass `drawviewcolorupsample`
// (fragment key 075e875d58d544ba, END_FRAME, one full-screen draw into the window texture): the post result (sRGB-encoded) through the
// game's cubic B-spline (four bilinear taps) and its sharpening, the interface layer added in linear light (decode both, scene * (1 - a)
// + interface, encode), the display gamma. Same interface as the translated module (the support block not used), same taps, the same
// arithmetic in 32 bits. One change: where the interface texel is all zero (most of the screen) the decode -> add nothing -> encode
// round trip is skipped - it gives back its input (the thresholds 0.04045 / 0.003131 meet, s in [0, 1] after the clamp), so the value
// differs from the module's by its fp32 rounding only. Mali-G52: 62 -> 32 registers (full occupancy), 7.3 -> 4.0 arithmetic cycles a
// pixel without the interface; A750: 8 -> 6 registers.
// Regenerate hle_etr_vkn_taalite_spv.inc: python dm/host/tests/taalite/gen.py (the host test checks it is current).
layout(set = 0, binding = 22, std140) uniform fp_c3 { vec4 c3[4096]; };   // the instance block: 1 / output size (1.zw), source size (2.xy), sharpening (3.z), gamma (4.z)
layout(set = 0, binding = 28, std140) uniform fp_c1 { vec4 c1[4096]; };   // the module's own constants: 3, 1/6, 4, -3; 0.04045, 1/1.055, 0.003131, 1.055
layout(set = 0, binding = 10) uniform highp sampler2D t_scene;   // the post result (linear filter)
layout(set = 0, binding = 16) uniform highp sampler2D t_ui;      // the interface layer (RGBA8, premultiplied)
layout(location = 0) out vec4 o_color;

vec2 nan0(vec2 p) { return mix(p, vec2(0.0), isnan(p)); }   // the translator's rule for sample coordinates (Maxwell: NaN -> 0)
vec3 dec(vec3 s) {   // sRGB -> linear, the module's form
    return mix(exp2(log2(fma(s, vec3(c1[1].y), vec3(0.0521326996386051177978515625))) * 2.400000095367431640625), s * 0.077399380505084991455078125, lessThanEqual(s, vec3(c1[1].x)));
}
vec3 enc(vec3 x) {   // linear -> sRGB, the module's form
    return mix(x * 12.9200000762939453125, fma(exp2(log2(abs(x)) * 0.4166666567325592041015625), vec3(c1[1].w), vec3(-0.054999999701976776123046875)), greaterThan(x, vec3(c1[1].z)));
}

void main() {
    const vec2 fc = trunc(vec2(gl_FragCoord.x, gl_FragCoord.y)) + 0.5;   // route B: support block render scale 1 (draw.c support_of); .x / .y for the compute form
    const vec2 uv = fc * c3[1].zw;
    const vec2 a = fma(uv, c3[2].xy, vec2(0.5));
    const vec2 fl = floor(a);
    const vec2 f = a - fl;
    // the game's cubic B-spline as four bilinear taps (its own arithmetic, the translated module's names in brackets)
    const float k6 = 0.16666667163372039794921875;
    const vec2 f2 = f * f, f3 = f * f2;
    const vec2 wr = fma(f * fma(f, fma(f, vec2(-3.0), vec2(3.0)), vec2(c1[0].x)), vec2(c1[0].y), f3 * k6) + k6;   // right pair w2 + w3 [_150 _152]
    const vec2 w16 = fma(f2, fma(f, vec2(3.0), vec2(-6.0)), vec2(c1[0].z));                                     // 6 w1 [_112 _124]
    const vec2 wl = fma(f * fma(f, 3.0 - f, vec2(c1[0].w)), vec2(c1[0].y), w16 * k6) + k6;                      // left pair w0 + w1 [_156 _160]
    const vec2 ri = 1.0 / c3[2].xy;
    const vec2 cr = ri * ((fl + fma(f3 * (1.0 / wr), vec2(c1[0].y), vec2(1.0))) - 0.5);
    const vec2 cl = ri * ((fl + fma(w16 * (1.0 / wl), vec2(c1[0].y), vec2(-1.0))) - 0.5);
    const vec3 trr = textureLod(t_scene, nan0(cr), 0.0).xyz;
    const vec3 trl = textureLod(t_scene, nan0(vec2(cr.x, cl.y)), 0.0).xyz;
    const vec3 tlr = textureLod(t_scene, nan0(vec2(cl.x, cr.y)), 0.0).xyz;
    const vec3 tll = textureLod(t_scene, nan0(cl), 0.0).xyz;
    const vec3 ctr = textureLod(t_scene, nan0(uv), 0.0).xyz;
    const vec4 ui = textureLod(t_ui, nan0(uv), 0.0);
    const vec3 bl = fma(vec3(wl.y), fma(vec3(wl.x), tll, wr.x * trl), wr.y * fma(vec3(wl.x), tlr, wr.x * trr));
    const vec3 s = clamp(fma(ctr - bl, vec3(c3[3].z), bl), 0.0, 1.0);
    vec3 y;
    if (ui == vec4(0.0)) y = s;   // nothing of the interface here: decode, add nothing, encode = the same value
    else y = enc(fma(vec3(ui.w), -dec(s), dec(s)) + dec(ui.xyz));
    const float gm = c3[4].z;
    if (gm != 1.0 || isnan(gm)) y = exp2(log2(abs(y)) * gm);
    o_color = vec4(y, 1.0);
}
