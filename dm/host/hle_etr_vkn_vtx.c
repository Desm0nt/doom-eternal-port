// [ETERNAL route B 5.15д 1.12] Vertex pulling in the merged vertex stage - the rules and the switch in hle_etr_vkn_vtx.h. This file: the
// format table, the layout plan (the specialization words), the record words of the stream slots, the CPU decode (the shader's arithmetic)
// and the reference conversion (=2 and the host tests), the switch and the census. The SPIR-V side is hle_etr_vkn_mrg_spv.c (plan.pull),
// the draw side hle_etr_vkn_draw.c (vtx_fill), the record hle_etr_vkn_merge.c.
#include "hle_etr_vkn_vtx.h"
#include "hle_etr_vkn_mrg_spv.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert((int)ETR_VTX_SPEC_PER == (int)ETR_MRG_PULL_PER && (int)ETR_VTX_SLOTS == (int)ETR_MRG_PULL_SLOTS && (int)ETR_VTX_SPEC_BASE == (int)ETR_MRG_PULL_SPEC && ETR_VTX_J_C0 == 6,
               "the specialization words of hle_etr_vkn_mrg_spv.c's pull()");
#pragma weak vkn_pso_vk_vertex_format   // (vkn_pso.c: a link without it plans no format)
static VkFormat vk_fmt(uint32_t nvn) { return vkn_pso_vk_vertex_format ? vkn_pso_vk_vertex_format(nvn) : VK_FORMAT_UNDEFINED; }

// ---------------------------------------------------------------- the format table
typedef struct { VkFormat f; uint8_t n, w, kind; } fent;   // components, bytes a component, kind
static const fent k_fmt[] = {
#define F4(B, W, N) {VK_FORMAT_##B##_UNORM, N, W, ETR_VTX_K_UNORM}, {VK_FORMAT_##B##_SNORM, N, W, ETR_VTX_K_SNORM}, {VK_FORMAT_##B##_USCALED, N, W, ETR_VTX_K_USCALED}, \
                    {VK_FORMAT_##B##_SSCALED, N, W, ETR_VTX_K_SSCALED}, {VK_FORMAT_##B##_UINT, N, W, ETR_VTX_K_UINT}, {VK_FORMAT_##B##_SINT, N, W, ETR_VTX_K_SINT}
    F4(R8, 1, 1), F4(R8G8, 1, 2), F4(R8G8B8, 1, 3), F4(R8G8B8A8, 1, 4),
    F4(R16, 2, 1), F4(R16G16, 2, 2), F4(R16G16B16, 2, 3), F4(R16G16B16A16, 2, 4),
#undef F4
    {VK_FORMAT_R16_SFLOAT, 1, 2, ETR_VTX_K_FLOAT}, {VK_FORMAT_R16G16_SFLOAT, 2, 2, ETR_VTX_K_FLOAT}, {VK_FORMAT_R16G16B16_SFLOAT, 3, 2, ETR_VTX_K_FLOAT},
    {VK_FORMAT_R16G16B16A16_SFLOAT, 4, 2, ETR_VTX_K_FLOAT},
#define F3(B, N) {VK_FORMAT_##B##_UINT, N, 4, ETR_VTX_K_UINT}, {VK_FORMAT_##B##_SINT, N, 4, ETR_VTX_K_SINT}, {VK_FORMAT_##B##_SFLOAT, N, 4, ETR_VTX_K_FLOAT}
    F3(R32, 1), F3(R32G32, 2), F3(R32G32B32, 3), F3(R32G32B32A32, 4),
#undef F3
};
int etr_vkn_vtx_fmt(VkFormat f, etr_vtx_fmt *o) {
    memset(o, 0, sizeof *o);
    for (size_t i = 0; i < sizeof k_fmt / sizeof *k_fmt; i++) {
        if (k_fmt[i].f != f) continue;
        o->kind = k_fmt[i].kind; o->size = (uint8_t)(k_fmt[i].n * k_fmt[i].w);
        for (uint32_t c = 0; c < k_fmt[i].n; c++) { o->bits[c] = (uint8_t)(8 * k_fmt[i].w); o->boff[c] = (uint8_t)(8 * k_fmt[i].w * c); }
        return 1;
    }
    static const uint8_t k_bgra[4] = {16, 8, 0, 24};
    switch (f) {
        case VK_FORMAT_B8G8R8A8_UNORM: o->kind = ETR_VTX_K_UNORM; o->size = 4; for (int c = 0; c < 4; c++) { o->bits[c] = 8; o->boff[c] = k_bgra[c]; } return 1;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: o->kind = ETR_VTX_K_UNORM; break;
        case VK_FORMAT_A2B10G10R10_SNORM_PACK32: o->kind = ETR_VTX_K_SNORM; break;
        case VK_FORMAT_A2B10G10R10_USCALED_PACK32: o->kind = ETR_VTX_K_USCALED; break;
        case VK_FORMAT_A2B10G10R10_SSCALED_PACK32: o->kind = ETR_VTX_K_SSCALED; break;
        case VK_FORMAT_A2B10G10R10_UINT_PACK32: o->kind = ETR_VTX_K_UINT; break;
        case VK_FORMAT_A2B10G10R10_SINT_PACK32: o->kind = ETR_VTX_K_SINT; break;
        default: return 0;   // (B10G11R11_UFLOAT and anything else: not in the table)
    }
    o->size = 4;
    for (int c = 0; c < 4; c++) { o->bits[c] = c < 3 ? 10 : 2; o->boff[c] = (uint8_t)(10 * c); }
    return 1;
}

// ---------------------------------------------------------------- the layout plan
int etr_vkn_vtx_layout(const vkn_pso_vtx *v, uint16_t locs, uint32_t nslot_max, etr_vtx_lay *o, uint32_t *spec) {
    memset(o, 0, sizeof *o);
    if (spec) memset(spec, 0, sizeof *spec * ETR_VTX_SPEC_N);
    if (nslot_max > ETR_VTX_SLOTS) nslot_max = ETR_VTX_SLOTS;
    if (locs && v && !vkn_pso_vk_vertex_format) { o->why = ETR_VTX_L_FMT; return o->why; }   // (no format table linked: nothing is planned)
    for (uint32_t l = 0; l < ETR_VTX_LOCS; l++) {
        if (!(locs >> l & 1)) continue;
        // as vkn_pso_fill_ci: an attribute without a format / a known VkFormat / a valid stream is left out of the pipeline and the location
        // reads the null binding (zeros)
        if (!v || l >= v->nattr || !v->a[l].fmt) continue;
        const VkFormat f = vk_fmt(v->a[l].fmt);
        const uint32_t s = v->a[l].stream;
        if (f == VK_FORMAT_UNDEFINED || s >= VKN_PSO_STREAMS || s >= v->nstream) continue;
        etr_vtx_fmt fm;
        if (!etr_vkn_vtx_fmt(f, &fm)) { o->why = ETR_VTX_L_FMT; o->badfmt = v->a[l].fmt; o->badvk = (uint32_t)f; return o->why; }
        if (v->s[s].divisor) { o->why = ETR_VTX_L_INST; return o->why; }
        uint32_t k = 0; while (k < o->nslot && o->sstream[k] != s) k++;
        if (k == o->nslot) { if (o->nslot >= nslot_max) { o->why = ETR_VTX_L_STREAMS; return o->why; } o->sstream[o->nslot++] = (uint8_t)s; }
        const uint32_t stride = v->s[s].stride, off = v->a[l].offset, al = stride % 4 == 0 && off % 4 == 0;
        if (al) o->alst |= (uint16_t)(1u << s);
        o->locs |= (uint16_t)(1u << l); o->fmtn[l] = v->a[l].fmt;
        o->words[l] = (uint8_t)((fm.size + 3) / 4 + (al ? 0 : 1));
        if (spec) {
            uint32_t *w = spec + ETR_VTX_SPEC_PER * l;
            w[ETR_VTX_J_KIND] = fm.kind; w[ETR_VTX_J_SLOT] = k; w[ETR_VTX_J_SIZE] = fm.size; w[ETR_VTX_J_AL] = al; w[ETR_VTX_J_STRIDE] = stride; w[ETR_VTX_J_OFF] = off;
            for (int c = 0; c < 4; c++) w[ETR_VTX_J_C0 + c] = fm.bits[c] ? (uint32_t)fm.bits[c] | (uint32_t)fm.boff[c] << 8 : 0;
        }
    }
    o->ok = 1;
    return ETR_VTX_L_OK;
}
int etr_vkn_vtx_words(const uint64_t *a, uint32_t n, uint32_t *w) {
    if (!n) return 0;
    if (a[0] >> 48) return -1;
    w[0] = (uint32_t)a[0]; w[1] = (uint32_t)(a[0] >> 32);
    for (uint32_t k = 1; k < n; k++) {
        const int64_t d = (int64_t)(a[k] - a[0]);
        if (d < INT32_MIN || d > INT32_MAX || a[k] >> 48) return -1;
        w[1 + k] = (uint32_t)(int32_t)d;
    }
    return 0;
}
uint64_t etr_vkn_vtx_slot_addr(const uint32_t *w, uint32_t n, uint32_t k) {
    if (!n || k >= n) return 0;
    const uint64_t a0 = (uint64_t)w[0] | (uint64_t)(w[1] & 0xffff) << 32;
    return k ? a0 + (uint64_t)(int64_t)(int32_t)w[1 + k] : a0;
}

// ---------------------------------------------------------------- the decode (the shader's arithmetic) and the reference
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float half_to_float(uint32_t h) {
    const uint32_t s = h >> 15 & 1, e = h >> 10 & 31, m = h & 1023;
    float v;
    if (!e) v = ldexpf((float)m, -24);
    else if (e == 31) v = m ? NAN : INFINITY;
    else v = ldexpf((float)(m | 1024), (int)e - 25);
    return s ? -v : v;
}
void etr_vkn_vtx_decode(const uint32_t *s, const uint8_t *bytes, uint32_t out[4]) {
    const uint32_t kind = s[ETR_VTX_J_KIND], size = s[ETR_VTX_J_SIZE];
    uint32_t v[5] = {0};   // the attribute's words from its first byte (the funnel of the shader: the bytes in order)
    for (uint32_t b = 0; b < size && b < 20; b++) v[b / 4] |= (uint32_t)bytes[b] << (8 * (b % 4));
    for (int c = 0; c < 4; c++) {
        const uint32_t cw = s[ETR_VTX_J_C0 + c], bits = cw & 0xff, boff = cw >> 8;
        if (!kind) { out[c] = 0; continue; }
        if (!bits) { out[c] = c < 3 ? 0 : kind == ETR_VTX_K_UINT || kind == ETR_VTX_K_SINT ? 1u : fbits(1.0f); continue; }
        const uint32_t mask = (((1u << (bits - 1)) - 1u) << 1) | 1u;
        const uint32_t raw = (v[(boff >> 5) & 3] >> (boff & 31)) & mask;
        const uint32_t sb = 32 - bits; const int32_t sx = (int32_t)(raw << sb) >> sb;
        float f = 0;
        switch (kind) {
            case ETR_VTX_K_UNORM: f = (float)raw / (float)mask; break;
            case ETR_VTX_K_SNORM: f = (float)sx / (float)(mask >> 1); if (f < -1.0f) f = -1.0f; break;
            case ETR_VTX_K_UINT: out[c] = raw; continue;
            case ETR_VTX_K_SINT: out[c] = (uint32_t)sx; continue;
            case ETR_VTX_K_FLOAT: if (bits == 16) f = half_to_float(raw); else { out[c] = raw; continue; } break;
            case ETR_VTX_K_USCALED: f = (float)raw; break;
            case ETR_VTX_K_SSCALED: f = (float)sx; break;
            default: f = 0; break;
        }
        out[c] = fbits(f);
    }
}
// the reference, written from the formats' names (not from the table above)
static uint32_t rd(const uint8_t *b, uint32_t at, uint32_t n) { uint32_t x = 0; for (uint32_t i = 0; i < n; i++) x |= (uint32_t)b[at + i] << (8 * i); return x; }
static int32_t sext(uint32_t x, uint32_t bits) { return bits >= 32 ? (int32_t)x : (int32_t)(x << (32 - bits)) >> (32 - bits); }
static uint32_t unorm(uint32_t x, uint32_t bits) { return fbits((float)((double)x / (double)((1ull << bits) - 1))); }
static uint32_t snorm(uint32_t x, uint32_t bits) { double d = (double)sext(x, bits) / (double)((1ull << (bits - 1)) - 1); if (d < -1.0) d = -1.0; return fbits((float)d); }
int etr_vkn_vtx_ref(VkFormat f, const uint8_t *b, uint32_t out[4]) {
    out[0] = out[1] = out[2] = 0; out[3] = fbits(1.0f);
    const char *kind = NULL; uint32_t n = 0, w = 0, bgra = 0, pack = 0;
    switch (f) {
#define G(B, W, N) case VK_FORMAT_##B##_UNORM: kind = "un"; n = N; w = W; break; case VK_FORMAT_##B##_SNORM: kind = "sn"; n = N; w = W; break; \
                   case VK_FORMAT_##B##_USCALED: kind = "us"; n = N; w = W; break; case VK_FORMAT_##B##_SSCALED: kind = "ss"; n = N; w = W; break; \
                   case VK_FORMAT_##B##_UINT: kind = "ui"; n = N; w = W; break; case VK_FORMAT_##B##_SINT: kind = "si"; n = N; w = W; break;
        G(R8, 1, 1) G(R8G8, 1, 2) G(R8G8B8, 1, 3) G(R8G8B8A8, 1, 4) G(R16, 2, 1) G(R16G16, 2, 2) G(R16G16B16, 2, 3) G(R16G16B16A16, 2, 4)
#undef G
        case VK_FORMAT_R16_SFLOAT: kind = "h"; n = 1; w = 2; break; case VK_FORMAT_R16G16_SFLOAT: kind = "h"; n = 2; w = 2; break;
        case VK_FORMAT_R16G16B16_SFLOAT: kind = "h"; n = 3; w = 2; break; case VK_FORMAT_R16G16B16A16_SFLOAT: kind = "h"; n = 4; w = 2; break;
        case VK_FORMAT_R32_SFLOAT: kind = "f"; n = 1; w = 4; break; case VK_FORMAT_R32G32_SFLOAT: kind = "f"; n = 2; w = 4; break;
        case VK_FORMAT_R32G32B32_SFLOAT: kind = "f"; n = 3; w = 4; break; case VK_FORMAT_R32G32B32A32_SFLOAT: kind = "f"; n = 4; w = 4; break;
        case VK_FORMAT_R32_UINT: kind = "ui"; n = 1; w = 4; break; case VK_FORMAT_R32G32_UINT: kind = "ui"; n = 2; w = 4; break;
        case VK_FORMAT_R32G32B32_UINT: kind = "ui"; n = 3; w = 4; break; case VK_FORMAT_R32G32B32A32_UINT: kind = "ui"; n = 4; w = 4; break;
        case VK_FORMAT_R32_SINT: kind = "si"; n = 1; w = 4; break; case VK_FORMAT_R32G32_SINT: kind = "si"; n = 2; w = 4; break;
        case VK_FORMAT_R32G32B32_SINT: kind = "si"; n = 3; w = 4; break; case VK_FORMAT_R32G32B32A32_SINT: kind = "si"; n = 4; w = 4; break;
        case VK_FORMAT_B8G8R8A8_UNORM: kind = "un"; n = 4; w = 1; bgra = 1; break;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: kind = "un"; pack = 1; break; case VK_FORMAT_A2B10G10R10_SNORM_PACK32: kind = "sn"; pack = 1; break;
        case VK_FORMAT_A2B10G10R10_USCALED_PACK32: kind = "us"; pack = 1; break; case VK_FORMAT_A2B10G10R10_SSCALED_PACK32: kind = "ss"; pack = 1; break;
        case VK_FORMAT_A2B10G10R10_UINT_PACK32: kind = "ui"; pack = 1; break; case VK_FORMAT_A2B10G10R10_SINT_PACK32: kind = "si"; pack = 1; break;
        default: return -1;
    }
    const int integer = kind[0] == 'u' && kind[1] == 'i' ? 1 : kind[0] == 's' && kind[1] == 'i';
    if (integer) out[3] = 1;
    uint32_t x[4], bits[4];
    if (pack) { const uint32_t p = rd(b, 0, 4); for (int c = 0; c < 4; c++) { bits[c] = c < 3 ? 10 : 2; x[c] = c < 3 ? p >> (10 * c) & 1023 : p >> 30; } n = 4; }
    else for (uint32_t c = 0; c < n; c++) { const uint32_t at = bgra ? (c == 3 ? 3 : 2 - c) : c; x[c] = rd(b, at * w, w); bits[c] = 8 * w; }
    for (uint32_t c = 0; c < n; c++) {
        uint32_t r;
        if (!strcmp(kind, "un")) r = unorm(x[c], bits[c]);
        else if (!strcmp(kind, "sn")) r = snorm(x[c], bits[c]);
        else if (!strcmp(kind, "us")) r = fbits((float)x[c]);
        else if (!strcmp(kind, "ss")) r = fbits((float)sext(x[c], bits[c]));
        else if (!strcmp(kind, "ui")) r = x[c];
        else if (!strcmp(kind, "si")) r = (uint32_t)sext(x[c], bits[c]);
        else if (!strcmp(kind, "h")) r = fbits(half_to_float(x[c]));
        else r = x[c];   // "f": the bits
        out[c] = r;
    }
    return 0;
}
static int near_bits(uint32_t a, uint32_t b, uint32_t ulp) {
    if (a == b) return 1;
    if ((a ^ b) >> 31) return (a & 0x7fffffff) == 0 && (b & 0x7fffffff) == 0;   // (+0 / -0)
    const uint32_t d = a > b ? a - b : b - a;
    return d <= ulp;
}
int etr_vkn_vtx_check_fmt(const vkn_pso_vtx *v, uint16_t locs, const uint32_t *spec, uint32_t n, uint32_t ulp) {
    uint32_t seed = 0x9e3779b9u;
    for (uint32_t l = 0; l < ETR_VTX_LOCS; l++) {
        if (!(locs >> l & 1)) continue;
        const uint32_t *s = spec + ETR_VTX_SPEC_PER * l;
        VkFormat f = VK_FORMAT_UNDEFINED;
        if (v && l < v->nattr && v->a[l].fmt && v->a[l].stream < VKN_PSO_STREAMS && v->a[l].stream < v->nstream) f = vk_fmt(v->a[l].fmt);
        for (uint32_t t = 0; t < n; t++) {
            uint8_t b[20];
            for (int i = 0; i < 20; i++) { seed = seed * 1664525u + 1013904223u; b[i] = (uint8_t)(seed >> 24); }
            if (t == 0) memset(b, 0, sizeof b);
            if (t == 1) memset(b, 0xff, sizeof b);
            uint32_t g[4], r[4] = {0, 0, 0, 0};
            etr_vkn_vtx_decode(s, b, g);
            if (f != VK_FORMAT_UNDEFINED && etr_vkn_vtx_ref(f, b, r)) return (int)l + 1;   // (the plan took a format the reference does not know)
            const int norm = s[ETR_VTX_J_KIND] == ETR_VTX_K_UNORM || s[ETR_VTX_J_KIND] == ETR_VTX_K_SNORM;
            for (int c = 0; c < 4; c++) if (!near_bits(g[c], r[c], norm ? ulp : 0)) return (int)l + 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- the switch and the census
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_ctx.h"
#pragma weak etr_ctx_name
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#else
static inline void vtx_nolog(const char *f, ...) { (void)f; }
#define LOG(...) vtx_nolog(__VA_ARGS__)
#define RED ""
enum { ETR_CTX_REC = 64 };
#endif
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, WHY_N = ETR_VTX_D_N, FMT_N = 256, FMT_EVERY = 8 };
static int g_inst, g_mode, g_pass = 3;
int etr_vkn_vtx_mode(void) { return g_mode; }
int etr_vkn_vtx_pass(void) { return g_pass; }
typedef struct { _Atomic uint64_t pulled, idx, words, why[WHY_N], checks, bad_addr, bad_fmt, nfmt, fmt[FMT_N], badfmt[FMT_N]; uint32_t samp; } __attribute__((aligned(64))) vstat;
static vstat g_c[CTX_N];
static _Atomic uint64_t g_prog[ETR_VTX_P_N];
static inline void cinc(_Atomic uint64_t *p, uint64_t v) { atomic_store_explicit(p, atomic_load_explicit(p, RLX) + v, RLX); }
void etr_vkn_vtx_note_prog(int why) { if (why >= 0 && why < ETR_VTX_P_N) atomic_fetch_add_explicit(&g_prog[why], 1, RLX); }
void etr_vkn_vtx_note_draw(int ctx, int why, const etr_vtx_lay *lay, uint32_t idx) {
    if (ctx < 0 || ctx >= CTX_N) return;
    vstat *s = &g_c[ctx];
    if (why) {
        if (why > 0 && why < WHY_N) cinc(&s->why[why], 1);
        if (why == ETR_VTX_L_FMT && lay) cinc(&s->badfmt[lay->badfmt & (FMT_N - 1)], 1);
        return;
    }
    cinc(&s->pulled, 1); cinc(&s->idx, idx);
    if (lay && !(s->samp++ % FMT_EVERY)) {   // (1 draw of 8: the formats and the loads a vertex)
        uint32_t wsum = 0;
        for (uint32_t l = 0; l < ETR_VTX_LOCS; l++) if (lay->locs >> l & 1) { cinc(&s->fmt[lay->fmtn[l] & (FMT_N - 1)], 1); wsum += lay->words[l]; }
        cinc(&s->nfmt, 1); cinc(&s->words, (uint64_t)wsum * idx);
    }
}
void etr_vkn_vtx_note_check(int ctx, int bad_addr, int bad_fmt) {
    if (ctx < 0 || ctx >= CTX_N) return;
    cinc(&g_c[ctx].checks, 1); if (bad_addr) cinc(&g_c[ctx].bad_addr, 1); if (bad_fmt) cinc(&g_c[ctx].bad_fmt, 1);
}
#define TOT(field) ({ uint64_t _v = 0; for (int _c = 0; _c < CTX_N; _c++) _v += atomic_load_explicit(&g_c[_c].field, RLX); _v; })
uint64_t etr_vkn_vtx_stat(const char *n) {
    if (!strcmp(n, "pulled")) return TOT(pulled);
    if (!strcmp(n, "idx")) return TOT(idx);
    if (!strcmp(n, "checks")) return TOT(checks);
    if (!strcmp(n, "bad_addr")) return TOT(bad_addr);
    if (!strcmp(n, "bad_fmt")) return TOT(bad_fmt);
    if (!strcmp(n, "old")) { uint64_t v = 0; for (int k = 1; k < WHY_N; k++) v += TOT(why[k]); return v; }
    if (!strncmp(n, "old:", 4)) { const int k = atoi(n + 4); return k > 0 && k < WHY_N ? TOT(why[k]) : 0; }
    if (!strncmp(n, "prog:", 5)) { const int k = atoi(n + 5); return k >= 0 && k < ETR_VTX_P_N ? atomic_load(&g_prog[k]) : 0; }
    if (!strncmp(n, "fmt:", 4)) { const int k = (int)strtol(n + 4, NULL, 0); return k >= 0 && k < FMT_N ? TOT(fmt[k]) : 0; }
    return 0;
}
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_vtx_install(void) {
    if (g_inst) return;
    g_mode = env_int("DM_VK_NATIVE_REC1_VTX", 1);
    if (g_mode < 0 || g_mode > 2) { LOG(RED "[vkn] DM_VK_NATIVE_REC1_VTX=%d: not 0 / 1 / 2: running 1", g_mode); g_mode = 1; }
    g_pass = env_int("DM_VK_NATIVE_REC1_VTX_PASS", 3) & 3;
    g_inst = 1;
    static const char *const k_m[3] = {"off (the streams bound as before 5.15д)",
                                       "the merged VS reads its vertex attributes through the streams' device addresses in the record (no stream bound; needs bufferDeviceAddress)",
                                       "verify (the streams bound as before; the pulled plan made and its record / formats decoded back - MISMATCHES)"};
    LOG("[vkn] vtx [5.15д]: DM_VK_NATIVE_REC1_VTX=%d = %s; DM_VK_NATIVE_REC1_VTX_PASS=%d (%s%s%s); census every 10 s", g_mode, k_m[g_mode], g_pass,
        g_pass & 1 ? "VS-only programs (the pre-pass)" : "", g_pass == 3 ? " + " : g_pass ? "" : "none", g_pass & 2 ? "programs with a fragment stage (OPAQUE)" : "");
}
void etr_vkn_vtx_test_set(int mode, int pass) { memset(g_c, 0, sizeof g_c); for (int k = 0; k < ETR_VTX_P_N; k++) atomic_store(&g_prog[k], 0); g_mode = mode; g_pass = pass & 3; g_inst = 1; }
static const char *const k_why[WHY_N] = {"-", "a format outside the table", "more streams than slots", "an instance-rate stream", "-", "a stream without a device address",
                                         "an unaligned stream", "slots more than 2 GB apart", "pulled pipeline not built yet"};
static const char *const k_pwhy[ETR_VTX_P_N] = {"pulled", "not this pass (DM_VK_NATIVE_REC1_VTX_PASS)", "no bufferDeviceAddress", "record too long", "SPIR-V refused", "other"};
static uint64_t l_pulled, l_idx, l_words, l_why[WHY_N], l_checks, l_bad_addr, l_bad_fmt, l_nfmt, l_fmt[FMT_N], l_badfmt[FMT_N], l_pf;
void etr_vkn_vtx_census(void) {
    if (!g_inst || !g_mode) return;
    uint64_t why[WHY_N], fmt[FMT_N], bfmt[FMT_N], nold = 0;
    const uint64_t pulled = TOT(pulled), idx = TOT(idx), words = TOT(words), checks = TOT(checks), ba = TOT(bad_addr), bf = TOT(bad_fmt), nfmt = TOT(nfmt);
    const uint64_t dp = pulled - l_pulled, di = idx - l_idx, dw = words - l_words, dc = checks - l_checks, dba = ba - l_bad_addr, dbf = bf - l_bad_fmt, dnf = nfmt - l_nfmt;
    l_pulled = pulled; l_idx = idx; l_words = words; l_checks = checks; l_bad_addr = ba; l_bad_fmt = bf; l_nfmt = nfmt;
    for (int k = 0; k < WHY_N; k++) { const uint64_t v = TOT(why[k]); why[k] = v - l_why[k]; l_why[k] = v; if (k) nold += why[k]; }
    for (int k = 0; k < FMT_N; k++) { uint64_t v = TOT(fmt[k]); fmt[k] = v - l_fmt[k]; l_fmt[k] = v; v = TOT(badfmt[k]); bfmt[k] = v - l_badfmt[k]; l_badfmt[k] = v; }
    uint64_t f = 0;
#ifdef DM_GAME_ETERNAL
    f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0;
#endif
    const uint64_t df = f > l_pf ? f - l_pf : 0; l_pf = f;
    if (!dp && !nold && !dc) return;
    const double fr = df ? (double)df : 1.0;
    char ow[600]; int oa = 0; ow[0] = '-'; ow[1] = 0;
    for (int k = 1; k < WHY_N && oa < (int)sizeof ow - 80; k++) if (why[k]) oa += snprintf(ow + oa, sizeof ow - (size_t)oa, "%s%s %.1f", oa ? ", " : "", k_why[k], (double)why[k] / fr);
    char fw[700]; int fa = 0; fw[0] = '-'; fw[1] = 0; uint64_t ft = 0;
    for (int k = 0; k < FMT_N; k++) ft += fmt[k];
    for (int n = 0; n < 8 && fa < (int)sizeof fw - 60; n++) {   // (the 8 most read NVN formats, of the attributes of the sampled pulled draws)
        int bk = -1; for (int k = 0; k < FMT_N; k++) if (fmt[k] && (bk < 0 || fmt[k] > fmt[bk])) bk = k;
        if (bk < 0) break;
        fa += snprintf(fw + fa, sizeof fw - (size_t)fa, "%s%#x (vk %d) %.1f %%", fa ? ", " : "", bk, (int)vk_fmt((uint32_t)bk), ft ? 100.0 * (double)fmt[bk] / (double)ft : 0.0);
        fmt[bk] = 0;
    }
    char bw[300]; int bwa = 0; bw[0] = '-'; bw[1] = 0;
    for (int k = 0; k < FMT_N && bwa < (int)sizeof bw - 40; k++) if (bfmt[k]) bwa += snprintf(bw + bwa, sizeof bw - (size_t)bwa, "%s%#x %.1f", bwa ? ", " : "", k, (double)bfmt[k] / fr);
    char pw[400]; int pa = 0; pw[0] = '-'; pw[1] = 0;
    for (int k = 0; k < ETR_VTX_P_N && pa < (int)sizeof pw - 70; k++) { const uint64_t v = atomic_load(&g_prog[k]); if (v) pa += snprintf(pw + pa, sizeof pw - (size_t)pa, "%s%s %llu", pa ? ", " : "", k_pwhy[k], (unsigned long long)v); }
    const uint64_t tot = dp + nold;
    LOG("%s[vkn] vtx [5.15д]/10s (REC1_VTX=%d, PASS=%d): record / series draws of pulled programs %.1f a frame: pulled %.1f (%.1f %%), old path %.1f (why, a frame: %s; "
        "formats outside the table (NVN): %s); [GPU price] indices fetched by the shader %.0f a frame, 32-bit loads a vertex %.2f (sampled 1 of %d); attribute formats read "
        "(NVN, of the sampled): %s; programs since start: %s; [=2] draws checked %llu, MISMATCHES addresses %llu, formats %llu",
        dba || dbf ? RED : "", g_mode, g_pass, (double)tot / fr, (double)dp / fr, tot ? 100.0 * (double)dp / (double)tot : 0.0, (double)nold / fr, ow, bw, (double)di / fr,
        dnf && di ? (double)dw * (double)FMT_EVERY / (double)di : 0.0, FMT_EVERY, fw, pw, (unsigned long long)dc, (unsigned long long)dba, (unsigned long long)dbf);
}
