// [ETERNAL route B, roadmap 5.7 2.12] Host test of our own fragment modules of the TAA resolve and of the last pass
// (hle_etr_vkn_taalite_spv.c / .inc, DM_VK_NATIVE_TAALITE):
//   table    the resource table of each module = its SPIR-V's decorated resources (binding, descriptor kind); RelaxedPrecision only in
//            the TAA module; both in the class of the compute form (hle_etr_vkn_post_spv.c: the =2 comparison runs it as a dispatch)
//   iface    the bundles of both packs fit; a bundle with a resource missing / of another type / source / slot / an array does not
//   interp   the SPIR-V interpreter (spv_interp.inc) runs the player's translated module (TL_PACK: <key>.xgs) and ours on the same model
//            of the frame: textures as functions of the texel (R11G11B10F / RG16F / D24 / RGBA8 quantised; the history and the post
//            result filtered bilinearly, velocity / interface nearest, gathers and fetches with their constant offsets), the blocks
//            as the game fills them (filter weights, sizes, TAA factors, sharpening, gamma; the module's own c1 from the bundle; the
//            render scale 1). Ours runs in 32 bits and with 16 bits emulated on its RelaxedPrecision results (RTE, flush below
//            2^-14: the GPU's mediump). Measured: the difference in 8-bit display steps - TAA through x / (1 + x) and sRGB, the last
//            pass as it is (its output is the display value) - largest and mean, by range (LDR, HDR 16, HDR 64 with bright specks).
//   chain    (-DTL_CHAIN) ours through the graphics chain of hle_etr_vkn_spv.cpp (as gbuild does) - run again, written to TL_OUT with
//            its compute form for spirv-val.
//   experiments: TL_OURS_TAA / TL_OURS_UP=<file.spv> another module of ours; TL_DUMP=1 the first outputs of both; TL_SEEDS scenes per range.
// Ends with "etr_vkn_taalite_test: N checks, 0 failed" (exit 0). Build + run: etr_vkn_taalite_test.sh.
#include "../hle_etr_vkn_taalite_spv.h"
#include "../hle_etr_vkn_post_spv.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#include "spv_interp.inc"

#ifdef TL_CHAIN
extern "C" size_t etr_vkn_spv_graphics_key(const uint32_t *w, size_t n, uint32_t stage, uint64_t key, uint32_t spv_bytes, uint32_t *applied, uint32_t **out);
extern "C" {   // (the chain's device facts: none here - its defaults, as the 4.8 test)
const void *vkn_device(void) { return nullptr; }
void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
}
#endif

// ------------------------------------------------------------------------------------------------ bundles
struct Bundle { bool ok = false; std::vector<uint32_t> spv; std::vector<uint8_t> binds; uint32_t nb = 0; std::vector<uint32_t> c1; };
static Bundle read_bundle(const char *dir, uint64_t key) {
    Bundle b; if (!dir || !*dir) return b;
    char p[1024]; snprintf(p, sizeof p, "%s/%016llx.xgs", dir, (unsigned long long)key);
    FILE *f = fopen(p, "rb"); if (!f) return b;
    std::vector<uint8_t> d; uint8_t buf[65536]; size_t r; while ((r = fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + r); fclose(f);
    uint32_t h[8]; if (d.size() < 32) return b; memcpy(h, d.data(), 32);
    const uint64_t off = 32 + 32ull * h[3] + 4ull * h[4] + h[5];
    if (h[0] != 0x31534758 || h[1] != 1 || off + h[6] != d.size() || h[6] % 4) return b;
    b.binds.assign(d.begin() + 32, d.begin() + 32 + 32 * h[3]); b.nb = h[3];
    b.c1.resize(h[5] / 4); memcpy(b.c1.data(), d.data() + 32 + 32ull * h[3] + 4ull * h[4], h[5] & ~3u);
    b.spv.resize(h[6] / 4); memcpy(b.spv.data(), d.data() + off, h[6]);
    b.ok = true; return b;
}

// ------------------------------------------------------------------------------------------------ the module's resources
struct Res { uint32_t binding, kind; };   // kind: 1 sampled image, 6 uniform block
static std::vector<Res> resources(const uint32_t *w, size_t n) {
    std::unordered_map<uint32_t, uint32_t> bind, set, ptr_pointee, ptr_sc, var_type, is_simg, is_block_struct;
    std::vector<uint32_t> vars;
    for (size_t i = 5; i < n;) {
        const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break;
        if (o == 71 && c >= 4 && w[i + 2] == 33) bind[w[i + 1]] = w[i + 3];
        if (o == 71 && c >= 4 && w[i + 2] == 34) set[w[i + 1]] = w[i + 3];
        if (o == 71 && c >= 3 && w[i + 2] == 2) is_block_struct[w[i + 1]] = 1;
        if (o == 27) is_simg[w[i + 1]] = 1;
        if (o == 32) { ptr_sc[w[i + 1]] = w[i + 2]; ptr_pointee[w[i + 1]] = w[i + 3]; }
        if (o == 59 && w[i + 3] != 7) { vars.push_back(w[i + 2]); var_type[w[i + 2]] = w[i + 1]; }
        i += c;
    }
    std::vector<Res> r;
    for (uint32_t v : vars) {
        if (!bind.count(v)) continue;
        CHECK_EQ(set.count(v) ? set[v] : 99, 0);
        const uint32_t pt = ptr_pointee[var_type[v]], sc = ptr_sc[var_type[v]];
        r.push_back({bind[v], sc == 0 && is_simg.count(pt) ? 1u : sc == 2 && is_block_struct.count(pt) ? 6u : 0u});
    }
    std::sort(r.begin(), r.end(), [](const Res &a, const Res &b) { return a.binding < b.binding; });
    return r;
}
static int count_relaxed(const uint32_t *w, size_t n) {
    int k = 0; for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break; if (o == 71 && c >= 3 && w[i + 2] == 0) k++; i += c; }
    return k;
}

// ------------------------------------------------------------------------------------------------ the frame model
static float hf(uint32_t a, uint32_t b, uint32_t c) { return interp::unit(interp::hsh(a, b, c)); }
static float qfloat(float v, int mbits, float maxv) {   // an unsigned small float (5-bit exponent, bias 15), round to nearest
    if (!(v > 0)) return 0.0f;
    if (v >= maxv) return maxv;
    if (v < 6.103515625e-05f) { const float ulp = std::ldexp(1.0f, -14 - mbits); return std::nearbyint(v / ulp) * ulp; }
    int e; std::frexp(v, &e); const float ulp = std::ldexp(1.0f, e - 1 - mbits);
    return std::min(maxv, std::nearbyint(v / ulp) * ulp);
}
static float q11(float v) { return qfloat(v, 6, 65024.0f); }
static float q10(float v) { return qfloat(v, 5, 64512.0f); }
static float q8(float v) { return std::nearbyint(std::min(1.0f, std::max(0.0f, v)) * 255.0f) / 255.0f; }
struct Scene {
    int kind = ETR_TL_TAA, regime = 0; uint32_t seed = 1;
    int W = 160, H = 96, Ws = 160, Hs = 96;   // the output (TAA: every texture) / the post result of the last pass
    float fw[9], blend, velk, transk, aabb, sharp, gamma;
    std::vector<uint32_t> c1;
};
static Scene g_sc;
static std::unordered_map<uint32_t, uint32_t> g_bind;   // variable -> binding of the module being run
static void bindings_of(const uint32_t *w, size_t n) {
    g_bind.clear();
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break; if (o == 71 && c >= 4 && w[i + 2] == 33) g_bind[w[i + 1]] = w[i + 3]; i += c; }
}
static float scale_of(int regime) { return regime == 0 ? 1.0f : regime == 1 ? 16.0f : 64.0f; }
static float scene_c(int x, int y, int c, uint32_t salt) {   // the HDR scene: objects (7 x 5 blocks), a gradient, noise, bright specks
    const uint32_t s = g_sc.seed * 7u + salt;
    const int bx = (x + (int)(g_sc.seed % 5)) / 7, by = (y + (int)(g_sc.seed % 3)) / 5;
    const float base = hf((uint32_t)(bx * 131 + by), (uint32_t)c, s), grad = 0.5f + 0.5f * std::sin(0.07f * (float)x + 0.11f * (float)y + (float)c);
    float v = base * (0.6f * grad + 0.4f * hf((uint32_t)(x * 977 + y), (uint32_t)c + 7, s));
    if (g_sc.regime == 2 && hf((uint32_t)(x * 31 + y), 99, s) < 0.04f) v *= 30.0f;
    v *= scale_of(g_sc.regime);
    return c == 2 ? q10(v) : q11(v);
}
static float texel(uint32_t b, int x, int y, int c, bool *in) {   // binding -> the texel (TAA / last pass)
    const int W = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Ws : g_sc.W, H = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Hs : g_sc.H;
    *in = x >= 0 && y >= 0 && x < W && y < H;
    if (!*in) return 0.0f;
    if (g_sc.kind == ETR_TL_TAA) {
        const int bx = x / 6, by = y / 4;
        switch (b) {
        case 10: case 16: return c < 3 ? scene_c(x, y, c, 0) : 1.0f;
        case 34: {   // the scene before the translucent pass: the same, less a translucent layer on some objects
            if (c >= 3) return 1.0f;
            const float t = hf((uint32_t)(bx * 17 + by), 5, g_sc.seed) < 0.3f ? hf((uint32_t)(x + 3 * y), (uint32_t)c, g_sc.seed + 11) * 0.4f * scale_of(g_sc.regime) : 0.0f;
            const float v = std::max(0.0f, scene_c(x, y, c, 0) - t); return c == 2 ? q10(v) : q11(v);
        }
        case 40: {   // the history: the scene moved by a pixel or two, a little different (ghost / light change)
            if (c >= 3) return 1.0f;
            const int dx = (int)(g_sc.seed % 3) - 1, dy = (int)(g_sc.seed / 3 % 3) - 1;
            const float v = scene_c(x + dx, y + dy, c, 0) * (0.85f + 0.3f * hf((uint32_t)(x * 5 + y), (uint32_t)c, g_sc.seed + 23)); return c == 2 ? q10(v) : q11(v);
        }
        case 22: {   // depth: a plane per object, D24
            const float d = 0.85f + 0.14f * hf((uint32_t)(bx * 7 + by * 3), 1, g_sc.seed) + 0.0001f * (float)(x + y);
            return std::nearbyint(std::min(1.0f, d) * 16777215.0f) / 16777215.0f;
        }
        case 28: {   // velocity (uv units) per object, RG16F; a third of them still
            if (c >= 2) return 0.0f;
            if (hf((uint32_t)(bx + by * 29), 3, g_sc.seed) < 0.33f) return 0.0f;
            const float big = hf((uint32_t)(bx * 3 + by), 4, g_sc.seed) < 0.2f ? 10.0f : 1.0f;
            return h16((hf((uint32_t)(bx * 11 + by), (uint32_t)c, g_sc.seed + 41) - 0.5f) * 0.01f * big);
        }
        default: return 0.0f;
        }
    }
    switch (b) {   // the last pass
    case 10: {   // the post result: sRGB-encoded [0, 1], R11G11B10F
        if (c >= 3) return 1.0f;
        const float v = 0.5f + 0.35f * std::sin(0.13f * (float)x + 0.07f * (float)y * (float)(c + 1)) + 0.15f * (hf((uint32_t)(x * 977 + y), (uint32_t)c, g_sc.seed) - 0.5f);
        return c == 2 ? q10(std::min(1.0f, std::max(0.0f, v))) : q11(std::min(1.0f, std::max(0.0f, v)));
    }
    case 16: {   // the interface: premultiplied RGBA8 panels, zero elsewhere (a third of the panels fully opaque)
        if (((x / 9 + y / 7 + (int)g_sc.seed) % 4) != 0) return 0.0f;
        const float a = hf((uint32_t)(x / 9), (uint32_t)(y / 7), g_sc.seed) < 0.33f ? 1.0f : q8(hf((uint32_t)(x / 9 + 5), (uint32_t)(y / 7), g_sc.seed));
        return c == 3 ? a : q8(a * hf((uint32_t)(x * 3 + y), (uint32_t)c, g_sc.seed + 3));
    }
    default: return 0.0f;
    }
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float tex_clamped(uint32_t b, int x, int y, int c) {
    const int W = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Ws : g_sc.W, H = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Hs : g_sc.H;
    bool in; return texel(b, clampi(x, 0, W - 1), clampi(y, 0, H - 1), c, &in);
}
static bool linear_of(uint32_t b) { return g_sc.kind == ETR_TL_TAA ? b == 40 : b == 10; }   // the game's sampler words 900 (linear clamp) / 918 (nearest)
static void ivec2_of(const interp::Mod &m, uint32_t id, int *x, int *y) { *x = (int32_t)m.cval[id].w[0]; *y = (int32_t)m.cval[id].w[1]; }
static bool img_model(const interp::Run &R, uint32_t var, uint32_t op, const interp::V &co, uint32_t k, bool fl, uint32_t *out) {
    auto it = g_bind.find(var); if (it == g_bind.end() || !fl) return false;
    const uint32_t b = it->second; const uint32_t *x = interp::g_img_x; const uint32_t c = interp::g_img_c;
    const int W = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Ws : g_sc.W, H = g_sc.kind == ETR_TL_UP && b == 10 ? g_sc.Hs : g_sc.H;
    float v = 0;
    if (op == 95) {   // texelFetch [+ ConstOffset]: out of the image = 0 (Maxwell; undefined in Vulkan - the same calls on both sides)
        int px = (int32_t)co.w[0], py = (int32_t)co.w[1];
        if (c > 5) { const uint32_t mask = x[5]; uint32_t i = 6; if (mask & 1) i++; if (mask & 2) i++; if (mask & 4) i += 2; if (mask & 8) { int ox, oy; ivec2_of(R.m, x[i], &ox, &oy); px += ox; py += oy; } }
        bool in; v = texel(b, px, py, (int)k, &in);
    } else if (op == 96) {   // gather with ConstOffsets: texel i0j0 of each offset's footprint, component x[5]
        float u, w; memcpy(&u, &co.w[0], 4); memcpy(&w, &co.w[1], 4);
        const int comp = (int)R.m.cval[x[5]].w[0]; const uint32_t mask = c > 6 ? x[6] : 0; int ox = 0, oy = 0;
        if (mask & 0x20) { uint32_t i = 7; if (mask & 1) i++; if (mask & 2) i++; if (mask & 4) i += 2; if (mask & 8) i++; if (mask & 0x10) i++;
                           const int d = R.m.def[x[i]]; if (d < 0) return false; const uint32_t *ci = R.m.in((size_t)d); ivec2_of(R.m, ci[3 + k], &ox, &oy); }
        else if (mask & 8) { uint32_t i = 7; if (mask & 1) i++; if (mask & 2) i++; if (mask & 4) i += 2; ivec2_of(R.m, x[i], &ox, &oy); }
        const int i0 = (int)std::floor(u * (float)W - 0.5f), j0 = (int)std::floor(w * (float)H - 0.5f);
        v = tex_clamped(b, i0 + ox, j0 + oy, comp);
    } else if (op == 88 || op == 87) {   // textureLod: bilinear (linear sampler) or nearest, clamp to edge
        float u, w; memcpy(&u, &co.w[0], 4); memcpy(&w, &co.w[1], 4);
        if (!std::isfinite(u) || !std::isfinite(w)) { u = 0; w = 0; }
        if (linear_of(b)) {
            const double fx = (double)u * W - 0.5, fy = (double)w * H - 0.5; const int i0 = (int)std::floor(fx), j0 = (int)std::floor(fy);
            const double a = fx - i0, e = fy - j0;
            v = (float)((1 - a) * (1 - e) * tex_clamped(b, i0, j0, (int)k) + a * (1 - e) * tex_clamped(b, i0 + 1, j0, (int)k) +
                        (1 - a) * e * tex_clamped(b, i0, j0 + 1, (int)k) + a * e * tex_clamped(b, i0 + 1, j0 + 1, (int)k));
        } else v = tex_clamped(b, (int)std::floor(u * (float)W), (int)std::floor(w * (float)H), (int)k);
    } else return false;
    *out = interp::Run::U(v);
    return true;
}
static bool word_model(const interp::Mod &m, uint32_t var, uint32_t off, uint32_t *out) {
    auto it = g_bind.find(var); if (it == g_bind.end()) return false;
    const uint32_t b = it->second; float v = 0;
    const interp::Ty &t = m.ty[m.var_ty[var]];
    if (b == 4) {   // the support block: the render scales 1 (route B), the rest 0
        if (t.k == interp::T_STRUCT && t.moff.size() > 6 && off >= t.moff[5] && off < t.moff[6]) v = 1.0f;
    } else if ((g_sc.kind == ETR_TL_TAA && b == 52) || (g_sc.kind == ETR_TL_UP && b == 28)) {   // c1: the bundle's
        *out = off < g_sc.c1.size() ? g_sc.c1[off] : 0; return true;
    } else if (g_sc.kind == ETR_TL_TAA && b == 58) {   // the instance block: view / history sizes
        const float tv[8] = {(float)g_sc.W, (float)g_sc.H, 1.0f / (float)g_sc.W, 1.0f / (float)g_sc.H, (float)g_sc.W, (float)g_sc.H, 1.0f / (float)g_sc.W, 1.0f / (float)g_sc.H};
        v = off < 8 ? tv[off] : 0.0f;
    } else if (g_sc.kind == ETR_TL_TAA && b == 46) {   // the view block
        const uint32_t row = off / 4, col = off % 4;
        if (row == 33) v = g_sc.fw[col]; else if (row == 34) v = g_sc.fw[4 + col]; else if (row == 35 && col == 0) v = g_sc.fw[8];
        else if (row == 36 && col < 2) v = col ? 1.0f / (float)g_sc.H : 1.0f / (float)g_sc.W;
        else if (row == 249) v = col == 1 ? g_sc.blend : col == 2 ? g_sc.velk : col == 3 ? g_sc.transk : 0.0f;
        else if (row == 250 && col == 0) v = g_sc.aabb;
    } else if (g_sc.kind == ETR_TL_UP && b == 22) {
        const uint32_t row = off / 4, col = off % 4;
        if (row == 1 && col >= 2) v = col == 2 ? 1.0f / (float)g_sc.W : 1.0f / (float)g_sc.H;
        else if (row == 2 && col < 2) v = col ? (float)g_sc.Hs : (float)g_sc.Ws;
        else if (row == 3 && col == 2) v = g_sc.sharp;
        else if (row == 4 && col == 2) v = g_sc.gamma;
    }
    *out = interp::Run::U(v); return true;
}
static void scene_for(int kind, int regime, uint32_t seed, const Bundle &bd) {
    Scene &s = g_sc; s = Scene(); s.kind = kind; s.regime = regime; s.seed = seed; s.c1 = bd.c1;
    // the game's 3x3 weights (positive, sum 1, the jitter's: a slightly shifted Gaussian); every 4th scene a sharpening kernel
    const float jx = hf(seed, 1, 2) - 0.5f, jy = hf(seed, 3, 4) - 0.5f; float sum = 0;
    for (int i = 0; i < 9; i++) {   // order of fw: TL T TR ML | M MR BL B | BR (c5[33].xyzw, c5[34].xyzw, c5[35].x)
        static const int ox[9] = {-1, 0, 1, -1, 0, 1, -1, 0, 1}, oy[9] = {-1, -1, -1, 0, 0, 0, 1, 1, 1};
        const float dx = (float)ox[i] - jx, dy = (float)oy[i] - jy; s.fw[i] = std::exp(-0.8f * (dx * dx + dy * dy)); sum += s.fw[i];
    }
    for (float &f : s.fw) f /= sum;
    if (seed % 4 == 0) { for (int i = 0; i < 9; i++) if (i != 4) s.fw[i] *= -0.5f; s.fw[4] = 1.0f; float t = 0; for (float f : s.fw) t += f; s.fw[4] += 1.0f - t; }
    s.blend = 0.04f + 0.1f * hf(seed, 5, 6); s.velk = 2.0f * hf(seed, 7, 8); s.transk = 4.0f * hf(seed, 9, 10); s.aabb = 0.75f + 0.5f * hf(seed, 11, 12);
    s.sharp = seed % 3 == 0 ? 1.0f : 1.0f + 0.6f * hf(seed, 13, 14);   // 1 = the 1:1 case's no-op
    s.gamma = seed % 5 == 0 ? 1.1f : 1.0f;
    if (kind == ETR_TL_UP && seed % 2) { s.Ws = 120; s.Hs = 72; }   // half the scenes upscaled (3D at 75 %), half 1:1
}

// ------------------------------------------------------------------------------------------------ the comparison
static double srgb(double v) { v = std::min(1.0, std::max(0.0, v)); return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }
static int disp8(int kind, float v) {   // the display value in 8-bit steps
    if (!std::isfinite(v)) return -1000;
    const double d = kind == ETR_TL_TAA ? srgb(v <= 0 ? 0.0 : v / (1.0 + v)) : std::min(1.0, std::max(0.0, (double)v));
    return (int)std::lround(255.0 * d);
}
struct Tally { int runs = 0, bad = 0, nonfinite = 0, max8 = 0, over1 = 0, over2 = 0; double sum8 = 0; unsigned long long n = 0; double max_rel = 0; const char *why = "";
               double mean() const { return n ? sum8 / (double)n : 0.0; } };
static bool outputs(const std::vector<uint32_t> &w, bool f16, std::vector<float> &o, const char **why) {
    interp::Mod m; if (!interp::load(m, w.data(), w.size())) { *why = "load"; return false; }
    bindings_of(w.data(), w.size());
    interp::Inputs in; in.seed = g_sc.seed; in.regime = 0;
    const interp::Outcome r = interp::run(m, in, f16);
    if (!r.ok) { *why = r.why; return false; }
    o.clear(); for (auto &p : r.outs) for (float f : p.second) o.push_back(f);
    return true;
}
static void compare(int kind, const Bundle &bd, const std::vector<uint32_t> &ours, bool f16, int seeds, Tally t[3]) {
    interp::g_img_hook = img_model; interp::g_word_hook = word_model;
    for (int rg = 0; rg < 3; rg++)
        for (int s = 1; s <= seeds; s++) {
            scene_for(kind, rg, (uint32_t)(s + 1000 * rg), bd);
            std::vector<float> a, b; const char *why = "";
            if (!outputs(bd.spv, false, a, &why) || !outputs(ours, f16, b, &why) || a.size() < 4 || b.size() < 4) { t[rg].bad++; t[rg].why = why; continue; }
            t[rg].runs++;
            if (getenv("TL_DUMP") && s <= 3) printf("dump %d rg %d seed %d: a %g %g %g %g  b %g %g %g %g\n", kind, rg, s, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
            for (int c = 0; c < 4; c++) {
                if (std::isfinite(a[c]) != std::isfinite(b[c])) { t[rg].nonfinite++; continue; }
                if (c == 3) { if (a[c] != b[c]) t[rg].nonfinite++; continue; }   // (alpha: 0 / 1 on both)
                const int d = std::abs(disp8(kind, a[c]) - disp8(kind, b[c]));
                t[rg].max8 = std::max(t[rg].max8, d); t[rg].sum8 += d; t[rg].n++; if (d > 1) t[rg].over1++; if (d > 2) t[rg].over2++;
                if (std::fabs(a[c]) > 1e-3f) t[rg].max_rel = std::max(t[rg].max_rel, (double)std::fabs(a[c] - b[c]) / std::fabs(a[c]));
            }
        }
    interp::g_img_hook = nullptr; interp::g_word_hook = nullptr;
}
static void report(const char *what, const Tally t[3]) {
    static const char *const rgn[3] = {"LDR", "HDR16", "HDR64"};
    printf("%s:", what);
    for (int rg = 0; rg < 3; rg++) printf(" %s runs %d (not runnable %d%s%s) largest %d mean %.4f >1: %d >2: %d nan/inf %d rel %.2e;", rgn[rg], t[rg].runs, t[rg].bad, t[rg].bad ? " " : "", t[rg].bad ? t[rg].why : "",
                                         t[rg].max8, t[rg].mean(), t[rg].over1, t[rg].over2, t[rg].nonfinite, t[rg].max_rel);
    printf("\n");
}

static void test_table(void) {
    for (int k = 0; k < ETR_TL_N; k++) {
        size_t n = 0; const uint32_t *w = etr_vkn_taalite_words(k, &n);
        CHECK(w && n > 100 && w[0] == 0x07230203u);
        CHECK_EQ(etr_vkn_taalite_kind(etr_vkn_taalite_key(k)), k);
        const std::vector<Res> r = resources(w, n); uint32_t nr = 0; const etr_tl_res *t = etr_vkn_taalite_res(k, &nr);
        CHECK_EQ(r.size(), nr);
        for (size_t i = 0; i < r.size() && i < nr; i++) { CHECK_EQ(r[i].binding, t[i].binding); CHECK_EQ(r[i].kind, t[i].type); }
        etr_vkn_post_fs fs; CHECK_EQ(etr_vkn_post_fs_class(w, n, &fs), 0);   // the =2 comparison runs it as a dispatch
        uint32_t *cw = nullptr; const size_t cn = etr_vkn_post_fs2cs(w, n, 0, 64, etr_vkn_post_image_format(k == ETR_TL_TAA ? 122u : 37u, nullptr, nullptr), &cw, &fs);
        CHECK(cn > 0 && cw); free(cw);
        printf("module %s: %zu words, resources %u, RelaxedPrecision %d\n", etr_vkn_taalite_name(k), n, nr, count_relaxed(w, n));
    }
    { size_t n1 = 0, n2 = 0; const uint32_t *w1 = etr_vkn_taalite_words(ETR_TL_TAA, &n1), *w2 = etr_vkn_taalite_words(ETR_TL_UP, &n2);
      CHECK(count_relaxed(w1, n1) > 50); CHECK_EQ(count_relaxed(w2, n2), 0); }
    CHECK_EQ(etr_vkn_taalite_kind(0x1234), -1); CHECK(etr_vkn_taalite_words(7, nullptr) == nullptr);
}
static void test_iface(const Bundle &bd, int k) {
    char why[200];
    CHECK_EQ(etr_vkn_taalite_iface(k, bd.binds.data(), bd.nb, why, sizeof why), ETR_TL_OK);
    CHECK_EQ(etr_vkn_taalite_iface(k == ETR_TL_TAA ? ETR_TL_UP : ETR_TL_TAA, bd.binds.data(), bd.nb, why, sizeof why) != ETR_TL_OK, 1);   // the other's table does not fit
    CHECK_EQ(etr_vkn_taalite_iface(-1, bd.binds.data(), bd.nb, why, sizeof why), ETR_TL_W_KIND);
    for (uint32_t i = 0; i < bd.nb; i++) {
        uint32_t v[8]; memcpy(v, bd.binds.data() + 32 * i, 32);
        uint32_t nr = 0; const etr_tl_res *t = etr_vkn_taalite_res(k, &nr); bool ours = false; for (uint32_t r = 0; r < nr; r++) if (t[r].binding == v[0]) ours = true;
        auto mutated = [&](int field, uint32_t val) { std::vector<uint8_t> b = bd.binds; uint32_t x[8]; memcpy(x, b.data() + 32 * i, 32); x[field] = val; memcpy(b.data() + 32 * i, x, 32);
                                                     return etr_vkn_taalite_iface(k, b.data(), bd.nb, why, sizeof why); };
        if (ours) {
            CHECK_EQ(mutated(1, v[1] == 1 ? 6 : 1), ETR_TL_W_TYPE);
            CHECK_EQ(mutated(2, 2), ETR_TL_W_COUNT);
            CHECK_EQ(mutated(5, v[5] + 1), ETR_TL_W_SOURCE);
            CHECK_EQ(mutated(4, v[4] == 9 ? 2 : 9), ETR_TL_W_SOURCE);
            CHECK_EQ(mutated(0, 200), ETR_TL_W_MISSING);
        } else CHECK_EQ(mutated(1, 3), ETR_TL_OK);   // (bindings ours does not read: whatever they are)
    }
}

int main(void) {
    const char *packs[2] = {getenv("TL_PACK"), getenv("TL_PACK2")};
    const int seeds = getenv("TL_SEEDS") ? atoi(getenv("TL_SEEDS")) : 300;
    const char *outdir = getenv("TL_OUT"); (void)outdir;
    test_table();
    for (int p = 0; p < 2; p++) {
        if (!packs[p] || !*packs[p]) continue;
        for (int k = 0; k < ETR_TL_N; k++) {
            const Bundle bd = read_bundle(packs[p], etr_vkn_taalite_key(k));
            if (!bd.ok) { printf("pack %s: no bundle %016llx\n", packs[p], (unsigned long long)etr_vkn_taalite_key(k)); CHECK(bd.ok); continue; }
            test_iface(bd, k);
            size_t n = 0; const uint32_t *w = etr_vkn_taalite_words(k, &n); std::vector<uint32_t> ours(w, w + n);
            if (const char *alt = getenv(k == ETR_TL_TAA ? "TL_OURS_TAA" : "TL_OURS_UP")) {   // (experiments: another module of ours from a file)
                FILE *f = fopen(alt, "rb"); if (f) { ours.clear(); uint32_t x; while (fread(&x, 4, 1, f) == 1) ours.push_back(x); fclose(f); }
            }
            Tally a[3], b[3]; compare(k, bd, ours, false, seeds, a); compare(k, bd, ours, true, seeds, b);
            char what[256]; snprintf(what, sizeof what, "interp %s %s fp32", etr_vkn_taalite_name(k), p ? "pack2" : "pack"); report(what, a);
            snprintf(what, sizeof what, "interp %s %s mediump", etr_vkn_taalite_name(k), p ? "pack2" : "pack"); report(what, b);
            for (int rg = 0; rg < 3; rg++) {
                CHECK(a[rg].runs >= seeds * 9 / 10); CHECK_EQ(a[rg].bad, 0); CHECK_EQ(b[rg].bad, 0);
                CHECK_EQ(a[rg].nonfinite, 0); CHECK_EQ(b[rg].nonfinite, 0);
                CHECK(a[rg].max8 <= 1);                                    // 32 bits: the arithmetic's own rounding only
                CHECK(b[rg].max8 <= (k == ETR_TL_TAA ? 3 : 1)); CHECK(b[rg].mean() <= 0.1);   // TAA's 16-bit neighbourhood: invisible
            }
            if (p) continue;
#ifdef TL_CHAIN
            etr_vkn_spv_test_cfg(128, 0x7f, 0xff, 0, 1, 0, "", 1, 1);   // Turnip a7xx: 128-lane subgroups, every stage / operation, the tidy-ups on (as the 4.8 test)
            uint32_t *o = nullptr, ap = 0; const size_t cn = etr_vkn_spv_graphics_key(ours.data(), ours.size(), 4, etr_vkn_taalite_key(k), (uint32_t)(n * 4), &ap, &o);
            std::vector<uint32_t> ch = cn && o ? std::vector<uint32_t>(o, o + cn) : ours; free(o);
            Tally c[3]; compare(k, bd, ch, true, seeds / 3, c);
            snprintf(what, sizeof what, "chain %s (applied %#x)", etr_vkn_taalite_name(k), ap); report(what, c);
            for (int rg = 0; rg < 3; rg++) { CHECK_EQ(c[rg].bad, 0); CHECK(c[rg].max8 <= (k == ETR_TL_TAA ? 3 : 1)); }
            if (outdir && *outdir) {
                char fn[1024]; snprintf(fn, sizeof fn, "%s/%s_chain.spv", outdir, etr_vkn_taalite_name(k));
                FILE *f = fopen(fn, "wb"); if (f) { fwrite(ch.data(), 4, ch.size(), f); fclose(f); }
                uint32_t *cw = nullptr; etr_vkn_post_fs fs; const size_t cs = etr_vkn_post_fs2cs(ch.data(), ch.size(), 0, 64, etr_vkn_post_image_format(k == ETR_TL_TAA ? 122u : 37u, nullptr, nullptr), &cw, &fs);
                CHECK(cs > 0 && cw);
                snprintf(fn, sizeof fn, "%s/%s_cs.spv", outdir, etr_vkn_taalite_name(k)); f = fopen(fn, "wb"); if (f && cw) { fwrite(cw, 4, cs, f); } if (f) fclose(f); free(cw);
                snprintf(fn, sizeof fn, "%s/%s.spv", outdir, etr_vkn_taalite_name(k)); f = fopen(fn, "wb"); if (f) { fwrite(ours.data(), 4, ours.size(), f); fclose(f); }
            }
#endif
        }
    }
    printf("etr_vkn_taalite_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
