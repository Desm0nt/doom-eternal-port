// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_state.c (package 2.2), x86 Linux (WSL gcc), on a fake main image (the context
// globals, the game's NVN table slots of the CPU-object calls, the attribute-layout table, the six sites' words) and the mock Vulkan.
// The expected cache bytes below are read off the disassembly of the six wrappers (docs/native/ETR-MAP-2.md 1-3, 6, 7), not off the code:
//   glstate   RB_GL_State from the reset word 0x4000 (diff -1), a blend + mask + stencil word, a partial diff (only the bits of diff are
//             applied: a stale field stays);
//   polyofs   W_PolyOfs LINE + offset on, back to FILL without values, FILL + values (bit 12 set without a mode change);
//   setrt     W_SetRT 2 colour targets + depth (sizes from the -1 fallback), the early exit, level 1 (views of the guest layout at
//             self + 0x218.., depth view +0x2a8, sizes >> level), sparse targets refused;
//   viewport  W_Viewport clamping (negative x, oversized w), the band path (middle band, then the full scissor again), W_Viewport2;
//   vtx       W_VtxLayout streams / attributes from P and the layout table, the program fields, no-op repeat, the extra-stream path;
//   shadow    DM_VK_NATIVE=2 + PIPECHECK=2: each hook around a stand-in "original" equal to the C twin (0 differ) and one that writes a
//             byte more (counted, red line with the offset); nested hook calls skip their own check;
//   draws     the router's notes: binds per command buffer, passes on target change / new recording, distinct keys; the tag records and
//             the old path's comparer: an equal description, a depth-func mismatch (field counted), untagged, an old-path-only bind;
//   native    the C twins with effects: dynamic state flushed into a command buffer (viewport flipped, scissor, stencil, depth bias),
//             all of it again in a new command buffer; a draw without modules has no pipeline (counted).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/vulkan/engine/xbg_pipecheck.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_state.h"

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0, CTXG = 0x788ab20, ATAB = 0x7699620 };
static uint8_t *B;
static uint8_t g_ctxbuf[13][0x998] __attribute__((aligned(16)));
#define C (g_ctxbuf[5])   // DEPTH_OCCLUSION
#define CI32(o) (*(int32_t *)(C + (o)))
#define CU32(o) (*(uint32_t *)(C + (o)))
#define CU64(o) (*(uint64_t *)(C + (o)))
#define CF(o) (*(float *)(C + (o)))

// ---- the old path's doors (hle_nvn.c / xbg_game.cpp) ----
void (*xbg_pipecheck_fn)(const xbg_pipecheck_old *o); uint64_t xbg_pipecheck_tag;
static uint64_t g_tags[64]; static int g_ntag;
void nvn_hle_pipecheck_tag(void *cb, uint64_t tag) { (void)cb; if (g_ntag < 64) g_tags[g_ntag++] = tag; }
// ---- the "HLE" CPU objects (the layouts of hle_nvn.c: view16_t, vs_st, va_st) ----
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } view16;
static void hle_view_def(void *v) { memset(v, 0, 16); }
static void hle_view_lv(void *v, int b, int n) { view16 *w = v; w->flags |= 1; w->base_level = (uint8_t)b; w->nlevels = (uint8_t)n; }
static int64_t hle_getstride(const void *s) { return (int64_t)((const vs_st *)s)->stride; }
static void hle_setstride(void *s, int64_t st) { ((vs_st *)s)->stride = (uint32_t)st; }
static void hle_va_def(void *s) { *(va_st *)s = (va_st){0, 0, 0}; }
static void hle_va_fmt(void *s, int f, int64_t off) { ((va_st *)s)->fmt = (uint32_t)f; ((va_st *)s)->offset = (uint32_t)off; }
static void hle_va_stream(void *s, int i) { ((va_st *)s)->stream = (uint32_t)i; }
static int g_setrt_n, g_setrt_calls; static const void *g_setrt_c, *g_setrt_v, *g_setrt_d;
static void hle_setrt(void *cb, int n, const void *c, const void *v, const void *d, const void *dv) { (void)cb; (void)dv; g_setrt_calls++; g_setrt_n = n; g_setrt_c = c; g_setrt_v = v; g_setrt_d = d; }
static void *const k_slots[][2] = {{(void *)0x76af7b0, (void *)hle_view_def}, {(void *)0x76af7b8, (void *)hle_view_lv}, {(void *)0x76afcc8, (void *)hle_getstride},
                                   {(void *)0x76afcb8, (void *)hle_setstride}, {(void *)0x76afc88, (void *)hle_va_def}, {(void *)0x76afc90, (void *)hle_va_fmt},
                                   {(void *)0x76afc98, (void *)hle_va_stream}, {(void *)0x76b0020, (void *)hle_setrt}};
static const uint32_t k_at[6] = {0x32899d4, 0x3288d9c, 0x3289eb8, 0x3287478, 0x3287758, 0x328a7fc};
static const uint32_t k_words[6][4] = {{0xa9ba7bfd, 0xf9000bfb, 0x910003fd, 0xa90267fa}, {0xa9ba7bfd, 0xf9000bfc, 0x910003fd, 0xa90267fa}, {0xd10103ff, 0x6d0123e9, 0xa9027bfd, 0x910083fd},
                                       {0xd101c3ff, 0xa9017bfd, 0x910043fd, 0xa9026ffc}, {0xd10143ff, 0xa9017bfd, 0x910043fd, 0xa9025ff8}, {0xa9ba7bfd, 0xa9016ffc, 0x910003fd, 0xa90267fa}};
static uint32_t g_attr_tab[4][17];
static tex_t g_tex[4];
static void fake_main(void) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    g_mod[0] = (module_t){0}; snprintf(g_mod[0].name, sizeof g_mod[0].name, "main"); g_mod[0].base = B; g_mod[0].size = IMG; g_mod[0].text_end = TEXT_END; g_nmod = 1;
    for (int i = 0; i < 13; i++) *(uint64_t *)(B + CTXG + 8 * i) = (uint64_t)(uintptr_t)g_ctxbuf[i];
    for (size_t i = 0; i < sizeof k_slots / sizeof *k_slots; i++) *(void **)(B + (uintptr_t)k_slots[i][0]) = k_slots[i][1];
    for (int k = 0; k < 6; k++) memcpy(B + k_at[k], k_words[k], 16);
    *(uint64_t *)(B + ATAB) = (uint64_t)(uintptr_t)g_attr_tab;
    for (int j = 0; j < 17; j++) { g_attr_tab[1][j] = 0x1000u * (uint32_t)j + 0x22; g_attr_tab[2][j] = 0x2000u * (uint32_t)j + 0x25; }
    for (int i = 0; i < 4; i++) g_tex[i].d.format = i == 3 ? 0x36 : 0x25 + i;
}
static void ctx_reset(uint8_t *c) { memset(c, 0, 0x998); *(int32_t *)(c + 0x410) = -1; *(int32_t *)(c + 0x6bc) = -1; *(uint64_t *)(c + 0x988) = 0; }

// ---------------------------------------------------------------- the C twins against the disassembly
static void test_glstate(void) {
    ctx_reset(C);
    etr_vkn_state_c_glstate(C, 0x4000, ~0ull);
    CHECK_EQ(CU64(0x128), 0x4000); CHECK_EQ(CU32(0x144), 1); CHECK_EQ(CU32(0x148), 2); CHECK_EQ(CU32(0x14c), 1); CHECK_EQ(C[0x150], 0);
    for (int i = 0; i < 4; i++) CHECK_EQ(C[0x151 + i], 1);
    CHECK_EQ(CU32(0x188), 0); CHECK_EQ(CU32(0x18c), 0);
    const uint64_t w = 0x4000ull | 4 | 5u << 3 | 1u << 10 | 0x55ull << 20 | 0x0full << 28 | 1ull << 18;   // SRC_ALPHA, 1-SRC_ALPHA, alpha off, ref 0x55, mask 0x0f, REVERSE_SUBTRACT
    etr_vkn_state_c_glstate(C, w, w ^ CU64(0x128));
    CHECK_EQ(CU32(0x148), 5); CHECK_EQ(CU32(0x14c), 6); CHECK_EQ(CU32(0x144), 3); CHECK_EQ(C[0x150], 1); CHECK_EQ(C[0x154], 0); CHECK_EQ(C[0x151], 1);
    CHECK_EQ(CU32(0x188), 0x55); CHECK_EQ(CU32(0x18c), 0x0f); CHECK_EQ(CU64(0x128), w);
    // a diff with only the src bits: dst stays what it was although the word says otherwise (the original only applies the diff)
    const uint64_t w2 = (w & ~0x3full) | 1 | 7u << 3;
    etr_vkn_state_c_glstate(C, w2, 0x7);
    CHECK_EQ(CU32(0x148), 1); CHECK_EQ(CU32(0x14c), 6); CHECK_EQ(CU64(0x128), w2);
    // blend off: enable byte cleared by a diff in the factor bits
    etr_vkn_state_c_glstate(C, 0x4000, 0x4000 ^ w2);
    CHECK_EQ(C[0x150], 0); CHECK_EQ(C[0x154], 1);
}
static void test_polyofs(void) {
    ctx_reset(C); CU64(0x128) = 0x4000;
    etr_vkn_state_c_polyofs(C, 0, -2.0f, -5.0f);
    CHECK_EQ(CU64(0x128), 0x5800); CHECK(CF(0x2e0) == -5.0f && CF(0x2e4) == -2.0f);
    etr_vkn_state_c_polyofs(C, 1, 0.0f, 0.0f);
    CHECK_EQ(CU64(0x128), 0x4000); CHECK(CF(0x2e0) == 0.0f && CF(0x2e4) == 0.0f);
    etr_vkn_state_c_polyofs(C, 1, 1.0f, 0.0f);   // mode unchanged (FILL), values non-zero and bit 12 clear: bit 12 set
    CHECK_EQ(CU64(0x128), 0x5000);
    etr_vkn_state_c_polyofs(C, 1, 1.0f, 0.0f);   // consistent: nothing
    CHECK_EQ(CU64(0x128), 0x5000);
    etr_vkn_state_c_polyofs(C, 0, 0.0f, 0.0f);   // solid 0 but no values: solid -> FILL kept, bit 12 cleared
    CHECK_EQ(CU64(0x128), 0x4000);
}
static uint8_t g_rt[0xd0];
static void rt_desc(int ncol, int depth, int32_t w, int32_t h) {
    memset(g_rt, 0, sizeof g_rt);
    *(int32_t *)(g_rt + 0) = 1920; *(int32_t *)(g_rt + 4) = 1080; *(int32_t *)(g_rt + 8) = w; *(int32_t *)(g_rt + 0xc) = h;
    for (int i = 0; i < ncol; i++) { *(uint64_t *)(g_rt + 0x10 + 8 * i) = 0x1000 + (uint64_t)i; *(uint64_t *)(g_rt + 0x80 + 8 * i) = (uint64_t)(uintptr_t)&g_tex[i]; }
    if (depth) { *(uint64_t *)(g_rt + 0x70) = 0x2000; *(uint64_t *)(g_rt + 0xc0) = (uint64_t)(uintptr_t)&g_tex[3]; }
}
static void test_setrt(void) {
    ctx_reset(C);
    const uint64_t self = 0x7700001000ull;
    for (int i = 0; i < 8; i++) { CU64(0x198 + 8 * i) = 0xdead; CU64(0x1d8 + 8 * i) = 0xdead; }
    rt_desc(2, 1, -1, -1);
    CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 0, 0), 0);
    CHECK_EQ(CI32(0x140), 2); CHECK_EQ(CU64(0x198), (uint64_t)(uintptr_t)&g_tex[0]); CHECK_EQ(CU64(0x1a0), (uint64_t)(uintptr_t)&g_tex[1]);
    for (int i = 0; i < 8; i++) CHECK_EQ(CU64(0x1d8 + 8 * i), 0);
    for (int i = 2; i < 8; i++) CHECK_EQ(CU64(0x198 + 8 * i), 0);
    CHECK_EQ(CU64(0x298), (uint64_t)(uintptr_t)&g_tex[3]); CHECK_EQ(CU64(0x2a0), 0);
    CHECK_EQ(CU64(0x988), (uint64_t)(uintptr_t)g_rt); CHECK_EQ(CI32(0x2d8), 1920); CHECK_EQ(CI32(0x2dc), 1080); CHECK_EQ(C[0x980], 1); CHECK_EQ(C[0x981], 1);
    CI32(0x140) = 77; CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 0, 0), 1); CHECK_EQ(CI32(0x140), 77);   // the early exit touches nothing
    CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 1, 0), 0);
    CHECK_EQ(CI32(0x140), 2); CHECK_EQ(CU64(0x1d8), self + 0x218); CHECK_EQ(CU64(0x1e0), self + 0x228); CHECK_EQ(CU64(0x2a0), self + 0x2a8);
    CHECK_EQ(((view16 *)(C + 0x218))->base_level, 1); CHECK_EQ(((view16 *)(C + 0x228))->nlevels, 1); CHECK_EQ(((view16 *)(C + 0x2a8))->base_level, 1);
    CHECK_EQ(CI32(0x2d8), 960); CHECK_EQ(CI32(0x2dc), 540); CHECK_EQ(CI32(0x990), 1);
    // a layer only: colour views with level 0, no depth view
    CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 0, 3), 0); CHECK_EQ(CU64(0x1d8), self + 0x218); CHECK_EQ(CU64(0x2a0), 0); CHECK_EQ(CI32(0x994), 3);
    // explicit size, no depth
    rt_desc(1, 0, 640, 360); CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 0, 0), 0); CHECK_EQ(CI32(0x2d8), 640); CHECK_EQ(C[0x981], 0); CHECK_EQ(CU64(0x298), 0);
    // sparse: only target 1
    rt_desc(2, 0, -1, -1); *(uint64_t *)(g_rt + 0x10) = 0; CU64(0x988) = 0; CHECK_EQ(etr_vkn_state_c_setrt(C, self, g_rt, 0, 0), -1);   // (0x988: another description)
}
static void test_viewport(void) {
    ctx_reset(C); CI32(0x2d8) = 1280; CI32(0x2dc) = 720;
    etr_vkn_state_c_viewport(C, -10, 100, 2000, 300, 0);
    CHECK_EQ(CI32(0x2b8), -10); CHECK_EQ(CI32(0x2bc), 100); CHECK_EQ(CI32(0x2c0), 2000); CHECK_EQ(CI32(0x2c4), 300);
    CHECK_EQ(CI32(0x2c8), 0); CHECK_EQ(CI32(0x2cc), 100); CHECK_EQ(CI32(0x2d0), 1280); CHECK_EQ(CI32(0x2d4), 300);
    etr_vkn_state_c_viewport(C, 2000, 800, -5, 10, 0);   // beyond the target: x W-1, y H-1; negative width 0; height H - y
    CHECK_EQ(CI32(0x2c8), 1279); CHECK_EQ(CI32(0x2cc), 719); CHECK_EQ(CI32(0x2d0), 0); CHECK_EQ(CI32(0x2d4), 1);
    // the band: the last scissor is the full one again
    etr_vkn_state_c_viewport(C, 0, 100, 1280, 300, 100);
    CHECK_EQ(CI32(0x2cc), 100); CHECK_EQ(CI32(0x2d4), 300);
    etr_vkn_state_c_viewport2(C, 800, 600);
    CHECK_EQ(CI32(0x2b8), 0); CHECK_EQ(CI32(0x2bc), 0); CHECK_EQ(CI32(0x2c0), 800); CHECK_EQ(CI32(0x2c4), 600);
}
static uint8_t g_P[0x150], g_prog[0x2c10];
static void make_P(int n, int na, int layout) {
    memset(g_P, 0, sizeof g_P);
    *(int32_t *)(g_P + 0xa4) = n; *(int32_t *)(g_P + 0xa0) = na; *(int32_t *)(g_P + 0x108) = layout;
    for (int i = 0; i < n; i++) ((vs_st *)(g_P + 0xc8 + 8 * i))->stride = 12u + 4u * (uint32_t)i;
}
static void test_vtx(void) {
    ctx_reset(C);
    memset(g_prog, 0, sizeof g_prog); g_prog[0x2c08] = 2; *(uint64_t *)(g_prog + 0x38) = 77;
    make_P(2, 3, 1);
    etr_vkn_state_c_vtxlayout(C, g_P, g_prog, 0x4000);
    CHECK_EQ(CU64(0x128), 0x4000); CHECK_EQ(C[0x17d], 1); CHECK_EQ(CU64(0x130), (uint64_t)(uintptr_t)g_prog); CHECK_EQ(CU64(0x138), 77);
    CHECK_EQ(CI32(0x378), 2); CHECK_EQ(((vs_st *)(C + 0x330))->stride, 12); CHECK_EQ(((vs_st *)(C + 0x338))->stride, 16); CHECK_EQ(((vs_st *)(C + 0x340))->stride, 1);
    CHECK_EQ(CI32(0x328), 3); CHECK_EQ(CI32(0x410), 1);
    for (int j = 0; j < 3; j++) CHECK_EQ(CU32(0x2e8 + 4 * j), g_attr_tab[1][j]);
    CHECK_EQ(CU32(0x2e8 + 12), 0);
    uint8_t before[0x998]; memcpy(before, C, sizeof before);
    etr_vkn_state_c_vtxlayout(C, g_P, g_prog, 0x4000);
    CHECK(!memcmp(before, C, sizeof before));   // nothing changed
    // the extra stream: total + 1, attribute 14 = format 3 at stream n, the others up to 13 defaults
    CI32(0x6bc) = 4; CU32(0x2e8 + 4 * 5) = 0xffff;
    make_P(2, 3, 2);
    etr_vkn_state_c_vtxlayout(C, g_P, g_prog, 0x4000);
    CHECK_EQ(CI32(0x378), 3); CHECK_EQ(CI32(0x328), 4); CHECK_EQ(CI32(0x410), 2);
    va_st a; memcpy(&a, C + 0x320, 4); CHECK(a.fmt == 3 && a.stream == 2 && a.offset == 0);
    CHECK_EQ(CU32(0x2e8 + 4 * 5), 0); CHECK_EQ(CU32(0x2e8), g_attr_tab[2][0]);
}

// ---------------------------------------------------------------- the hooks around stand-in originals (DM_VK_NATIVE=2, PIPECHECK=2)
static int g_wrong;
static void o_glstate(uint8_t *st, uint64_t w, uint64_t d) {
    // the nested call: the original reaches the hooked RB_GL_State itself in W_VtxLayout; here once more through the hook (skips its check)
    etr_vkn_state_c_glstate(st - 0x110, w, d);
    if (g_wrong) st[0x60] ^= 1;   // ctx+0x170: an NVN object (not compared)
    if (g_wrong == 2) st[0x40] ^= 1;   // ctx+0x150: the blend byte
}
static void o_setrt(uint8_t *c, const uint8_t *rt, int l, int y) { etr_vkn_state_c_setrt(c, (uint64_t)(uintptr_t)c, rt, l, y); if (g_wrong) c[0x984] = 9; }
static void o_polyofs(uint8_t *c, uint32_t s, float f, float u) { etr_vkn_state_c_polyofs(c, s, f, u); }
static void o_viewport(uint8_t *c, const void *g, const void *p, int x, int y, int w, int h, uint64_t wd, int b) { (void)g; (void)p; (void)wd; etr_vkn_state_c_viewport(c, x, y, w, h, b); c[0x118] = 1; /* W_Draw_A's: not compared */ }
static void o_viewport2(uint8_t *c, const void *g, const void *p, int w, int h, uint64_t wd) { (void)g; (void)p; (void)wd; etr_vkn_state_c_viewport2(c, w, h); }
static void o_vtx(uint8_t *st, const uint8_t *P, const uint8_t *prog, uint64_t w) {
    uint8_t *c = st - 0x110;
    const uint64_t d = *(uint64_t *)(c + 0x128) ^ w;
    if (d) ((void (*)(uint8_t *, uint64_t, uint64_t))etr_vkn_state_hook(ETR_STH_GLSTATE))(st, w, d);
    etr_vkn_state_c_vtxlayout(c, P, prog, w);
}
static void test_shadow(void) {
    etr_vkn_state_set_original(ETR_STH_GLSTATE, (void *)o_glstate); etr_vkn_state_set_original(ETR_STH_SETRT, (void *)o_setrt);
    etr_vkn_state_set_original(ETR_STH_POLYOFS, (void *)o_polyofs); etr_vkn_state_set_original(ETR_STH_VIEWPORT, (void *)o_viewport);
    etr_vkn_state_set_original(ETR_STH_VIEWPORT2, (void *)o_viewport2); etr_vkn_state_set_original(ETR_STH_VTXLAYOUT, (void *)o_vtx);
    void (*hg)(uint8_t *, uint64_t, uint64_t) = etr_vkn_state_hook(ETR_STH_GLSTATE);
    void (*hs)(uint8_t *, const uint8_t *, int, int) = etr_vkn_state_hook(ETR_STH_SETRT);
    void (*hp)(uint8_t *, uint32_t, float, float) = etr_vkn_state_hook(ETR_STH_POLYOFS);
    void (*hv)(uint8_t *, const void *, const void *, int, int, int, int, uint64_t, int) = etr_vkn_state_hook(ETR_STH_VIEWPORT);
    void (*hv2)(uint8_t *, const void *, const void *, int, int, uint64_t) = etr_vkn_state_hook(ETR_STH_VIEWPORT2);
    void (*hl)(uint8_t *, const uint8_t *, const uint8_t *, uint64_t) = etr_vkn_state_hook(ETR_STH_VTXLAYOUT);
    ctx_reset(C); CI32(0x2d8) = 1280; CI32(0x2dc) = 720;
    g_wrong = 0;
    hg(C + 0x110, 0x4000, ~0ull); hg(C + 0x110, 0x4000 | 5, 5);
    rt_desc(2, 1, -1, -1); hs(C, g_rt, 0, 0); hs(C, g_rt, 1, 0);
    hp(C, 0, -2.0f, -5.0f); hv(C, NULL, NULL, 5, 6, 700, 500, 0, 0); hv2(C, NULL, NULL, 640, 480, 0);
    make_P(2, 3, 1); memset(g_prog, 0, sizeof g_prog); hl(C + 0x110, g_P, g_prog, 0x4000 | 1ull << 51);
    etr_vkn_state_stats st; etr_vkn_state_stats_get(&st);
    for (int k = 0; k < ETR_STH_N; k++) { CHECK(st.shadow_cmp[k] >= 1); CHECK_EQ(st.shadow_bad[k], 0); }
    CHECK_EQ(st.shadow_cmp[ETR_STH_GLSTATE], 2);   // the nested RB_GL_State inside W_VtxLayout skipped its own check
    CHECK_EQ(st.hooks[ETR_STH_GLSTATE], 3);
    g_wrong = 1; hg(C + 0x110, 0x4000, 0x4000 ^ CU64(0x128));   // an NVN-object byte: not a difference
    etr_vkn_state_stats_get(&st); CHECK_EQ(st.shadow_bad[ETR_STH_GLSTATE], 0);
    g_wrong = 2; hg(C + 0x110, 0x4000 | 1, 1);
    rt_desc(1, 0, 64, 64); hs(C, g_rt, 0, 0);
    etr_vkn_state_stats_get(&st); CHECK_EQ(st.shadow_bad[ETR_STH_GLSTATE], 1); CHECK_EQ(st.shadow_bad[ETR_STH_SETRT], 1);
    g_wrong = 0;
    uint32_t first; uint8_t a[0x998] = {0}, b[0x998] = {0};
    b[0x160] = 1; CHECK_EQ(etr_vkn_state_cache_diff(a, b, 0, &first), 0);
    b[0x17d] = 1; b[0x990] = 1; CHECK_EQ(etr_vkn_state_cache_diff(a, b, 0, &first), 2); CHECK_EQ(first, 0x17d);
    CHECK_EQ(etr_vkn_state_cache_diff(a, b, 1, &first), 0);
}

// ---------------------------------------------------------------- the draws (router notes) and the old path's comparer
static xbg_pipecheck_old old_of(void) {   // what the old path's State holds after the HLE applied RB_GL_State's NVN calls for C's word
    xbg_pipecheck_old o; memset(&o, 0, sizeof o);
    const uint64_t w = CU64(0x128);
    o.prim = 4; o.rt_n = CI32(0x140);
    for (int i = 0; i < o.rt_n; i++) o.rt_fmt[i] = (uint32_t)((const tex_t *)(uintptr_t)CU64(0x198 + 8 * i))->d.format;
    o.depth_fmt = CU64(0x298) ? (uint32_t)((const tex_t *)(uintptr_t)CU64(0x298))->d.format : 0;
    static const uint8_t src[8] = {2, 1, 9, 10, 5, 6, 7, 8}, eq[4] = {1, 3, 4, 5}, df[4] = {4, 7, 8, 3};
    for (int i = 0; i < o.rt_n; i++) {
        blend_st b = {0}; b.src_rgb = b.src_a = src[w & 7]; b.dst_rgb = b.dst_a = ((w >> 3) & 7) + 1; b.eq_rgb = b.eq_a = eq[(w >> 18) & 3];
        memcpy(&o.blend[i], &b, 8);
        if (w & 0xc003f) o.blend_en |= 1u << i;
        o.mask |= (uint32_t)(~(w >> 7) & 15) << (4 * i);
    }
    ds_st d = {0}; d.dt = !((w >> 51) & 1); d.dw = !((w >> 6) & 1); d.df = df[(w >> 13) & 3]; memcpy(&o.ds, &d, 8);
    poly_st p = {0}; p.cull = (w >> 15 & 1) ? 0 : (w >> 16 & 1) ? 1 : 2; p.front = (w >> 50 & 1) ? 0 : 1; p.mode = (w >> 11 & 1) ? 1 : 2; memcpy(&o.poly, &p, 4);
    o.stencil_cmp = o.stencil_wr = ~0u;
    for (int i = 0; i < CI32(0x328) && i < 16; i++) o.attrib[i] = CU32(0x2e8 + 4 * i);
    for (int i = 0; i < CI32(0x378) && i < 16; i++) o.stride[i] = ((vs_st *)(C + 0x330 + 8 * i))->stride;
    o.pipe = 0x111; o.pass = 0x222; o.layout = 0x333;
    return o;
}
static void test_draws(void) {
    ctx_reset(C); CI32(0x2d8) = 1280; CI32(0x2dc) = 720;
    etr_vkn_state_c_glstate(C, 0x4000, ~0ull);
    rt_desc(1, 1, -1, -1); etr_vkn_state_c_setrt(C, (uint64_t)(uintptr_t)C, g_rt, 0, 0);
    make_P(1, 2, 1); memset(g_prog, 0, sizeof g_prog); etr_vkn_state_c_vtxlayout(C, g_P, g_prog, 0x4000);
    CHECK(etr_vkn_state_watch);
    etr_vkn_state_stats st0; etr_vkn_state_stats_get(&st0);
    const uint64_t cb = 0xcb0;
    etr_vkn_state_note(ETR_ST_NOTE_BEGIN, 5, cb, 0);
    etr_vkn_state_note(ETR_ST_NOTE_PROG, 5, cb, 0xabc000);
    for (int i = 0; i < 3; i++) etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);
    etr_vkn_state_c_glstate(C, 0x4000 | 1ull << 6, 1ull << 6);   // depth write off: a new key
    etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);
    etr_vkn_state_c_glstate(C, 0x4000 | 0x55ull << 20, (0x4000 | 1ull << 6) ^ (0x4000 | 0x55ull << 20));   // only dynamic bits more, and write back on
    etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);
    etr_vkn_state_c_glstate(C, 0x4000 | 0x66ull << 20, 0x33ull << 20);   // the stencil reference alone: the same key
    etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);
    rt_desc(2, 1, -1, -1); CU64(0x988) = 0; etr_vkn_state_c_setrt(C, (uint64_t)(uintptr_t)C, g_rt, 0, 0);   // other targets (another description): a pass and a key
    etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);
    etr_vkn_state_note(ETR_ST_NOTE_BEGIN, 5, cb, 0); etr_vkn_state_note(ETR_ST_NOTE_PROG, 5, cb, 0xabc000);
    etr_vkn_state_note(ETR_ST_NOTE_DRAW, 5, cb, 4);   // a new recording: a bind and a pass again
    etr_vkn_state_stats st; etr_vkn_state_stats_get(&st);
    CHECK_EQ(st.draws - st0.draws, 8);
    CHECK_EQ(st.binds - st0.binds, 5);   // first, depth write, write back on, new targets, new recording
    CHECK_EQ(st.passes - st0.passes, 3);
    CHECK(st.keys - st0.keys == 3);       // 0x4000 / write off / two targets (the new recording's key is known)
    CHECK_EQ(g_ntag, 8);
    // the old path's comparer, for the last draw (its tag is g_tags[7]): equal
    CHECK(xbg_pipecheck_fn != NULL);
    xbg_pipecheck_old o = old_of(); o.tag = g_tags[7];
    xbg_pipecheck_fn(&o);
    etr_vkn_state_stats_get(&st); CHECK_EQ(st.pc_compared, 1); CHECK_EQ(st.pc_bad, 0);
    // a depth func the old path holds differently
    ds_st d; memcpy(&d, &o.ds, 8); d.df = 7; memcpy(&o.ds, &d, 8); xbg_pipecheck_fn(&o);
    etr_vkn_state_stats_get(&st); CHECK_EQ(st.pc_bad, 1); CHECK_EQ(st.pc_field[3], 1);
    o = old_of(); o.tag = 0; xbg_pipecheck_fn(&o); etr_vkn_state_stats_get(&st); CHECK_EQ(st.pc_untagged, 1);
    o.tag = 999999; xbg_pipecheck_fn(&o); etr_vkn_state_stats_get(&st); CHECK_EQ(st.pc_lost, 1);
    // the old path changes its pipeline (another render pass object) where our key stayed: draws 1 and 2 of the first recording
    o = old_of(); o.tag = g_tags[0]; xbg_pipecheck_fn(&o); o.tag = g_tags[1]; o.pipe = 0x444; o.pass = 0x555; xbg_pipecheck_fn(&o);
    etr_vkn_state_stats_get(&st); CHECK_EQ(st.old_only[0], 1);
    etr_vkn_state_census();
}

// ---------------------------------------------------------------- DM_VK_NATIVE=1: effects
static uint32_t g_ref[2], g_cmpm[2]; static float g_bias[3]; static int g_dyn_calls;
static VKAPI_ATTR void VKAPI_CALL t_ref(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { (void)cb; g_dyn_calls++; if (f & 1) g_ref[0] = v; if (f & 2) g_ref[1] = v; }
static VKAPI_ATTR void VKAPI_CALL t_cmp(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { (void)cb; g_dyn_calls++; if (f & 1) g_cmpm[0] = v; if (f & 2) g_cmpm[1] = v; }
static VKAPI_ATTR void VKAPI_CALL t_wr(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v) { (void)cb; (void)f; (void)v; g_dyn_calls++; }
static VKAPI_ATTR void VKAPI_CALL t_bias(VkCommandBuffer cb, float c, float cl, float s) { (void)cb; g_dyn_calls++; g_bias[0] = c; g_bias[1] = cl; g_bias[2] = s; }
static VKAPI_ATTR void VKAPI_CALL t_lw(VkCommandBuffer cb, float w) { (void)cb; (void)w; g_dyn_calls++; }
static VkCommandBuffer new_cb(void) {
    const vkn_dev *d = vkn_device(); VkCommandPool pool; VkCommandBuffer cb;
    const VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family};
    vkCreateCommandPool(d->dev, &pi, NULL, &pool);
    const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    vkAllocateCommandBuffers(d->dev, &ai, &cb);
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}
static int count_ev(VkCommandBuffer cb, int op, const mk_ev **last) {
    int n = 0;
    for (uint64_t q = mk_ev_base; q < mk_seq; q++) { const mk_ev *e = mk_ev_at(q); if (e && e->cb == cb && e->op == op) { n++; if (last) *last = e; } }
    return n;
}
static void test_native(void) {
    etr_vkn_state_test_native(1);
    etr_vkn_state_test_dyn((void *)t_ref, (void *)t_cmp, (void *)t_wr, (void *)t_bias, (void *)t_lw);   // (the mock has no such entries)
    void (*hg)(uint8_t *, uint64_t, uint64_t) = etr_vkn_state_hook(ETR_STH_GLSTATE);
    void (*hp)(uint8_t *, uint32_t, float, float) = etr_vkn_state_hook(ETR_STH_POLYOFS);
    void (*hv)(uint8_t *, const void *, const void *, int, int, int, int, uint64_t, int) = etr_vkn_state_hook(ETR_STH_VIEWPORT);
    ctx_reset(C); CI32(0x2d8) = 1280; CI32(0x2dc) = 720;
    static uint8_t vc[0xb420]; *(uint32_t *)(vc + 0xb410) = 3; CU64(0x100) = (uint64_t)(uintptr_t)vc;
    hg(C + 0x110, 0x4000 | 0x37ull << 20 | 0xf0ull << 28, ~0ull);   // the C twin, no original: ref 0x37, masks 0xf0
    hp(C, 0, -2.0f, -5.0f);
    etr_vkn_state_stats st; etr_vkn_state_stats_get(&st);
    CHECK_EQ(CU32(0x188), 0x37); CHECK_EQ(CU64(0x128), 0x4000ull | 0x37ull << 20 | 0xf0ull << 28 | 0x1800);
    VkCommandBuffer cb = new_cb();
    etr_vkn_state_viewport(5, 10, 20, 300, 200); etr_vkn_state_scissor(5, -4, 3, 50, 60); etr_vkn_state_depth_range(5, 0.0f, 0.5f);
    etr_vkn_state_flush(5, cb);
    const mk_ev *e = NULL;
    CHECK_EQ(count_ev(cb, MK_E_VIEWPORT, &e), 1); CHECK(e && e->vp.y == 220.0f && e->vp.height == -200.0f && e->vp.maxDepth == 0.5f);
    CHECK_EQ(count_ev(cb, MK_E_SCISSOR, &e), 1); CHECK(e && e->rect.offset.x == 0 && e->rect.offset.y == 3 && e->rect.extent.width == 50);
    CHECK_EQ(g_ref[0], 0x37); CHECK_EQ(g_ref[1], 0x37); CHECK_EQ(g_cmpm[0], 0xf0); CHECK(g_bias[0] == -5.0f && g_bias[2] == -2.0f && g_bias[1] == 0.0f);
    const int calls = g_dyn_calls;
    etr_vkn_state_flush(5, cb); CHECK_EQ(g_dyn_calls, calls); CHECK_EQ(count_ev(cb, MK_E_VIEWPORT, NULL), 1);   // nothing dirty
    VkCommandBuffer cb2 = new_cb(); etr_vkn_state_flush(5, cb2); CHECK_EQ(count_ev(cb2, MK_E_VIEWPORT, NULL), 1); CHECK(g_dyn_calls > calls);   // all again
    (void)hv;
    // W_SetRT at =1: the cache as at =2, and the engine's SetRenderTargets call made through the game's table (package 2.4's native)
    void (*hs)(uint8_t *, const uint8_t *, int, int) = etr_vkn_state_hook(ETR_STH_SETRT);
    rt_desc(2, 1, -1, -1); CU64(0x988) = 0; hs(C, g_rt, 0, 0);
    CHECK_EQ(g_setrt_calls, 1); CHECK_EQ(g_setrt_n, 2); CHECK(g_setrt_c == C + 0x198 && g_setrt_v == C + 0x1d8 && g_setrt_d == &g_tex[3]);
    hs(C, g_rt, 0, 0); CHECK_EQ(g_setrt_calls, 1);   // the early exit: no call
    // a draw without the program's modules: no pipeline, counted
    const uint64_t np = etr_vkn_state_ctx_no_pipe(5);
    const etr_vkn_state_bind b = {0};
    CHECK(etr_vkn_state_draw(C, 5, cb2, 4, &b) == VK_NULL_HANDLE); CHECK_EQ(etr_vkn_state_ctx_no_pipe(5), np + 1);
    etr_vkn_state_rt t; CHECK_EQ(etr_vkn_state_targets(C, &t), 0); CHECK_EQ(t.width, 1920); CHECK_EQ(t.n, 2);
    etr_vkn_state_test_native(0);
}

static void child_off(void) {   // PIPECHECK unset at DM_VK_NATIVE=2: nothing patched, no watch
    unsetenv("DM_VK_NATIVE_PIPECHECK"); unsetenv("DM_VK_NATIVE_STATE");
    etr_vkn_state_install(B, IMG, TEXT_END);
    if (etr_vkn_state_watch || etr_vkn_state_pipecheck()) _exit(1);
    etr_vkn_state_stats s; etr_vkn_state_stats_get(&s);
    _exit(0);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    fake_main();
    vkn_set_mode(VKN_ALONGSIDE);
    { const pid_t p = fork(); if (!p) child_off(); int stt = 0; waitpid(p, &stt, 0); CHECK(WIFEXITED(stt) && WEXITSTATUS(stt) == 0); }
    setenv("DM_VK_NATIVE_PIPECHECK", "2", 1);
    etr_vkn_state_install(B, IMG, TEXT_END);   // (the C twins reach the game's NVN table through the installed image)
    CHECK_EQ(etr_vkn_state_pipecheck(), 2);
    test_glstate(); test_polyofs(); test_setrt(); test_viewport(); test_vtx();
    test_shadow();
    test_draws();
    test_native();
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("etr_vkn_state_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_state_test: %d checks passed\n", g_checks);
    return 0;
}
