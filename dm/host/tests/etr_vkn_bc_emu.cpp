// [ETERNAL route B 4.3 27.11] Host test helper of etr_vkn_bc_test.c: the GPU BC decoder (xbg_bc_decode.comp over xbg_bc_gpu.glsl) and the
// ASTC 4x4 encoder (xbg_bc_astc_encode.comp over xbg_bc_astc.glsl) compiled as C++ through glsl_shim.h, exactly as the port-common module's
// own host tests do (dm/gfx/vulkan/engine/tests in DOS2 wt-vk: bc_gpu_decode_test.cpp, bc_astc_encode_test.cpp), so the mock Vulkan can run
// vkn_bcgpu.c's dispatches on the CPU (the test's mk_cs_user): the region table walk of both main()s line by line. Also the reference the
// test checks images against (one block decoded / encoded by the same code) and the ASTC reference decoder.
#include "../../gfx/vulkan/engine/tests/glsl_shim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <vulkan/vulkan.h>
extern "C" {
#include "../../gfx/vulkan/engine/xbg_texture.h"
}
#include "../../gfx/vulkan/engine/xbg_bc_gpu.h"

#define XBG_HOST 1
static uint XBG_FMT = 0x41u, XBG_OPT = 0u;
#include "../../gfx/vulkan/engine/xbg_bc_gpu.glsl"

typedef gvec<float, 2> vec2; typedef gvec<float, 3> vec3; typedef gvec<float, 4> vec4;
static inline float xbg_abs_f(float x) {return x < 0 ? -x : x;}
static inline float min(float a, float b) {return a < b ? a : b;}
static inline float clamp(float x, double lo, double hi) {return x < float(lo) ? float(lo) : x > float(hi) ? float(hi) : x;}
static inline float mix(float a, float b, float t) {return a * (1.0f - t) + b * t;}
template<int N> gvec<float, N> min(const gvec<float, N> &a, const gvec<float, N> &b) {gvec<float, N> r; for(int i = 0; i < N; i++) r.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i]; return r;}
template<int N> gvec<float, N> max(const gvec<float, N> &a, const gvec<float, N> &b) {gvec<float, N> r; for(int i = 0; i < N; i++) r.v[i] = a.v[i] > b.v[i] ? a.v[i] : b.v[i]; return r;}
template<int N> float dot(const gvec<float, N> &a, const gvec<float, N> &b) {float s = 0; for(int i = 0; i < N; i++) s += a.v[i] * b.v[i]; return s;}
struct mat4 { vec4 c[4]; explicit mat4(double s) {for(int j = 0; j < 4; j++) {c[j] = vec4(0.0f); c[j].v[j] = float(s);}} };
static inline mat4 outerProduct(const vec4 &col, const vec4 &row) {mat4 m(0.0); for(int j = 0; j < 4; j++) m.c[j] = col * row.v[j]; return m;}
static inline mat4 &operator+=(mat4 &a, const mat4 &b) {for(int j = 0; j < 4; j++) a.c[j] += b.c[j]; return a;}
static inline vec4 operator*(const mat4 &m, const vec4 &v) {vec4 r(0.0f); for(int j = 0; j < 4; j++) r += m.c[j] * v.v[j]; return r;}

#include "../../gfx/vulkan/engine/xbg_bc_astc_tables.h"
static uint XBG_ASTC_CANDS = 3u;
static const uint8_t *g_texels;
static vec4 xbg_astc_texel(uint i) {assert(i < 16); const uint8_t *p = g_texels + i * 4; return vec4(float(p[0]), float(p[1]), float(p[2]), float(p[3]));}
static uint xbg_astc_table(uint i) {assert(i < 2569); return xbg_bc_astc_tables[i];}
#define abs xbg_abs_f
#include "../../gfx/vulkan/engine/xbg_bc_astc.glsl"
#undef abs
#include "../../gfx/vulkan/engine/xbg_bc_astc.h"

extern "C" void etr_bc_emu_decode_block(uint32_t fmt, const uint8_t *blk, uint32_t bb, uint8_t out[64]) {   // 16 RGBA8 texels, row-major
    XBG_FMT = fmt; XBG_OPT = 0; uint32_t w[4] = {0, 0, 0, 0}; memcpy(w, blk, bb); uvec4 p(w[0], w[1], w[2], w[3]);
    for(int r = 0; r < 4; r++) {XbgRow q = xbg_bc_row(p, r, 4); const uint32_t v[4] = {q.lo.x, q.lo.y, q.lo.z, q.lo.w}; memcpy(out + r * 16, v, 16);}
}
extern "C" void etr_bc_emu_encode_block(uint32_t nvn, const uint8_t texels[64], const uint8_t *blk, uint32_t bb, uint8_t out[16]) {
    const uint32_t flags = xbg_bc_astc_flags(nvn), direct = flags & 3u; uint32_t w[4] = {0, 0, 0, 0}; if (direct) memcpy(w, blk, bb);
    XBG_ASTC_CANDS = 3u; g_texels = texels; uvec4 o = xbg_astc_encode(direct, uvec4(w[0], w[1], w[2], w[3]));
    const uint32_t r[4] = {o.x, o.y, o.z, o.w}; memcpy(out, r, 16);
}
extern "C" int etr_bc_emu_astc_decode(const uint8_t blk[16], uint8_t out[64]) { return xbg_bc_astc_decode(blk, out) ? 1 : 0; }
extern "C" double etr_bc_emu_mse(const uint8_t a[64], const uint8_t b[64]) { return xbg_bc_astc_mse(a, b); }

// xbg_bc_decode.comp main() for every invocation g < pc.blocks (fmt = the specialization constant XBG_FMT; XBG_OPT 0)
extern "C" int etr_bc_emu_dispatch_decode(uint32_t fmt, const uint32_t *src, uint64_t src_words, uint32_t *dst, uint64_t dst_words, const uint32_t pc[4]) {
    XBG_FMT = fmt; XBG_OPT = 0;
    const uint32_t regions = pc[0], blocks = pc[1], bpp = pc[2], bw = pc[3];
    if (!regions || bpp != 4) return -1;
    for (uint32_t g = 0; g < blocks; g++) {
        uint32_t lo = 0, hi = regions - 1;
        while (lo < hi) { const uint32_t mid = (lo + hi + 1) >> 1; if (src[mid * 8] <= g) lo = mid; else hi = mid - 1; }
        const uint32_t R = lo * 8, local = g - src[R], bx_n = src[R + 1], per = src[R + 2], by_n = src[R + 3];
        const uint32_t z = local / per, rem = local - z * per, by = rem / bx_n, bx = rem - by * bx_n;
        const uint64_t s = (uint64_t)src[R + 4] + (uint64_t)local * bw;
        if (s + bw > src_words) return -2;
        uvec4 p(src[s], src[s + 1], bw == 4 ? src[s + 2] : 0u, bw == 4 ? src[s + 3] : 0u);
        const uint32_t row_words = src[R + 6]; const uint64_t base = (uint64_t)src[R + 5] + (uint64_t)(z * by_n + by) * 4u * row_words + bx * bpp;
        for (int r = 0; r < 4; r++) {
            const uint64_t at = base + (uint64_t)r * row_words; if (at + 4 > dst_words) return -3;
            XbgRow q = xbg_bc_row(p, r, bpp); dst[at] = q.lo.x; dst[at + 1] = q.lo.y; dst[at + 2] = q.lo.z; dst[at + 3] = q.lo.w;
        }
    }
    return 0;
}
// xbg_bc_astc_encode.comp main() for g in [pc.first, pc.end) (cands = the specialization constant)
extern "C" int etr_bc_emu_dispatch_encode(uint32_t cands, const uint32_t *src, uint64_t src_words, const uint32_t *rgba, uint64_t rgba_words, uint32_t *dst, uint64_t dst_words, const uint32_t pc[4]) {
    XBG_ASTC_CANDS = cands ? cands : 3u;
    const uint32_t regions = pc[0], first = pc[1], end = pc[2], flags = pc[3];
    if (!regions) return -1;
    for (uint32_t g = first; g < end; g++) {
        uint32_t lo = 0, hi = regions - 1;
        while (lo < hi) { const uint32_t mid = (lo + hi + 1) >> 1; if (src[mid * 8] <= g) lo = mid; else hi = mid - 1; }
        const uint32_t R = lo * 8, local = g - src[R], bx_n = src[R + 1], per = src[R + 2], by_n = src[R + 3];
        const uint32_t z = local / per, rem = local - z * per, by = rem / bx_n, bx = rem - by * bx_n;
        const uint32_t row = src[R + 6]; const uint64_t t0 = (uint64_t)src[R + 5] + (uint64_t)(z * by_n + by) * 4u * row + bx * 4u;
        uint8_t tex[64];
        for (int i = 0; i < 16; i++) { const uint64_t at = t0 + (uint64_t)(i >> 2) * row + (i & 3); if (at >= rgba_words) return -2; memcpy(tex + i * 4, &rgba[at], 4); }
        const uint32_t direct = flags & 3u, bwd = (flags >> 8) & 255u; uvec4 bc(0u);
        if (direct) { const uint64_t s = (uint64_t)src[R + 4] + (uint64_t)local * bwd; if (s + bwd > src_words) return -3; bc.x = src[s]; bc.y = src[s + 1]; if (bwd == 4) { bc.z = src[s + 2]; bc.w = src[s + 3]; } }
        g_texels = tex; uvec4 o = xbg_astc_encode(direct, bc);
        if ((uint64_t)g * 4 + 4 > dst_words) return -4;
        dst[g * 4] = o.x; dst[g * 4 + 1] = o.y; dst[g * 4 + 2] = o.z; dst[g * 4 + 3] = o.w;
    }
    return 0;
}
