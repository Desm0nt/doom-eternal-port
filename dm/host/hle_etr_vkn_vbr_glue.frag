#version 450
// [ETERNAL route B 5.20 V1 2.12] The glue of the visibility buffer's resolve module (hle_etr_vkn_vbr_spv.h has what and why). Compiled
// to hle_etr_vkn_vbr_glue.inc (both depth conventions: -DVBR_REVERSE=1 / 0); hle_etr_vkn_vbr_spv.c merges it with the program's merged
// vertex and fragment modules, finds what it needs here BY NAME (vbr_a, vbr_b, the vbr_* globals - keep the names), drops this main and
// writes its own: vbr_a(); the vertex stage x3; vbr_b(); the fragment stage. Set 3 is patched to the program's set + 1.
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_samplerless_texture_functions : require
#ifndef VBR_REVERSE
#define VBR_REVERSE 1
#endif
// the push constants (32 bytes: the layout's range): the table's device address, the bucket of this resolve draw, the viewport of OPAQUE
layout(push_constant) uniform VbrPc { uvec2 tab; uint bucket; uint pad; vec4 vp; } vbr_pc;
layout(set = 3, binding = 1) uniform utexture2D vbr_id;   // slot << 18 | triangle; 0xffffffff = none
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer VbrW { uint w[]; };
uvec4 vbr_rec[12];   // the entry's record vectors
uint vbr_vidx[3];    // the triangle's vertex indices (+ vertexOffset)
vec4 vbr_pos[3];     // the vertex stage's gl_Position of each corner
vec4 vbr_v[24];      // the vertex stage's varyings: corner * 8 + slot
vec4 vbr_i[8];       // interpolated at the pixel
vec4 vbr_dx[8];      // their derivatives
vec4 vbr_dy[8];
vec4 vbr_fc;         // gl_FragCoord as the rasterizer gives it (x, y, z, 1 / w) and its derivatives
vec4 vbr_fcdx;
vec4 vbr_fcdy;

void vbr_a() {
    const uint id = texelFetch(vbr_id, ivec2(gl_FragCoord.xy), 0).x;
    if (id == 0xffffffffu) discard;
    const uint st = id >> 17, tri = id & 0x1ffffu;   // the pre-pass bracket's stamp (15 bits), the triangle
    VbrW t = VbrW(vbr_pc.tab);
    VbrW mp = VbrW(uvec2(t.w[0], t.w[1]));            // stamp -> its occlusion slot + 1 (written when the bracket was listed; 0 = none)
    const uint sl = mp.w[st];
    if (sl == 0u) discard;
    const uint s = t.w[16u + sl - 1u];
    if ((s >> 16) != vbr_pc.bucket || (s & 0xffffu) == 0u) discard;
    const uint e = 16u + 16384u + ((s & 0xffffu) - 1u) * 64u;
    const uint cnt = t.w[e + 1u], first = t.w[e + 2u], wide = t.w[e + 3u];
    if (tri * 3u + 3u > cnt) discard;
    VbrW ib = VbrW(uvec2(t.w[e + 4u], t.w[e + 5u]));
    const uint vo = t.w[e + 6u];
    for (uint k = 0u; k < 3u; k++) {
        const uint q = first + tri * 3u + k;
        vbr_vidx[k] = (wide != 0u ? ib.w[q] : (ib.w[q >> 1] >> ((q & 1u) * 16u)) & 0xffffu) + vo;
    }
    for (uint v = 0u; v < 12u; v++) {
        const uint b = e + 8u + 4u * v;
        vbr_rec[v] = uvec4(t.w[b], t.w[b + 1u], t.w[b + 2u], t.w[b + 3u]);
    }
}

void vbr_b() {
    const vec2 px = gl_FragCoord.xy;
    const vec4 vp = vbr_pc.vp;
    const float sx = 2.0 / vp.z, sy = 2.0 / vp.w;
    const float xn = (px.x - vp.x) * sx - 1.0, yn = (px.y - vp.y) * sy - 1.0;
    const vec3 X = vec3(vbr_pos[0].x, vbr_pos[1].x, vbr_pos[2].x), Y = vec3(vbr_pos[0].y, vbr_pos[1].y, vbr_pos[2].y);
    const vec3 Z = vec3(vbr_pos[0].z, vbr_pos[1].z, vbr_pos[2].z), W = vec3(vbr_pos[0].w, vbr_pos[1].w, vbr_pos[2].w);
    // the barycentrics l: sum l_k (X_k - xn W_k) = 0, sum l_k (Y_k - yn W_k) = 0, sum l_k = 1 -> l ~ a x c
    const vec3 a = X - xn * W, c = Y - yn * W;
    const vec3 cr = cross(a, c);
    const float S = cr.x + cr.y + cr.z;
    if (!(abs(S) > 1e-30)) discard;
    const vec3 l = cr / S;
    const vec3 dcx = cross(-sx * W, c), dcy = cross(a, -sy * W);   // d(a x c)/dx, d/dy (a depends on x only, c on y only)
    const vec3 lx = (dcx - l * (dcx.x + dcx.y + dcx.z)) / S, ly = (dcy - l * (dcy.x + dcy.y + dcy.z)) / S;
    for (int s = 0; s < 8; s++) {
        const vec4 v0 = vbr_v[s], v1 = vbr_v[8 + s], v2 = vbr_v[16 + s];
        vbr_i[s] = l.x * v0 + l.y * v1 + l.z * v2;
        vbr_dx[s] = lx.x * v0 + lx.y * v1 + lx.z * v2;
        vbr_dy[s] = ly.x * v0 + ly.y * v1 + ly.z * v2;
    }
    const float zw = dot(l, Z), ww = dot(l, W);
    const float z = zw / ww, iw = 1.0 / ww;
    const float zx = (dot(lx, Z) - z * dot(lx, W)) / ww, zy = (dot(ly, Z) - z * dot(ly, W)) / ww;
    vbr_fc = vec4(px, z, iw);
    vbr_fcdx = vec4(1.0, 0.0, zx, -dot(lx, W) * iw * iw);
    vbr_fcdy = vec4(0.0, 1.0, zy, -dot(ly, W) * iw * iw);
    const float m = max(abs(z) * (1.0 / 32768.0), 1.0 / 4194304.0);   // the margin towards the eye (the triangle's own depth passes, one behind it not)
#if VBR_REVERSE
    gl_FragDepth = z + m;
#else
    gl_FragDepth = z - m;
#endif
}

void main() { vbr_a(); vbr_b(); }
