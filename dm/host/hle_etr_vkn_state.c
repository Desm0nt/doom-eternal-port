// [ETERNAL route B] Package 2.2 (docs/NATIVE_PLAN_2026-11-25.md 2.4, 3.3 p.1, 3.7; docs/native/ETR-MAP-2.md 1-3, 6, 7): state and
// pipelines, the game side. main = main.raw of update v983040; the core is dm/gfx/vkn/vkn_pso.c (no game addresses there).
//
// The six wrappers (work/re-native/etr_site_verdicts.tsv: 73 NVN sites, verdict "wrapper hook", module hle_etr_vkn_state.c). Each
// site is checked word for word at install (the first 4 instructions; tools/etr_vkn_check.py proves them position independent and
// no branch of .text lands inside the 16-byte window) and patched to `ldr x16, #8; br x16; .quad stub` (etr_vkn_stack_stub: the hook
// runs on this thread's 1 MiB host stack). The original stays reachable through a trampoline (its 4 words + a jump to start + 16).
//   0x32899d4 RB_GL_State(state = ctx+0x110, word, diff)     the state word -> cache 0x128, 0x144..0x154, 0x188 / 0x18c
//   0x3288d9c W_SetRT(ctx, rtDesc, level, layer)            targets -> 0x140, 0x198..0x2a0 (+ views 0x218..0x2b7), 0x2d8 / 0x2dc,
//                                                           0x980 / 0x981, 0x988..0x994
//   0x3289eb8 W_PolyOfs(ctx, solid, factor s0, units s1)     bits 11 / 12 of the word, 0x2e0 (units) / 0x2e4 (factor)
//   0x3287478 W_Viewport(ctx, geo, prog, x, y, w, h, word, band)   viewport / scissor 0x2b8..0x2d4, then the engine's view
//                                                           constants (0x33469b0, 0x334552c, 0x32e3500 -> UBO 0 of three stages)
//                                                           and W_Draw_A of a full-screen geometry
//   0x3287758 W_Viewport2(ctx, geo, prog, w, h, word)        the same without the scissor, at (0, 0)
//   0x328a7fc W_VtxLayout(state, P, prog, word)             RB_GL_State, the program (0x130 / 0x138, 0x17d), vertex streams 0x330..,
//                                                           0x378, attributes 0x2e8.., 0x328, 0x410
// Each has a C twin (st_*_impl below: the disassembly line by line; it writes the engine's cache EXACTLY as the original - the rest
// of the engine reads it). The CPU-only NVN calls of the originals (texture views, vertex stream / attribute states: objects in the
// cache that the engine reads back) are made through the game's own NVN table, as the original makes them. The NVN state objects of
// the word (0x158..0x17c: colour, blend, channel mask, depth-stencil, polygon) are left alone: only the NVN bind entries read them,
// and at DM_VK_NATIVE=1 those are ours. Command-buffer calls are replaced by what route B needs: dynamic state of the context, the
// bound program, the engine's scissor for the clears (etr_vkn_rec_scissor). SetRenderTargets stays a call of the game's NVN table (at =1
// package 2.4's native entry: it takes the targets and ends an open pass).
//   DM_VK_NATIVE=2   the hooks call the original (the old path draws) - and only when DM_VK_NATIVE_STATE=1 (default: on with
//                    PIPECHECK=2, else off: nothing is patched). With PIPECHECK=2 each hook runs its C twin on a copy of the
//                    context taken before the original and compares the cache bytes after: "shadow" mismatches = the C twin is not
//                    exact (red, the first ones with offset and bytes).
//   DM_VK_NATIVE=1   the C twin instead of the original (the original's NVN sites are never reached).
//
// The pipeline of a draw: the inputs (word, bound program, targets, vertex layout, primitive) are copied from the cache into a
// per-context record; an unchanged draw costs one memcmp. On a change the key is made (vkn_pso_key: normalised word, program,
// NVN formats of the targets read from their NVNtexture objects, vertex layout content id, primitive) and looked up in the shared
// table (lock-free). DM_VK_NATIVE=1: built on a miss (modules of the program's stage keys, hle_etr_vkn_create.c) and bound when it
// differs from the last one bound in this command buffer.
//
// DM_VK_NATIVE_PIPECHECK (default 0):
//   1  counters (modes 2 and 1): per context draws, pipeline binds (key different from the previous draw's in the same command
//      buffer - the number of vkCmdBindPipeline our driver would record), passes (target changes with draws), distinct keys; the
//      census line "state/10s" every 10 s. At DM_VK_NATIVE=2 the draws come from the command-buffer router (hle_etr_vkn_cmd.c).
//   2  1 + at DM_VK_NATIVE=2: (a) the old path's pipeline for the SAME draw: a tag record goes into the NVN command stream right
//      before the draw (hle_nvn.c nvn_hle_pipecheck_tag); the translator's draw() hands the state it built its pipeline from, the
//      VkPipeline and the tag back (gfx/vulkan/engine/xbg_pipecheck.h); the fields are compared at the NVN level (what RB_GL_State
//      passes to NVN = what the old path's State holds) - counted by field, the first 12 logged in full; the old path's own pipeline
//      changes per context are counted next to ours, and the changes the old path makes while our key stays are split by cause
//      (render pass object, pipeline layout, occlusion counting variant, other); (b) the shadow check of the hooks (above).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "../gfx/vkn/vkn_drvw.h"   // [4.3 27.11] DM_GFX_DEPTH_BIAS_X2 (hle_etr_vkn_drv.c; weak)
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vulkan/engine/xbg_pipecheck.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_ctx.h"   // [P3]
#include "hle_etr_vkn_direct.h"   // [1.1 27.11] the hooks without the host-stack stub (DM_VK_NATIVE_DIRECT=1)
#include "hle_etr_vkn_fsprog.h"   // [5.20 V0 1.12] DM_VK_NATIVE_FSPROG: the query spans by bound pipeline
#include "hle_etr_vkn_visbuf.h"   // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the id target of the pre-pass (ETR_VISBUF_VARIANT)
#pragma weak etr_vkn_direct_hook

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---- the game (update v983040 main) ----
enum {
    A_GLSTATE = 0x32899d4, A_SETRT = 0x3288d9c, A_POLYOFS = 0x3289eb8, A_VIEWPORT = 0x3287478, A_VIEWPORT2 = 0x3287758, A_VTXLAYOUT = 0x328a7fc,
    F_VIEW_SIZE = 0x33469b0, F_VIEW_PARMS = 0x334552c, F_VIEW_UBO = 0x32e3500, F_DRAW_A = 0x328abd4, F_FATAL = 0x3510948, S_SPARSE = 0x4c8ee5e,
    G_TILED_CVAR = 0x76a13d8, G_ATTR_TABLE = 0x7699620, CTX_GLOBALS = 0x788ab20, CTX_N = ETR_CTX_REC,   /* [P3] the 13 + the chunk recorders */
    // the game's NVN table slots of the CPU-object calls the wrappers make
    S_VIEW_DEFAULTS = 0x76af7b0, S_VIEW_LEVELS = 0x76af7b8, S_VS_GETSTRIDE = 0x76afcc8, S_VS_SETSTRIDE = 0x76afcb8,
    S_VA_DEFAULTS = 0x76afc88, S_VA_FORMAT = 0x76afc90, S_VA_STREAM = 0x76afc98,
    S_SET_RT = 0x76b0020,   // nvnCommandBufferSetRenderTargets: at =1 package 2.4's native function (the engine's targets reach the pass layer there)
};
static const uint32_t k_site[ETR_STH_N] = {A_GLSTATE, A_SETRT, A_POLYOFS, A_VIEWPORT, A_VIEWPORT2, A_VTXLAYOUT};
static const char *const k_hname[ETR_STH_N] = {"RB_GL_State", "W_SetRT", "W_PolyOfs", "W_Viewport", "W_Viewport2", "W_VtxLayout"};
static const uint32_t k_words[ETR_STH_N][4] = {   // the first 4 instructions (all position independent: stp / str / mov / sub / add)
    {0xa9ba7bfd, 0xf9000bfb, 0x910003fd, 0xa90267fa}, {0xa9ba7bfd, 0xf9000bfc, 0x910003fd, 0xa90267fa}, {0xd10103ff, 0x6d0123e9, 0xa9027bfd, 0x910083fd},
    {0xd101c3ff, 0xa9017bfd, 0x910043fd, 0xa9026ffc}, {0xd10143ff, 0xa9017bfd, 0x910043fd, 0xa9025ff8}, {0xa9ba7bfd, 0xa9016ffc, 0x910003fd, 0xa90267fa}};
static const uint32_t k_efn[ETR_STF_N] = {F_VIEW_SIZE, F_VIEW_PARMS, F_VIEW_UBO, F_DRAW_A, F_FATAL};
static const char *const k_ctx_name[ETR_CTX_GAME] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION",
                                              "CLUSTER_SETUP_TILES", "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND",
                                              "POST_PROCESS_GUI", "END_FRAME"};

static uint8_t *g_base; static uint64_t g_size;
static int g_on, g_native, g_pc, g_hooks; int etr_vkn_state_watch;
static void *g_orig[ETR_STH_N]; static void *g_efnp[ETR_STF_N];
int etr_vkn_state_pipecheck(void) { return g_pc; }
void etr_vkn_state_test_native(int on) { g_native = on; }   // host tests: DM_VK_NATIVE=1 is refused at boot until stage 2

// ---- the recorder of packages 2.1 / 2.4 (hle_etr_vkn_rec.h, branch vkn-frame; until the merge this tree has no such file: the
// declarations below, weak; NULL = nothing records natively). With the file: its types, the open pass (render pass + formats for the
// pipelines) and the viewport flip of vkn_rpass.h (vkn_rp_viewport). ----
#if __has_include("hle_etr_vkn_rec.h")
#include "hle_etr_vkn_rec.h"
#define ST_HAVE_RPASS 1
const vkn_rp_info *etr_vkn_rec_pass(etr_vkn_rec *r) __attribute__((weak));
#else
typedef struct etr_vkn_rec etr_vkn_rec;
#define ST_HAVE_RPASS 0
#endif
etr_vkn_rec *etr_vkn_rec_cur(void *nvn_cmdbuf) __attribute__((weak));
int etr_vkn_rec_ctx_index(etr_vkn_rec *r) __attribute__((weak));
int etr_vkn_ceil_scissor(int ctx, VkRect2D *r) __attribute__((weak));   // [5.1 29.11] hle_etr_vkn_ceil.c: DM_VK_NATIVE_CEIL's 1x1 scissors
void etr_vkn_rec_scissor(etr_vkn_rec *r, int32_t x, int32_t y, int32_t w, int32_t h) __attribute__((weak));   // the clears respect the engine's scissor
static inline VkViewport st_viewport_vk(float x, float y, float w, float h, float zn, float zf) {
#if ST_HAVE_RPASS
    return vkn_rp_viewport(x, y, w, h, zn, zf);
#else
    const VkViewport v = {x, y + h, w, -h, zn, zf}; return v;   // = vkn_rp_viewport of 2.4 (the old path's flip: negative height)
#endif
}
// ---- the old path's comparer door (hle_nvn.c / xbg_game.cpp; weak: the host tests link without them) ----
void nvn_hle_pipecheck_tag(void *nvn_cmdbuf, uint64_t tag) __attribute__((weak));
extern void (*xbg_pipecheck_fn)(const xbg_pipecheck_old *o) __attribute__((weak));
// ---- hle_etr_vkn_create.c ----
int etr_vkn_create_program_info(const void *prog, uint64_t keys[6], VkShaderModule mods[5], uint16_t *vs_inputs) __attribute__((weak));
// [Р6 2.12] hle_etr_vkn_warm.c DM_VK_NATIVE_ASYNC_PIPE: 1 = a cold key's draw is left out, its pipeline built off the frame
int etr_vkn_warm_async(const vkn_pso_key *k, const vkn_pso_src *src, uint32_t w, uint32_t h, int dry) __attribute__((weak));

// ---- cache access ----
#define U8(o) (*(uint8_t *)(c + (o)))
#define I32(o) (*(int32_t *)(c + (o)))
#define U32(o) (*(uint32_t *)(c + (o)))
#define U64(o) (*(uint64_t *)(c + (o)))
#define F32(o) (*(float *)(c + (o)))
#define RI32(p, o) (*(const int32_t *)((const uint8_t *)(p) + (o)))
#define RU64(p, o) (*(const uint64_t *)((const uint8_t *)(p) + (o)))
#define SLOT(a) (*(void *const *)(g_base + (a)))
typedef void (*fn_view_def)(void *); typedef void (*fn_view_lv)(void *, int, int);
typedef int64_t (*fn_getstride)(const void *); typedef void (*fn_setstride)(void *, int64_t);
typedef void (*fn_va_def)(void *); typedef void (*fn_va_fmt)(void *, int, int64_t); typedef void (*fn_va_stream)(void *, int);
typedef void (*fn_view_size)(void *, int, int, int, int); typedef void (*fn_view_parms)(void *, void *, void *); typedef uint32_t (*fn_view_ubo)(void *, uint64_t, void *);
typedef void (*fn_draw_a)(void *, const void *, const void *, uint64_t, void *); typedef void (*fn_fatal)(const char *);
typedef void (*fn_set_rt)(void *, int, const void *, const void *, const void *, const void *);

static uint64_t g_ctxp[CTX_N];
static int ctx_index_of(const void *ctx) {
    for (int i = 0; i < ETR_CTX_GAME; i++) {   // [P3] (the game's table)
        if (!g_ctxp[i] && g_base) g_ctxp[i] = __atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE);
        if (g_ctxp[i] == (uint64_t)(uintptr_t)ctx) return i;
    }
    return -1;
}

// ---- per context ----
typedef struct st_raw {   // the inputs of a draw's pipeline, as bytes (zeroed beyond the counts)
    uint64_t word, prog, rt[8], depth;
    uint32_t nrt, nattr, nstream, prim;
    uint32_t attr[16];
    uint64_t stream[9];
    uint64_t restart;
    uint64_t variant;   // [хвосты 26.11] etr_vkn_state_bind.variant (0 in mode 2)
} st_raw;
typedef struct st_dyn { float vp[4], dr[2], bias[3], lw; int32_t sc[4]; uint32_t cmp[2], wr[2], ref[2]; uint32_t ever; } st_dyn;   // ever: [2.3] D_VP / D_SC once set
enum { D_VP = 1, D_SC = 2, D_CMP = 4, D_WR = 8, D_REF = 16, D_BIAS = 32, D_LW = 64, D_ALL = 127 };
typedef struct st_ctx {
    st_raw raw; int raw_ok;
    vkn_pso_key key, bound_key; int bound_ok;   // bound_key: the last key of this command buffer
    uint64_t cb, rtid[13]; int rt_ok;            // the command buffer (generation) and the pass identity of the last draw
    const void *prog;                           // the last bound NVNprogram (BindProgram)
    const void *pk_prog; uint64_t pk[6]; uint8_t npk;   // PIPECHECK=2: the stage keys of pk_prog (hle_etr_vkn_create.c), 0 = not known yet
    int32_t ov_n, ov_328, ov_410;               // W_VtxLayout's extra-stream path bound ov_n attributes (valid while 0x328 / 0x410 hold these)
    // DM_VK_NATIVE=1
    VkPipeline bound; VkCommandBuffer bound_cb, dyn_cb; st_dyn dyn; uint32_t dirty;
    VkPipeline kp; VkCommandBuffer kp_cb; uint32_t kp_gen;   // [5.15ж 1.12] the pipeline of `key` (this recording, this vkn_pso_gen): no table lookup while the key stays
    // PIPECHECK
    _Atomic uint64_t draws, binds, passes, keys, raw_changes, prog_other, no_pipe;
    _Atomic uint64_t kp_hits;   // [5.15ж] draws whose pipeline came from kp (no vkn_pso lookup)
    _Atomic uint64_t cb_gen;
    // the old path's side (translator thread only)
    uint64_t o_pipe, o_pass, o_layout, o_cbgen; int o_ok; _Atomic uint64_t o_binds;
} st_ctx;
static st_ctx g_ctx[CTX_N];

// ---- counters ----
static _Atomic uint64_t c_hooks[ETR_STH_N], c_shadow[ETR_STH_N], c_shadow_bad[ETR_STH_N], c_pc_cmp, c_pc_untagged, c_pc_lost, c_pc_bad, c_pc_field[16],
    c_old_only[4], c_sparse, c_tags, c_builds_draw, c_build_ns_draw;
static _Atomic uint32_t c_shadow_logged, c_pc_logged;

// ================================================================ the C twins
// fx: the effects of DM_VK_NATIVE=1 (NULL = shadow: the cache only)
typedef struct st_fx { int idx; etr_vkn_rec *rec; } st_fx;
static void dyn_set(int idx, uint32_t bit);
static st_fx *fx_of(uint8_t *c, st_fx *f) {
    f->idx = ctx_index_of(c); f->rec = NULL;
    if (etr_vkn_rec_cur) { f->rec = etr_vkn_rec_cur((void *)(uintptr_t)U64(0x6c8)); if (f->rec && etr_vkn_rec_ctx_index) f->idx = etr_vkn_rec_ctx_index(f->rec); }
    return f;
}
static const uint8_t k_src[8] = {2, 1, 9, 10, 5, 6, 7, 8}, k_eq[4] = {1, 3, 4, 5};

// RB_GL_State 0x32899d4 (c = ctx; the original gets ctx+0x110)
static void st_glstate_impl(uint8_t *c, uint64_t w, uint64_t d, const st_fx *fx) {
    if ((d & 0xc0000) || (d & 0x3f)) {
        if (d & 0xc0000) U32(0x144) = k_eq[(w >> 18) & 3];                  // BlendEquation
        if (d & 7) U32(0x148) = k_src[w & 7];
        if (d & 0x38) U32(0x14c) = (uint32_t)((w >> 3) & 7) + 1;             // (BlendFunc when d & 0x3f)
        U8(0x150) = (w & 0xc003f) != 0;                                      // blend enable (per target: NVN only), BindColorState
    }
    if (d & 0x780) for (int i = 0; i < 4; i++) U8(0x151 + i) = (uint8_t)!((w >> (7 + i)) & 1);   // channel mask: 1 = write
    // depth-stencil group (d & 0x0008fff000006040) and polygon group (d & 0x0004000000019800): NVN objects only
    if (d & 0xff00000) { U32(0x188) = (uint32_t)(w >> 20) & 0xff; if (fx) { etr_vkn_state_stencil(fx->idx, 2, 3, U32(0x188)); } }
    if (d & 0xff0000000) { U32(0x18c) = (uint32_t)(w >> 28) & 0xff; if (fx) { etr_vkn_state_stencil(fx->idx, 0, 3, U32(0x18c)); etr_vkn_state_stencil(fx->idx, 1, 3, U32(0x18c)); } }
    U64(0x128) = w;
}
void etr_vkn_state_c_glstate(uint8_t *c, uint64_t w, uint64_t d) { st_glstate_impl(c, w, d, NULL); }

// W_PolyOfs 0x3289eb8(ctx, solid, factor, units)
static void st_polyofs_impl(uint8_t *c, uint32_t solid_arg, float factor, float units, const st_fx *fx) {
    const uint32_t z = units == 0.0f && factor == 0.0f;
    const uint32_t solid = (z | solid_arg) & 1;
    uint64_t w = U64(0x128);
    int upd = 0;
    if ((uint32_t)!((w >> 11) & 1) != solid) { w = solid ? w & ~0x800ull : w | 0x800ull; U64(0x128) = w; upd = 1; }   // PolygonMode(solid ? FILL : LINE)
    else if ((z ^ (uint32_t)((w >> 12) & 1)) != 1) upd = 1;                                                           // bit 12 disagrees with the values
    if (upd) { w = z ? w & ~0x1000ull : w | 0x1000ull; U64(0x128) = w; }   // PolygonOffsetEnables(z ? 0 : solid ? 4 : 2), BindPolygonState
    if (F32(0x2e0) != units || F32(0x2e4) != factor) {
        F32(0x2e0) = units; F32(0x2e4) = factor;
        if (fx) etr_vkn_state_depth_bias(fx->idx, factor, units, 0.0f);   // SetPolygonOffsetClamp(factor, units, 0)
    }
}
void etr_vkn_state_c_polyofs(uint8_t *c, uint32_t solid, float factor, float units) { st_polyofs_impl(c, solid, factor, units, NULL); }

// W_SetRT 0x3288d9c(ctx, rtDesc, level, layer). 1 = early exit (same description), -1 = sparse targets (the original stops the game).
static int st_setrt_impl(uint8_t *c, uint64_t self, const uint8_t *rt, int level, int layer, const st_fx *fx) {
    if (U64(0x988) == (uint64_t)(uintptr_t)rt && I32(0x990) == level && I32(0x994) == layer) return 1;
    const int view = (level | layer) != 0;
    int n = 0; I32(0x140) = 0;
    for (int i = 0; i < 8; i++) {
        if (RU64(rt, 0x10 + 8 * i)) {
            if (n != i) {   // "Sparse targets not supported"
                atomic_fetch_add(&c_sparse, 1);
                if (fx) { if (g_efnp[ETR_STF_FATAL]) ((fn_fatal)g_efnp[ETR_STF_FATAL])((const char *)(g_base + S_SPARSE)); }
                return -1;
            }
            if (view) {
                const uint32_t v = 0x218 + 0x10 * (uint32_t)i;
                ((fn_view_def)SLOT(S_VIEW_DEFAULTS))(c + v); ((fn_view_lv)SLOT(S_VIEW_LEVELS))(c + v, level, 1);
                U64(0x1d8 + 8 * i) = self + v;
            } else U64(0x1d8 + 8 * i) = 0;
            U64(0x198 + 8 * i) = RU64(rt, 0x80 + 8 * i);
            I32(0x140) = n = i + 1;
        } else { U64(0x198 + 8 * i) = 0; U64(0x1d8 + 8 * i) = 0; }
    }
    if (RU64(rt, 0x70)) {
        U64(0x298) = RU64(rt, 0xc0);
        if (level) { ((fn_view_def)SLOT(S_VIEW_DEFAULTS))(c + 0x2a8); ((fn_view_lv)SLOT(S_VIEW_LEVELS))(c + 0x2a8, level, 1); U64(0x2a0) = self + 0x2a8; }
        else U64(0x2a0) = 0;
    } else { U64(0x2a0) = 0; U64(0x298) = 0; }
    // SetTiledCacheAction / W_TiledCache (cvar G_76a13d8): no Vulkan equivalent. SetRenderTargets stays the engine's call, through the
    // game's NVN table as the original makes it: at =1 package 2.4's native entry takes the targets (it ends an open pass, the next
    // draw begins the new one lazily).
    if (fx) ((fn_set_rt)SLOT(S_SET_RT))((void *)(uintptr_t)U64(0x6c8), I32(0x140), (const void *)(uintptr_t)(self + 0x198), (const void *)(uintptr_t)(self + 0x1d8),
                                         (const void *)(uintptr_t)U64(0x298), (const void *)(uintptr_t)U64(0x2a0));
    U64(0x988) = (uint64_t)(uintptr_t)rt; I32(0x990) = level; I32(0x994) = layer;
    int32_t w = RI32(rt, 8); if (w == -1) w = RI32(rt, 0);
    I32(0x2d8) = w >> level;
    int32_t h = RI32(rt, 0xc); if (h == -1) h = RI32(rt, 4);
    I32(0x2dc) = h >> level;
    U8(0x980) = RU64(rt, 0x10) != 0; U8(0x981) = RU64(rt, 0x70) != 0;
    // the blend / colour / channel mask of the word again on every target: NVN only
    return 0;
}
int etr_vkn_state_c_setrt(uint8_t *c, uint64_t self, const uint8_t *rt, int level, int layer) { return st_setrt_impl(c, self, rt, level, layer, NULL); }

// the scissor of W_Viewport: (x, y, w, h) clamped into the target (ctx+0x2d8 / 0x2dc), negatives 0
static void st_scissor(uint8_t *c, int x, int y, int w, int h, const st_fx *fx) {
    const int W = I32(0x2d8), H = I32(0x2dc);
    const int sx = x < 0 ? 0 : W > x ? x : W - 1, sy = y < 0 ? 0 : H > y ? y : H - 1;
    const int sw = w < 0 ? 0 : (W - sx) < w ? W - sx : w, sh = h < 0 ? 0 : (H - sy) < h ? H - sy : h;
    I32(0x2c8) = sx; I32(0x2cc) = sy; I32(0x2d0) = sw; I32(0x2d4) = sh;
    if (fx) { etr_vkn_state_scissor(fx->idx, sx, sy, sw, sh); if (fx->rec && etr_vkn_rec_scissor) etr_vkn_rec_scissor(fx->rec, sx, sy, sw, sh); }   // (SetScissor)
}
// the view constants + the full-screen draw + the counter of W_Viewport / W_Viewport2 (DM_VK_NATIVE=1 only)
static void st_view_tail(uint8_t *c, const void *geo, const uint8_t *prog, uint64_t word, int w, int h) {
    void *vc = (void *)(uintptr_t)U64(0x100);
    ((fn_view_size)g_efnp[ETR_STF_VIEW_SIZE])(vc, w, h, w, h);
    ((fn_view_parms)g_efnp[ETR_STF_VIEW_PARMS])(vc, (void *)(prog + 0x60), (void *)(prog + 0x60));
    if (RI32(prog, 0x3d0) >= 1) {
        const uint32_t r = ((fn_view_ubo)g_efnp[ETR_STF_VIEW_UBO])(c, RU64(prog, 0x2a38), (void *)(uintptr_t)U64(0x100));
        if (r) { const uint64_t a = (uint64_t)r << 8; U64(0x420) = 0x10000; U64(0x418) = a; U64(0x4f8) = a; U64(0x500) = 0x10000; U64(0x5d8) = a; U64(0x5e0) = 0x10000; }
    }
    uint64_t push[2] = {0, 0};
    if (RI32(geo, 0xc4) >= 1) ((fn_draw_a)g_efnp[ETR_STF_DRAW_A])(c + 0x110, prog, geo, word, push);
}
static void st_view_count(uint8_t *c) {
    uint8_t *p = (uint8_t *)(uintptr_t)U64(0x100) + 0xb410;
    uint32_t v = *(uint32_t *)p;
    if (v) { v--; *(uint32_t *)p = v; *(uint32_t *)(p + 0xc) |= 1u << v; }
}
// W_Viewport 0x3287478(ctx, geo, prog, x, y, w, h, word, band)
static void st_viewport_impl(uint8_t *c, const void *geo, const uint8_t *prog, int x, int y, int w, int h, uint64_t word, int band, const st_fx *fx) {
    I32(0x2b8) = x; I32(0x2bc) = y; I32(0x2c0) = w; I32(0x2c4) = h;
    if (fx) etr_vkn_state_viewport(fx->idx, (float)x, (float)y, (float)w, (float)h);
    if (!band) st_scissor(c, x, y, w, h, fx);
    else st_scissor(c, x, y + (h - band) / 2, w, band, fx);   // a band of `band` rows in the middle (asr of the sum rounded toward 0)
    if (fx) st_view_tail(c, geo, prog, word, w, h);
    if (band) st_scissor(c, x, y, w, h, fx);
    if (fx) st_view_count(c);
}
void etr_vkn_state_c_viewport(uint8_t *c, int x, int y, int w, int h, int band) { st_viewport_impl(c, NULL, NULL, x, y, w, h, 0, band, NULL); }
// W_Viewport2 0x3287758(ctx, geo, prog, w, h, word)
static void st_viewport2_impl(uint8_t *c, const void *geo, const uint8_t *prog, int w, int h, uint64_t word, const st_fx *fx) {
    U64(0x2b8) = 0; I32(0x2c0) = w; I32(0x2c4) = h;
    if (fx) { etr_vkn_state_viewport(fx->idx, 0.0f, 0.0f, (float)w, (float)h); st_view_tail(c, geo, prog, word, w, h); st_view_count(c); }
}
void etr_vkn_state_c_viewport2(uint8_t *c, int w, int h) { st_viewport2_impl(c, NULL, NULL, w, h, 0, NULL); }

// W_VtxLayout 0x328a7fc(state = ctx+0x110, P, prog, word)
static void st_vtxlayout_impl(uint8_t *c, const uint8_t *P, const uint8_t *prog, uint64_t word, const st_fx *fx, st_ctx *sc) {
    const uint64_t d = U64(0x128) ^ word;
    if (d) st_glstate_impl(c, word, d, fx);
    U8(0x17d) = (prog[0x2c08] >> 1) & 1;
    if (U64(0x130) != (uint64_t)(uintptr_t)prog) {
        if (RU64(prog, 0x38) != U64(0x138)) {   // BindProgram(prog + 0x2b88, all graphics stages)
            if (fx) etr_vkn_state_set_program(fx->idx, prog + 0x2b88);
            U64(0x138) = RU64(prog, 0x38);
        }
        U64(0x130) = (uint64_t)(uintptr_t)prog;
    }
    const fn_getstride gs = (fn_getstride)SLOT(S_VS_GETSTRIDE);
    const int32_t extra_ix = I32(0x6bc), n = RI32(P, 0xa4), extra = extra_ix != -1, total = n + extra;
    int changed = 0;
    if (I32(0x378) != total) { I32(0x378) = total; changed = 1; }
    for (int i = 0; i < n; i++)
        if (gs(c + 0x330 + 8 * i) != (int64_t)(int32_t)gs(P + 0xc8 + 8 * i)) { memcpy(c + 0x330 + 8 * i, P + 0xc8 + 8 * i, 8); changed = 1; }
    if (!changed && extra) changed = gs(c + 0x330 + 8 * n) != 1;
    const int attr = I32(0x410) == -1 || I32(0x410) != RI32(P, 0x108);
    if (changed) ((fn_setstride)SLOT(S_VS_SETSTRIDE))(c + 0x330 + 8 * n, 1);   // BindVertexStreamState(n, P+0xc8), (n + extra, cache)
    if (attr) {
        const int32_t na = RI32(P, 0xa0);
        I32(0x328) = na + extra;
        const uint8_t *tab = (const uint8_t *)(uintptr_t)*(const uint64_t *)(g_base + G_ATTR_TABLE) + (int64_t)RI32(P, 0x108) * 0x44;
        I32(0x410) = RI32(P, 0x108);
        if (na > 0) memcpy(c + 0x2e8, tab, (size_t)na * 4);
        int bound = na;
        if (extra) {
            ((fn_va_fmt)SLOT(S_VA_FORMAT))(c + 0x320, 3, 0); ((fn_va_stream)SLOT(S_VA_STREAM))(c + 0x320, n);
            for (int j = na; j <= 13; j++) ((fn_va_def)SLOT(S_VA_DEFAULTS))(c + 0x2e8 + 4 * j);
            bound = na > 15 ? na : 15;
        }
        if (sc) { sc->ov_n = extra ? bound : -1; sc->ov_328 = I32(0x328); sc->ov_410 = I32(0x410); }   // BindVertexAttribState(bound, ...)
    }
}
void etr_vkn_state_c_vtxlayout(uint8_t *c, const uint8_t *P, const uint8_t *prog, uint64_t word) { st_vtxlayout_impl(c, P, prog, word, NULL, NULL); }

// ================================================================ the shadow check (PIPECHECK=2, DM_VK_NATIVE=2)
int etr_vkn_state_cache_diff(const uint8_t *a, const uint8_t *b, int viewport, uint32_t *first) {
    int n = 0; if (first) *first = 0;
    const uint32_t lo = viewport ? 0x2b8 : 0x110, hi = viewport ? 0x2d8 : 0x6c0;
    for (uint32_t o = lo; o < hi; o++) {
        if (o >= 0x158 && o < 0x17d) continue;   // the NVN state objects of the word
        if (a[o] != b[o]) { if (!n && first) *first = o; n++; }
    }
    for (uint32_t o = 0x980; !viewport && o < 0x998; o++) if (a[o] != b[o]) { if (!n && first) *first = o; n++; }
    return n;
}
enum { CTX_BYTES = 0x998 };
static __thread uint8_t t_sh[CTX_BYTES] __attribute__((aligned(16))); static __thread int t_depth;
static int shadow_pre(const uint8_t *c) {
    if (g_pc < 2 || g_native || t_depth++) return 0;
    memcpy(t_sh, c, CTX_BYTES);
    return 1;
}
static void shadow_post(int k, int on, const uint8_t *c) {
    if (!on) { if (g_pc >= 2 && !g_native) t_depth--; return; }
    t_depth--;
    atomic_fetch_add_explicit(&c_shadow[k], 1, RLX);
    uint32_t first = 0;
    const int n = etr_vkn_state_cache_diff(t_sh, c, k == ETR_STH_VIEWPORT || k == ETR_STH_VIEWPORT2, &first);
    if (!n) return;
    atomic_fetch_add_explicit(&c_shadow_bad[k], 1, RLX);
    if (atomic_fetch_add(&c_shadow_logged, 1) < 12) {
        const uint32_t o = first & ~7u;
        uint64_t ours, real; memcpy(&ours, t_sh + o, 8); memcpy(&real, c + o, 8);
        LOG(RED "[vkn] state: %s's C twin differs from the original in %d cache bytes, the first at ctx+%#x (8 bytes at +%#x: ours %#llx, the original's %#llx)",
            k_hname[k], n, first, o, (unsigned long long)ours, (unsigned long long)real);
    }
}

// ================================================================ the hooks
typedef void (*o_glstate)(void *, uint64_t, uint64_t); typedef void (*o_setrt)(void *, const void *, int, int); typedef void (*o_polyofs)(void *, uint32_t, float, float);
typedef void (*o_viewport)(void *, const void *, const void *, int, int, int, int, uint64_t, int); typedef void (*o_viewport2)(void *, const void *, const void *, int, int, uint64_t);
typedef void (*o_vtxlayout)(void *, const void *, const void *, uint64_t);
static void h_glstate(uint8_t *st, uint64_t word, uint64_t diff) {
    uint8_t *c = st - 0x110; atomic_fetch_add_explicit(&c_hooks[ETR_STH_GLSTATE], 1, RLX);
    if (g_native) { st_fx f; st_glstate_impl(c, word, diff, fx_of(c, &f)); return; }
    const int s = shadow_pre(c);
    ((o_glstate)g_orig[ETR_STH_GLSTATE])(st, word, diff);
    if (s) st_glstate_impl(t_sh, word, diff, NULL);
    shadow_post(ETR_STH_GLSTATE, s, c);
}
static void h_setrt(uint8_t *c, const uint8_t *rt, int level, int layer) {
    atomic_fetch_add_explicit(&c_hooks[ETR_STH_SETRT], 1, RLX);
    if (g_native) { st_fx f; st_setrt_impl(c, (uint64_t)(uintptr_t)c, rt, level, layer, fx_of(c, &f)); return; }
    const int s = shadow_pre(c);
    ((o_setrt)g_orig[ETR_STH_SETRT])(c, rt, level, layer);
    if (s) st_setrt_impl(t_sh, (uint64_t)(uintptr_t)c, rt, level, layer, NULL);
    shadow_post(ETR_STH_SETRT, s, c);
}
static void h_polyofs(uint8_t *c, uint32_t solid, float factor, float units) {
    atomic_fetch_add_explicit(&c_hooks[ETR_STH_POLYOFS], 1, RLX);
    if (g_native) { st_fx f; st_polyofs_impl(c, solid, factor, units, fx_of(c, &f)); return; }
    const int s = shadow_pre(c);
    ((o_polyofs)g_orig[ETR_STH_POLYOFS])(c, solid, factor, units);
    if (s) st_polyofs_impl(t_sh, solid, factor, units, NULL);
    shadow_post(ETR_STH_POLYOFS, s, c);
}
static void h_viewport(uint8_t *c, const void *geo, const uint8_t *prog, int x, int y, int w, int h, uint64_t word, int band) {
    atomic_fetch_add_explicit(&c_hooks[ETR_STH_VIEWPORT], 1, RLX);
    if (g_native) { st_fx f; st_viewport_impl(c, geo, prog, x, y, w, h, word, band, fx_of(c, &f)); return; }
    const int s = shadow_pre(c);
    ((o_viewport)g_orig[ETR_STH_VIEWPORT])(c, geo, prog, x, y, w, h, word, band);
    if (s) st_viewport_impl(t_sh, geo, prog, x, y, w, h, word, band, NULL);
    shadow_post(ETR_STH_VIEWPORT, s, c);
}
static void h_viewport2(uint8_t *c, const void *geo, const uint8_t *prog, int w, int h, uint64_t word) {
    atomic_fetch_add_explicit(&c_hooks[ETR_STH_VIEWPORT2], 1, RLX);
    if (g_native) { st_fx f; st_viewport2_impl(c, geo, prog, w, h, word, fx_of(c, &f)); return; }
    const int s = shadow_pre(c);
    ((o_viewport2)g_orig[ETR_STH_VIEWPORT2])(c, geo, prog, w, h, word);
    if (s) st_viewport2_impl(t_sh, geo, prog, w, h, word, NULL);
    shadow_post(ETR_STH_VIEWPORT2, s, c);
}
int etr_vkn_lshd_cap_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) __attribute__((weak));   // [2.4 28.11] the game's shading loop under its verify
static void h_vtxlayout(uint8_t *st, const uint8_t *P, const uint8_t *prog, uint64_t word) {
    if (etr_vkn_lshd_cap_prog && etr_vkn_lshd_cap_prog(st, P, prog, word)) return;   // (journalled and swallowed there)
    uint8_t *c = st - 0x110; atomic_fetch_add_explicit(&c_hooks[ETR_STH_VTXLAYOUT], 1, RLX);
    const int idx = ctx_index_of(c); st_ctx *sc = idx >= 0 ? &g_ctx[idx] : NULL;
    if (g_native) { st_fx f; st_vtxlayout_impl(c, P, prog, word, fx_of(c, &f), sc); return; }
    // the bound attribute count of the extra-stream path (the draw note reads it): decided from the state before the original
    const int32_t extra = I32(0x6bc) != -1, attr = I32(0x410) == -1 || I32(0x410) != RI32(P, 0x108), na = RI32(P, 0xa0);
    const int s = shadow_pre(c);
    ((o_vtxlayout)g_orig[ETR_STH_VTXLAYOUT])(st, P, prog, word);
    if (sc && attr) { sc->ov_n = extra ? (na > 15 ? na : 15) : -1; sc->ov_328 = I32(0x328); sc->ov_410 = I32(0x410); }
    if (s) st_vtxlayout_impl(t_sh, P, prog, word, NULL, NULL);
    shadow_post(ETR_STH_VTXLAYOUT, s, c);
}
static void *const k_hook[ETR_STH_N] = {(void *)h_glstate, (void *)h_setrt, (void *)h_polyofs, (void *)h_viewport, (void *)h_viewport2, (void *)h_vtxlayout};
void *etr_vkn_state_hook(int k) { return k >= 0 && k < ETR_STH_N ? k_hook[k] : NULL; }
void etr_vkn_state_set_original(int k, void *fn) { if (k >= 0 && k < ETR_STH_N) g_orig[k] = fn; }
void etr_vkn_state_set_engine_fn(int k, void *fn) { if (k >= 0 && k < ETR_STF_N) g_efnp[k] = fn; }

// ================================================================ the pipeline of a draw
static int raw_read(st_ctx *s, const uint8_t *c, uint32_t prim, uint64_t restart, st_raw *r) {
    memset(r, 0, sizeof *r);
    r->word = U64(0x128);
    r->prog = (uint64_t)(uintptr_t)s->prog;
    r->nrt = U32(0x140) > 8 ? 8 : U32(0x140);
    for (uint32_t i = 0; i < r->nrt; i++) r->rt[i] = U64(0x198 + 8 * i);
    r->depth = U64(0x298);
    int32_t na = s->ov_n >= 0 && I32(0x328) == s->ov_328 && I32(0x410) == s->ov_410 ? s->ov_n : I32(0x328);
    r->nattr = na < 0 ? 0 : na > 16 ? 16 : (uint32_t)na;
    memcpy(r->attr, c + 0x2e8, 4 * r->nattr);
    const int32_t ns = I32(0x378);
    r->nstream = ns < 0 ? 0 : ns > 9 ? 9 : (uint32_t)ns;   // (streams 0x330..0x377: 9 at most; 0x380.. are the buffers)
    memcpy(r->stream, c + 0x330, 8 * r->nstream);
    r->prim = prim; r->restart = restart;
    return 0;
}
static void key_of(const st_raw *r, vkn_pso_key *k, uint16_t pass) {
    memset(k, 0, sizeof *k);
    k->nrt = (uint8_t)r->nrt;
    for (uint32_t i = 0; i < r->nrt; i++) k->fmt[i] = r->rt[i] ? (uint16_t)((const tex_t *)(uintptr_t)r->rt[i])->d.format : 0;
    k->depth_fmt = r->depth ? (uint16_t)((const tex_t *)(uintptr_t)r->depth)->d.format : 0;
    k->word = vkn_pso_key_word(r->word, r->nrt, vkn_pso_depth_aspects(k->depth_fmt));
    k->prog = r->prog; k->prim = (uint8_t)r->prim; k->restart = (uint8_t)r->restart; k->pass = pass; k->variant = (uint8_t)r->variant; k->ceil = (uint8_t)(r->variant >> 8);
    // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: a draw of a pre-pass pass whose colour slot 0 is the id target (the engine set no colour target there):
    // one R32UI target, no blending; the "в" writer (its kind in the low nibble) writes it, any other draw leaves it (every channel masked)
    if (k->variant & ETR_VISBUF_VARIANT) {
        k->nrt = 1; memset(k->fmt, 0, sizeof k->fmt); k->fmt[0] = ETR_VISBUF_NVN_FMT;
        k->word = vkn_pso_key_word(r->word, 0, vkn_pso_depth_aspects(k->depth_fmt));
        if (!(k->variant & 0x0f) || (k->variant & ETR_VISBUF_NOID)) k->word |= 0x780;   // [5.20 V0b] (a writer without the id: DM_VK_NATIVE_VISBUF=4 / 5)
    }
    vkn_pso_vtx v; memset(&v, 0, sizeof v);
    v.nattr = (uint8_t)r->nattr; v.nstream = (uint8_t)r->nstream;
    for (uint32_t i = 0; i < r->nattr; i++) { va_st a; memcpy(&a, &r->attr[i], 4); v.a[i].fmt = (uint16_t)a.fmt; v.a[i].stream = (uint8_t)a.stream; v.a[i].offset = a.offset; }
    for (uint32_t i = 0; i < r->nstream; i++) { vs_st s; memcpy(&s, &r->stream[i], 8); v.s[i].stride = s.stride; v.s[i].divisor = s.divisor; }
    k->vtx = r->nattr || r->nstream ? vkn_pso_vtx_id(&v) : 0;
}
// One draw of context idx (both modes): the raw inputs, the key on a change, the counters. 1 = the key differs from the last one
// bound in this command buffer (a bind).
// [5.15ж 1.12] the census counters of a context: one recording thread writes them - a plain load + store (was an atomic add each, 4-6 a draw)
#define SADD(x, v) atomic_store_explicit(&(x), atomic_load_explicit(&(x), RLX) + (v), RLX)
static int st_draw_key(int idx, const uint8_t *c, uint64_t cb, uint32_t prim, uint64_t restart, uint16_t pass, uint64_t prog_id, uint32_t variant) {
    st_ctx *s = &g_ctx[idx];
    st_raw r; raw_read(s, c, prim, restart, &r);
    if (prog_id) r.prog = prog_id;   // [2.3] the draw's program object (hle_etr_vkn_draw.c)
    r.variant = variant;             // [хвосты 26.11] the "в" writer variant: its own key; [5.1] bits 8..15 = the ceil bits
    SADD(s->draws, 1);
    if (s->prog && U64(0x130) && (uint64_t)(uintptr_t)s->prog != U64(0x130) + 0x2b88) SADD(s->prog_other, 1);
    if (!s->raw_ok || memcmp(&r, &s->raw, sizeof r)) {
        SADD(s->raw_changes, 1);
        s->raw = r; s->raw_ok = 1;
        key_of(&r, &s->key, pass); s->kp = VK_NULL_HANDLE;   // [5.15ж] (a new key: its pipeline looked up again)
        if (vkn_pso_touch(&s->key) == 1) SADD(s->keys, 1);
    }
    uint64_t rtid[13] = {U64(0x988), U64(0x990), (uint64_t)atomic_load_explicit(&s->cb_gen, RLX), r.nrt, r.depth};   // the pass: description, level / layer, recording, targets
    memcpy(rtid + 5, r.rt, sizeof r.rt);
    if (!s->rt_ok || memcmp(rtid, s->rtid, sizeof rtid) || s->cb != cb) { memcpy(s->rtid, rtid, sizeof rtid); s->rt_ok = 1; SADD(s->passes, 1); }
    int bind = 0;
    if (s->cb != cb || !s->bound_ok || memcmp(&s->key, &s->bound_key, sizeof s->key)) { s->bound_key = s->key; s->bound_ok = 1; bind = 1; SADD(s->binds, 1); }
    s->cb = cb;
    return bind;
}

// ---- PIPECHECK=2: the record of a draw for the old path's comparer ----
enum { RING_BITS = 15, RING = 1 << RING_BITS };
typedef struct pc_rec {
    _Atomic uint64_t tag;
    uint64_t word, cbgen, pkey[6]; uint8_t npk, ctx, bind, prim;
    uint32_t nrt, nattr, nstream; uint16_t fmt[8], dfmt;
    uint32_t attr[16]; uint64_t stream[9];
    float units, factor;
} pc_rec;
static pc_rec *g_ring; static _Atomic uint64_t g_tag_seq;
static void pc_record(int idx, const uint8_t *c, uint64_t cb, int bind) {
    st_ctx *s = &g_ctx[idx];
    if (s->prog != s->pk_prog || !s->npk) {   // the program's keys once per program change (and until its modules are known)
        s->pk_prog = s->prog; s->npk = 0; memset(s->pk, 0, sizeof s->pk);
        if (s->prog && etr_vkn_create_program_info) { const int n = etr_vkn_create_program_info(s->prog, s->pk, NULL, NULL); if (n > 0) s->npk = (uint8_t)n; else if (n == -2) s->npk = 6; }
    }
    const uint64_t tag = atomic_fetch_add_explicit(&g_tag_seq, 1, RLX) + 1;
    pc_rec *r = &g_ring[tag & (RING - 1)];
    atomic_store_explicit(&r->tag, 0, RLX); atomic_thread_fence(memory_order_release);
    r->word = s->raw.word; r->cbgen = atomic_load_explicit(&s->cb_gen, RLX); r->ctx = (uint8_t)idx; r->bind = (uint8_t)bind; r->prim = (uint8_t)s->raw.prim;
    r->nrt = s->raw.nrt; for (int i = 0; i < 8; i++) r->fmt[i] = s->key.fmt[i];
    r->dfmt = s->key.depth_fmt; r->nattr = s->raw.nattr; r->nstream = s->raw.nstream;
    memcpy(r->attr, s->raw.attr, sizeof r->attr); memcpy(r->stream, s->raw.stream, sizeof r->stream);
    r->units = F32(0x2e0); r->factor = F32(0x2e4);
    r->npk = s->npk; memcpy(r->pkey, s->pk, sizeof r->pkey);
    atomic_store_explicit(&r->tag, tag, memory_order_release);
    if (nvn_hle_pipecheck_tag) { nvn_hle_pipecheck_tag((void *)(uintptr_t)cb, tag); atomic_fetch_add_explicit(&c_tags, 1, RLX); }
}
enum { PF_BLEND_EN, PF_BLEND, PF_MASK, PF_DEPTH, PF_STENCIL, PF_RASTER, PF_OFFSET, PF_STENCIL_DYN, PF_NRT, PF_FMT, PF_PROG, PF_PRIM, PF_ATTR, PF_STRIDE, PF_A2C, PF_BIAS, PF_N };
static const char *const k_pf[PF_N] = {"blend on", "blend factors", "write mask", "depth", "stencil", "raster", "offset enables", "stencil dyn", "targets",
                                       "formats", "program", "primitive", "attributes", "strides", "a2c", "bias values"};
static int cmp_u64(const void *a, const void *b) { const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void pc_old(const xbg_pipecheck_old *o) {   // the translator thread
    if (!o->tag) { atomic_fetch_add_explicit(&c_pc_untagged, 1, RLX); return; }
    pc_rec r; pc_rec *src = &g_ring[o->tag & (RING - 1)];
    if (atomic_load_explicit(&src->tag, memory_order_acquire) != o->tag) { atomic_fetch_add_explicit(&c_pc_lost, 1, RLX); return; }
    memcpy((uint8_t *)&r + sizeof r.tag, (const uint8_t *)src + sizeof r.tag, sizeof r - sizeof r.tag);
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&src->tag, RLX) != o->tag) { atomic_fetch_add_explicit(&c_pc_lost, 1, RLX); return; }
    atomic_fetch_add_explicit(&c_pc_cmp, 1, RLX);
    vkn_pso_nvn n; vkn_pso_decode(r.word, &n);
    uint32_t bad = 0;
    const int nrt = o->rt_n < 0 ? 0 : o->rt_n > 8 ? 8 : o->rt_n;
    for (int i = 0; i < nrt && i < (int)r.nrt; i++) {
        blend_st b; memcpy(&b, &o->blend[i], 8);
        if (((o->blend_en >> i) & 1) != n.blend_en) bad |= 1u << PF_BLEND_EN;
        if (b.src_rgb != n.blend_src || b.src_a != n.blend_src || b.dst_rgb != n.blend_dst || b.dst_a != n.blend_dst || b.eq_rgb != n.blend_eq || b.eq_a != n.blend_eq) bad |= 1u << PF_BLEND;
        const uint32_t m = (o->mask >> (4 * i)) & 15, mw = (uint32_t)n.write[0] | n.write[1] << 1 | n.write[2] << 2 | n.write[3] << 3;
        if (m != mw) bad |= 1u << PF_MASK;
    }
    ds_st ds; memcpy(&ds, &o->ds, 8); poly_st po; memcpy(&po, &o->poly, 4);
    if (ds.dt != n.depth_test || ds.dw != n.depth_write || ds.df != n.depth_func) bad |= 1u << PF_DEPTH;
    if (ds.st != n.stencil_test || (n.stencil_test && (ds.sf_f != n.stencil_func || ds.sf_b != n.stencil_func || ds.fail_f != n.sfail || ds.zfail_f != n.szfail ||
                                                      ds.zpass_f != n.szpass || ds.fail_b != n.sfail || ds.zfail_b != n.szfail || ds.zpass_b != n.szpass))) bad |= 1u << PF_STENCIL;
    if (po.cull != n.cull || po.front != n.front || po.mode != n.poly_mode) bad |= 1u << PF_RASTER;
    if (po.offset_en != vkn_pso_offset_enables(r.word, r.units, r.factor)) bad |= 1u << PF_OFFSET;
    if (n.stencil_test && ((o->stencil_ref & 0xff) != n.stencil_ref || (o->stencil_cmp & 0xff) != n.stencil_mask || (o->stencil_wr & 0xff) != n.stencil_mask)) bad |= 1u << PF_STENCIL_DYN;
    if ((uint32_t)nrt != r.nrt) bad |= 1u << PF_NRT;
    for (int i = 0; i < nrt && i < (int)r.nrt; i++) if (o->rt_fmt[i] != r.fmt[i]) bad |= 1u << PF_FMT;
    if (o->depth_fmt != r.dfmt) bad |= 1u << PF_FMT;
    { uint64_t a[6] = {0}, b[6] = {0}; int na = 0, nb = 0;
      for (int i = 0; i < 5; i++) if (o->key[i]) a[na++] = o->key[i];
      for (int i = 0; i < r.npk && i < 6; i++) if (r.pkey[i]) b[nb++] = r.pkey[i];
      qsort(a, (size_t)na, 8, cmp_u64); qsort(b, (size_t)nb, 8, cmp_u64);
      if (r.npk && (na != nb || memcmp(a, b, 8 * (size_t)na))) bad |= 1u << PF_PROG; }
    if ((uint32_t)o->prim != r.prim) bad |= 1u << PF_PRIM;
    for (int i = 0; i < 16; i++) if (o->attrib[i] != (i < (int)r.nattr ? r.attr[i] : 0u)) bad |= 1u << PF_ATTR;
    for (uint32_t i = 0; i < r.nstream; i++) { vs_st s; memcpy(&s, &r.stream[i], 8); if (o->stride[i] != s.stride || o->divisor[i] != s.divisor) bad |= 1u << PF_STRIDE; }
    if (o->a2c) bad |= 1u << PF_A2C;   // (info: Switch draws 1 sample, the word's bit 17 is not applied)
    if (o->bias[0] != r.factor || o->bias[1] != r.units) bad |= 1u << PF_BIAS;   // (info: direct SetPolygonOffsetClamp calls set it too)
    for (int f = 0; f < PF_N; f++) if (bad >> f & 1) atomic_fetch_add_explicit(&c_pc_field[f], 1, RLX);
    if (bad & ~(1u << PF_BIAS | 1u << PF_A2C)) {
        atomic_fetch_add_explicit(&c_pc_bad, 1, RLX);
        if (atomic_fetch_add(&c_pc_logged, 1) < 12) {
            char b[256]; int bo = 0;
            for (int f = 0; f < PF_N; f++) if (bad >> f & 1) bo += snprintf(b + bo, sizeof b - (size_t)bo, "%s%s", bo ? ", " : "", k_pf[f]);
            LOG(RED "[vkn] pipecheck: %s draw (tag %llu): our description differs from the old path's in %s; word %#llx; old: ds %#llx poly %#x blend0 %#llx en %#x mask %#x rt %d fmt0 %#x depth %#x prim %d; ours: rt %u fmt0 %#x depth %#x prim %u",
                k_ctx_name[r.ctx % ETR_CTX_GAME], (unsigned long long)o->tag, b, (unsigned long long)r.word, (unsigned long long)o->ds, o->poly, (unsigned long long)o->blend[0], o->blend_en, o->mask,
                o->rt_n, o->rt_fmt[0], o->depth_fmt, o->prim, r.nrt, r.fmt[0], r.dfmt, r.prim);
        }
    }
    // the old path's pipeline changes in this context (per command buffer of the context, as ours), and the cause when our key stayed
    st_ctx *s = &g_ctx[r.ctx % CTX_N];
    const uint64_t pipe = o->pipe_var ? o->pipe_var : o->pipe;
    if (!s->o_ok || s->o_cbgen != r.cbgen || s->o_pipe != pipe) {
        atomic_fetch_add_explicit(&s->o_binds, 1, RLX);
        if (s->o_ok && s->o_cbgen == r.cbgen && !r.bind)
            atomic_fetch_add_explicit(&c_old_only[o->pass != s->o_pass ? 0 : o->layout != s->o_layout ? 1 : o->pipe_var ? 2 : 3], 1, RLX);
    }
    s->o_ok = 1; s->o_cbgen = r.cbgen; s->o_pipe = pipe; s->o_pass = o->pass; s->o_layout = o->layout;
}

// ---- the router's notes (DM_VK_NATIVE=2) ----
typedef struct { uint32_t idx, prim; uint64_t cb; } note_arg;
static uint64_t draw_on_stack(void *p) {
    const note_arg *a = p;
    const uint8_t *c = (const uint8_t *)(uintptr_t)g_ctxp[a->idx];
    if (!c) return 0;
    const int bind = st_draw_key((int)a->idx, c, a->cb, a->prim, 0, 0, 0, 0);
    if (g_pc >= 2 && g_ring) pc_record((int)a->idx, c, a->cb, bind);
    return 0;
}
void etr_vkn_state_note(int what, uint32_t idx, uint64_t cb, uint64_t a1) {
    if (!g_on || idx >= CTX_N) return;
    if (!g_ctxp[idx] && g_base && idx < ETR_CTX_GAME) g_ctxp[idx] = __atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * idx), __ATOMIC_ACQUIRE);
    st_ctx *s = &g_ctx[idx];
    if (what == ETR_ST_NOTE_PROG) { s->prog = (const void *)(uintptr_t)a1; return; }
    if (what == ETR_ST_NOTE_BEGIN) { atomic_fetch_add_explicit(&s->cb_gen, 1, RLX); s->bound_ok = 0; s->rt_ok = 0; s->prog = NULL; return; }
    note_arg a = {idx, (uint32_t)a1, cb};
    etr_vkn_on_stack(draw_on_stack, &a);
}

// ================================================================ DM_VK_NATIVE=1
static PFN_vkCmdSetStencilCompareMask p_cmp; static PFN_vkCmdSetStencilWriteMask p_wr; static PFN_vkCmdSetStencilReference p_ref;
static PFN_vkCmdSetDepthBias p_bias; static PFN_vkCmdSetLineWidth p_lw;
static float bias_k(void) { const float k = vkn_drvw_bias(); if (k != 1.0f && vkn_drv_bias_note) vkn_drv_bias_note(); return k; }   // [4.3 27.11] x2 on PanVK / RADV
static void dyn_fns(void) {
    if (p_ref) return;
    const vkn_dev *d = vkn_device(); if (!d) return;
    p_cmp = (PFN_vkCmdSetStencilCompareMask)vkGetDeviceProcAddr(d->dev, "vkCmdSetStencilCompareMask");
    p_wr = (PFN_vkCmdSetStencilWriteMask)vkGetDeviceProcAddr(d->dev, "vkCmdSetStencilWriteMask");
    p_bias = (PFN_vkCmdSetDepthBias)vkGetDeviceProcAddr(d->dev, "vkCmdSetDepthBias");
    p_lw = (PFN_vkCmdSetLineWidth)vkGetDeviceProcAddr(d->dev, "vkCmdSetLineWidth");
    p_ref = (PFN_vkCmdSetStencilReference)vkGetDeviceProcAddr(d->dev, "vkCmdSetStencilReference");
}
void etr_vkn_state_test_dyn(void *ref, void *cmp, void *wr, void *bias, void *lw) {
    p_ref = (PFN_vkCmdSetStencilReference)ref; p_cmp = (PFN_vkCmdSetStencilCompareMask)cmp; p_wr = (PFN_vkCmdSetStencilWriteMask)wr;
    p_bias = (PFN_vkCmdSetDepthBias)bias; p_lw = (PFN_vkCmdSetLineWidth)lw;
}
static void dyn_init(st_dyn *d) { memset(d, 0, sizeof *d); d->dr[1] = 1.0f; d->lw = 1.0f; d->cmp[0] = d->cmp[1] = d->wr[0] = d->wr[1] = 0xff; }
static void dyn_set(int idx, uint32_t bit) { if (idx >= 0 && idx < CTX_N) g_ctx[idx].dirty |= bit; }
// [P3] chunk recorder `to` starts with `from`'s engine state (dynamic state, program, the pipeline inputs); its buffer binds everything again
void etr_vkn_state_fork(int from, int to) {
    if (from < 0 || from >= CTX_N || to < 0 || to >= CTX_N) return;
    st_ctx *s = &g_ctx[from], *d = &g_ctx[to];
    if (from != to) {
        d->raw = s->raw; d->raw_ok = s->raw_ok; d->key = s->key; d->kp = VK_NULL_HANDLE; d->prog = s->prog; d->pk_prog = s->pk_prog; memcpy(d->pk, s->pk, sizeof d->pk); d->npk = s->npk;
        d->ov_n = s->ov_n; d->ov_328 = s->ov_328; d->ov_410 = s->ov_410; d->dyn = s->dyn;
        memcpy(d->rtid, s->rtid, sizeof d->rtid);
    }
    d->bound = VK_NULL_HANDLE; d->bound_cb = VK_NULL_HANDLE; d->dyn_cb = VK_NULL_HANDLE; d->bound_ok = 0; d->rt_ok = 0; d->dirty = D_ALL; d->cb = 0;
    atomic_fetch_add_explicit(&d->cb_gen, 1, RLX);
}
void etr_vkn_state_viewport(int i, float x, float y, float w, float h) { if (i < 0 || i >= CTX_N) return; st_dyn *d = &g_ctx[i].dyn; d->vp[0] = x; d->vp[1] = y; d->vp[2] = w; d->vp[3] = h; d->ever |= D_VP; dyn_set(i, D_VP); }
void etr_vkn_state_scissor(int i, int x, int y, int w, int h) { if (i < 0 || i >= CTX_N) return; st_dyn *d = &g_ctx[i].dyn; d->sc[0] = x; d->sc[1] = y; d->sc[2] = w; d->sc[3] = h; d->ever |= D_SC; dyn_set(i, D_SC); }
const void *etr_vkn_state_program(int i) { return i >= 0 && i < CTX_N ? g_ctx[i].prog : NULL; }   // [2.3]
int etr_vkn_state_dyn_get(int i, float vp[4], int32_t sc[4]) {   // [2.3]
    if (i < 0 || i >= CTX_N) { memset(vp, 0, 16); memset(sc, 0, 16); return 0; }
    const st_dyn *d = &g_ctx[i].dyn; memcpy(vp, d->vp, 16); memcpy(sc, d->sc, 16);
    return (d->ever & D_VP ? 1 : 0) | (d->ever & D_SC ? 2 : 0);
}
void etr_vkn_state_depth_range(int i, float n, float f) { if (i < 0 || i >= CTX_N) return; g_ctx[i].dyn.dr[0] = n; g_ctx[i].dyn.dr[1] = f; dyn_set(i, D_VP); }
void etr_vkn_state_stencil(int i, int which, int face, uint32_t v) {
    if (i < 0 || i >= CTX_N) return;
    st_dyn *d = &g_ctx[i].dyn; uint32_t *t = which == 0 ? d->cmp : which == 1 ? d->wr : d->ref;
    if (face & 1) t[0] = v;
    if (face & 2) t[1] = v;
    dyn_set(i, which == 0 ? D_CMP : which == 1 ? D_WR : D_REF);
}
void etr_vkn_state_depth_bias(int i, float factor, float units, float clamp) { if (i < 0 || i >= CTX_N) return; st_dyn *d = &g_ctx[i].dyn; d->bias[0] = factor; d->bias[1] = units; d->bias[2] = clamp; dyn_set(i, D_BIAS); }
void etr_vkn_state_line_width(int i, float w) { if (i < 0 || i >= CTX_N) return; g_ctx[i].dyn.lw = w; dyn_set(i, D_LW); }
void etr_vkn_state_flush(int i, VkCommandBuffer cb) {
    if (i < 0 || i >= CTX_N || !cb) return;
    st_ctx *s = &g_ctx[i]; st_dyn *d = &s->dyn;
    if (s->dyn_cb != cb) { s->dyn_cb = cb; s->dirty = D_ALL; }   // a new command buffer: dynamic state is undefined there
    if (!s->dirty) return;
    dyn_fns();
    if (s->dirty & D_VP) { const VkViewport v = st_viewport_vk(d->vp[0], d->vp[1], d->vp[2], d->vp[3], d->dr[0], d->dr[1]); vkCmdSetViewport(cb, 0, 1, &v); }   // the old path's flip
    if (s->dirty & D_SC) { const VkRect2D r = {{d->sc[0] < 0 ? 0 : d->sc[0], d->sc[1] < 0 ? 0 : d->sc[1]}, {d->sc[2] < 0 ? 0u : (uint32_t)d->sc[2], d->sc[3] < 0 ? 0u : (uint32_t)d->sc[3]}}; VkRect2D rr = r; if (etr_vkn_ceil_scissor) etr_vkn_ceil_scissor(i, &rr); vkCmdSetScissor(cb, 0, 1, &rr); }   // [5.1] ceil
    for (int f = 0; f < 2; f++) {
        const VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        if ((s->dirty & D_CMP) && p_cmp) p_cmp(cb, face, d->cmp[f]);
        if ((s->dirty & D_WR) && p_wr) p_wr(cb, face, d->wr[f]);
        if ((s->dirty & D_REF) && p_ref) p_ref(cb, face, d->ref[f]);
    }
    if ((s->dirty & D_BIAS) && p_bias) p_bias(cb, d->bias[1] * bias_k(), d->bias[2], d->bias[0]);   // constant = NVN units, clamp, slope = NVN factor
    if ((s->dirty & D_LW) && p_lw) p_lw(cb, d->lw);
    s->dirty = 0;
}
uint64_t etr_vkn_state_ctx_no_pipe(int i) { return i >= 0 && i < CTX_N ? atomic_load(&g_ctx[i].no_pipe) : 0; }
const vkn_pso_key *etr_vkn_state_key(int i) { return i >= 0 && i < CTX_N ? &g_ctx[i].key : NULL; }   // [3.6 26.11] the key of the context's last draw
void etr_vkn_state_set_program(int i, const void *prog) { if (i >= 0 && i < CTX_N) g_ctx[i].prog = prog; }
// [С4/1 26.11] crash27: a new recording on the same VkCommandBuffer (the ring of 2; package 2.3 sees it by the recording serial): what
// was bound in the old recording is gone - the pipeline, the dynamic state, the pass identity. The program (BindProgram of this recording,
// before its first draw) and the dynamic values stay: they are re-emitted.
// [4.3 27.11] DM_GFX_CLEAR_REBIND (hle_etr_vkn_draw.c etr_vkn_draw_forget_binds, after an in-pass vkCmdClearAttachments): the pipeline and
// the dynamic state bound in the current recording are forgotten (bound again by the next draw); the pass identity stays
void etr_vkn_state_forget_bound(int i) {
    if (i < 0 || i >= CTX_N) return;
    st_ctx *s = &g_ctx[i];
    s->bound = VK_NULL_HANDLE; s->bound_cb = VK_NULL_HANDLE; s->dyn_cb = VK_NULL_HANDLE; s->bound_ok = 0;
    atomic_fetch_add_explicit(&s->cb_gen, 1, RLX);
}
void etr_vkn_state_new_recording(int i) {
    if (i < 0 || i >= CTX_N) return;
    st_ctx *s = &g_ctx[i];
    s->bound = VK_NULL_HANDLE; s->bound_cb = VK_NULL_HANDLE; s->dyn_cb = VK_NULL_HANDLE; s->cb = 0; s->bound_ok = 0; s->rt_ok = 0;
    atomic_fetch_add_explicit(&s->cb_gen, 1, RLX);
}
// [Р6 2.12] a miss about to be built in the frame: 1 = the warm-up's fallback builds it off the frame and this draw is left out
static int st_async(const void *ctx, const vkn_pso_key *k, const vkn_pso_src *src, int dry) {
    if (!etr_vkn_warm_async) return 0;
    uint32_t w = 0, h = 0;
#if ST_HAVE_RPASS
    if (etr_vkn_rec_cur && etr_vkn_rec_pass) {   // (the open pass's size: a small target never waits for its draw)
        etr_vkn_rec *rec = etr_vkn_rec_cur((void *)(uintptr_t)RU64(ctx, 0x6c8)); const vkn_rp_info *pi = rec ? etr_vkn_rec_pass(rec) : NULL;
        if (pi) { w = pi->w; h = pi->h; }
    }
#else
    (void)ctx;
#endif
    return etr_vkn_warm_async(k, src, w, h, dry);
}
VkPipeline etr_vkn_state_draw(const void *ctx, int i, VkCommandBuffer cb, int prim, const etr_vkn_state_bind *b) {
    if (i < 0 || i >= CTX_N || !ctx || !b) return VK_NULL_HANDLE;
    st_ctx *s = &g_ctx[i];
    if (s->bound_cb != cb) { s->bound_cb = cb; s->bound = VK_NULL_HANDLE; atomic_fetch_add_explicit(&s->cb_gen, 1, RLX); }
    st_draw_key(i, ctx, (uint64_t)(uintptr_t)cb, (uint32_t)prim, b->restart, b->pass_compat, b->prog_id, (uint32_t)b->variant | (uint32_t)b->ceil << 8);
    // [5.15ж 1.12] the key unchanged in this recording (and no vkn_pso_reset): the pipeline found last time, no hash / table lookup; the
    // build inputs (src: the open pass via rec_cur) only for a miss - a hit never reads them
    const uint32_t pgen = vkn_pso_gen();
    VkPipeline p = s->kp && s->kp_cb == cb && s->kp_gen == pgen ? s->kp : VK_NULL_HANDLE;
    if (p) { SADD(s->kp_hits, 1); goto have; }
    vkn_pso_src src; memset(&src, 0, sizeof src);
    src.layout = b->layout; src.pass = b->pass; src.subpass = b->subpass;
    uint64_t keys[6];
    p = vkn_pso_get_at(i, &s->key, NULL, NULL, NULL);
#if ST_HAVE_RPASS
    if (!p && !src.pass && etr_vkn_rec_cur && etr_vkn_rec_pass) {   // the open pass of package 2.4 (any pass of the same formats is compatible)
        etr_vkn_rec *rec = etr_vkn_rec_cur((void *)(uintptr_t)RU64(ctx, 0x6c8)); const vkn_rp_info *pi = rec ? etr_vkn_rec_pass(rec) : NULL;
        if (pi) src.pass = pi->rp;
    }
#endif
    if (!p && b->mod) {   // [2.3] the draw's own modules (rewritten for its set layout)
        memcpy(src.mod, b->mod, sizeof src.mod); src.vs_inputs = b->vs_inputs;
        if (src.pass && st_async(ctx, &s->key, &src, b->dry)) return VK_NULL_HANDLE;   // [Р6]
        int built = 0; uint64_t ns = 0;
        p = vkn_pso_get_at(i, &s->key, &src, &built, &ns);
        if (built) { atomic_fetch_add_explicit(&c_builds_draw, 1, RLX); atomic_fetch_add_explicit(&c_build_ns_draw, ns, RLX); }
    } else if (!p && etr_vkn_create_program_info && etr_vkn_create_program_info(s->prog, keys, src.mod, &src.vs_inputs) > 0) {
        if (src.pass && st_async(ctx, &s->key, &src, b->dry)) return VK_NULL_HANDLE;   // [Р6]
        int built = 0; uint64_t ns = 0;
        p = vkn_pso_get_at(i, &s->key, &src, &built, &ns);
        if (built) { atomic_fetch_add_explicit(&c_builds_draw, 1, RLX); atomic_fetch_add_explicit(&c_build_ns_draw, ns, RLX); }
    }
    if (!p) { atomic_fetch_add_explicit(&s->no_pipe, 1, RLX); return VK_NULL_HANDLE; }
    s->kp = p; s->kp_cb = cb; s->kp_gen = pgen;
have:
    if (b->dry) return p;   // [3.8 26.11] the sort: the pipeline only, nothing recorded (etr_vkn_state_dyn_values / _dyn_emit at the replay)
    if (p != s->bound) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); s->bound = p; }
    if (etr_vkn_fsprog_armed(i)) etr_vkn_fsprog_bind(i, cb, p);   // [5.20 V0 1.12] (every draw: a span begins in a new pass too)
    etr_vkn_state_flush(i, cb);
    return p;
}
// [3.8 26.11] the dynamic state the next flush would leave in the command buffer (all of it, dirty or not), as Vulkan values
void etr_vkn_state_dyn_values(int i, etr_vkn_dynv *o) {
    memset(o, 0, sizeof *o);
    if (i < 0 || i >= CTX_N) return;
    const st_dyn *d = &g_ctx[i].dyn;
    o->vp = st_viewport_vk(d->vp[0], d->vp[1], d->vp[2], d->vp[3], d->dr[0], d->dr[1]);
    o->sc = (VkRect2D){{d->sc[0] < 0 ? 0 : d->sc[0], d->sc[1] < 0 ? 0 : d->sc[1]}, {d->sc[2] < 0 ? 0u : (uint32_t)d->sc[2], d->sc[3] < 0 ? 0u : (uint32_t)d->sc[3]}};
    if (etr_vkn_ceil_scissor) etr_vkn_ceil_scissor(i, &o->sc);   // [5.1] DM_VK_NATIVE_CEIL: the packets record the scissor as the flush would
    for (int f = 0; f < 2; f++) { o->cmp[f] = d->cmp[f]; o->wr[f] = d->wr[f]; o->ref[f] = d->ref[f]; }
    o->bias[0] = d->bias[1]; o->bias[1] = d->bias[2]; o->bias[2] = d->bias[0];   // (constant, clamp, slope: vkCmdSetDepthBias order)
    o->lw = d->lw;
}
// [3.8 26.11] records v (prev NULL: all of it; else what differs from prev) as etr_vkn_state_flush records it
void etr_vkn_state_dyn_emit(VkCommandBuffer cb, const etr_vkn_dynv *v, const etr_vkn_dynv *prev) {
    if (!cb || !v) return;
    dyn_fns();
    if (!prev || memcmp(&v->vp, &prev->vp, sizeof v->vp)) vkCmdSetViewport(cb, 0, 1, &v->vp);
    if (!prev || memcmp(&v->sc, &prev->sc, sizeof v->sc)) vkCmdSetScissor(cb, 0, 1, &v->sc);
    for (int f = 0; f < 2; f++) {
        const VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        if ((!prev || prev->cmp[f] != v->cmp[f]) && p_cmp) p_cmp(cb, face, v->cmp[f]);
        if ((!prev || prev->wr[f] != v->wr[f]) && p_wr) p_wr(cb, face, v->wr[f]);
        if ((!prev || prev->ref[f] != v->ref[f]) && p_ref) p_ref(cb, face, v->ref[f]);
    }
    if ((!prev || memcmp(v->bias, prev->bias, sizeof v->bias)) && p_bias) p_bias(cb, v->bias[0] * bias_k(), v->bias[1], v->bias[2]);
    if ((!prev || prev->lw != v->lw) && p_lw) p_lw(cb, v->lw);
}
// [3.8 26.11] the sort's replay: bind p into cb unless it is the bound one (1 = bound now); after the replay every dynamic state is dirty
// (the replay left the values of its last draw: the next flush records all of them again)
int etr_vkn_state_bind_pipe(int i, VkCommandBuffer cb, VkPipeline p) {
    if (i < 0 || i >= CTX_N || !cb || !p) return 0;
    st_ctx *s = &g_ctx[i];
    if (s->bound_cb != cb) { s->bound_cb = cb; s->bound = VK_NULL_HANDLE; atomic_fetch_add_explicit(&s->cb_gen, 1, RLX); }
    if (etr_vkn_fsprog_armed(i)) etr_vkn_fsprog_bind(i, cb, p);   // [5.20 V0 1.12] (the draw follows this call: bound now or before)
    if (p == s->bound) return 0;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); s->bound = p;
    return 1;
}
// [5.16 30.11] 1 = binding pipeline p into cb (etr_vkn_state_bind_pipe) or flushing the dynamic state (etr_vkn_state_flush) would record a
// command now - an open series of the record draws (hle_etr_vkn_draw.c) must then be drawn first
int etr_vkn_state_would_record(int i, VkCommandBuffer cb, VkPipeline p) {
    if (i < 0 || i >= CTX_N || !cb) return 1;
    const st_ctx *s = &g_ctx[i];
    return s->bound_cb != cb || s->bound != p || s->dyn_cb != cb || s->dirty;
}
// [3.8 26.11] the groups of etr_vkn_dynv that differ (D_* bits)
static uint32_t dynv_diff(const etr_vkn_dynv *a, const etr_vkn_dynv *b) {
    uint32_t m = 0;
    if (memcmp(&a->vp, &b->vp, sizeof a->vp)) m |= D_VP;
    if (memcmp(&a->sc, &b->sc, sizeof a->sc)) m |= D_SC;
    if (memcmp(a->cmp, b->cmp, sizeof a->cmp)) m |= D_CMP;
    if (memcmp(a->wr, b->wr, sizeof a->wr)) m |= D_WR;
    if (memcmp(a->ref, b->ref, sizeof a->ref)) m |= D_REF;
    if (memcmp(a->bias, b->bias, sizeof a->bias)) m |= D_BIAS;
    if (a->lw != b->lw) m |= D_LW;
    return m;
}
// [3.8 26.11] the first packet of a replay: what cb holds is the context's current value of every group that is not dirty (when cb is
// the buffer the state last flushed into); only the rest is recorded
void etr_vkn_state_dyn_first(int i, VkCommandBuffer cb, const etr_vkn_dynv *v) {
    if (i < 0 || i >= CTX_N || !cb || !v) return;
    st_ctx *s = &g_ctx[i];
    if (s->dyn_cb != cb) { etr_vkn_state_dyn_emit(cb, v, NULL); return; }
    etr_vkn_dynv cur; etr_vkn_state_dyn_values(i, &cur);
    const uint32_t need = s->dirty | dynv_diff(v, &cur);
    if (!need) return;
    if (need == D_ALL) { etr_vkn_state_dyn_emit(cb, v, NULL); return; }
    etr_vkn_dynv base = *v;   // (a copy of v with the groups to record made different)
    if (need & D_VP) base.vp.width = v->vp.width + 1.0f;
    if (need & D_SC) base.sc.extent.width = v->sc.extent.width + 1;
    if (need & D_CMP) { base.cmp[0] = ~v->cmp[0]; base.cmp[1] = ~v->cmp[1]; }
    if (need & D_WR) { base.wr[0] = ~v->wr[0]; base.wr[1] = ~v->wr[1]; }
    if (need & D_REF) { base.ref[0] = ~v->ref[0]; base.ref[1] = ~v->ref[1]; }
    if (need & D_BIAS) base.bias[0] = v->bias[0] + 1.0f;
    if (need & D_LW) base.lw = v->lw + 1.0f;
    etr_vkn_state_dyn_emit(cb, v, &base);
}
// [3.8 26.11] after a replay into cb that left `left`: the next flush records the groups whose current value differs (the rest is in cb)
void etr_vkn_state_dyn_left(int i, VkCommandBuffer cb, const etr_vkn_dynv *left) {
    if (i < 0 || i >= CTX_N || !cb || !left) return;
    st_ctx *s = &g_ctx[i];
    etr_vkn_dynv cur; etr_vkn_state_dyn_values(i, &cur);
    s->dyn_cb = cb; s->dirty = dynv_diff(left, &cur);
}
int etr_vkn_state_targets(const void *ctx, etr_vkn_state_rt *o) {
    const uint8_t *c = ctx; if (!c || !o) return -1;
    memset(o, 0, sizeof *o);
    o->n = I32(0x140) > 8 ? 8 : I32(0x140) < 0 ? 0 : I32(0x140);
    for (int k = 0; k < o->n; k++) { o->color[k] = (const void *)(uintptr_t)U64(0x198 + 8 * k); o->cview[k] = (const void *)(uintptr_t)U64(0x1d8 + 8 * k); }
    o->depth = (const void *)(uintptr_t)U64(0x298); o->dview = (const void *)(uintptr_t)U64(0x2a0);
    o->width = I32(0x2d8); o->height = I32(0x2dc); o->level = I32(0x990); o->layer = I32(0x994); o->desc = (const void *)(uintptr_t)U64(0x988);
    return 0;
}

// ================================================================ census / install
void etr_vkn_state_stats_get(etr_vkn_state_stats *s) {
    memset(s, 0, sizeof *s);
    for (int k = 0; k < ETR_STH_N; k++) { s->hooks[k] = atomic_load(&c_hooks[k]); s->shadow_cmp[k] = atomic_load(&c_shadow[k]); s->shadow_bad[k] = atomic_load(&c_shadow_bad[k]); }
    for (int i = 0; i < CTX_N; i++) {
        s->draws += atomic_load(&g_ctx[i].draws); s->binds += atomic_load(&g_ctx[i].binds); s->passes += atomic_load(&g_ctx[i].passes);
        s->raw_changes += atomic_load(&g_ctx[i].raw_changes); s->keys += atomic_load(&g_ctx[i].keys); s->prog_other += atomic_load(&g_ctx[i].prog_other);
        s->old_binds += atomic_load(&g_ctx[i].o_binds);
    }
    s->pc_compared = atomic_load(&c_pc_cmp); s->pc_untagged = atomic_load(&c_pc_untagged); s->pc_lost = atomic_load(&c_pc_lost); s->pc_bad = atomic_load(&c_pc_bad);
    for (int f = 0; f < PF_N && f < 16; f++) s->pc_field[f] = atomic_load(&c_pc_field[f]);
    for (int f = 0; f < 4; f++) s->old_only[f] = atomic_load(&c_old_only[f]);
}
static uint64_t g_last[CTX_N][5], g_last_cmp, g_last_bad, g_last_field[PF_N], g_last_only[4], g_last_shadow[ETR_STH_N][2];
void etr_vkn_state_census(void) {
    if (!g_on || !g_pc) return;
    char b[1600]; int o = 0; uint64_t D = 0, B = 0, P = 0, O = 0;
    for (int i = 0; i < CTX_N; i++) {
        st_ctx *s = &g_ctx[i];
        const uint64_t v[5] = {atomic_load(&s->draws), atomic_load(&s->binds), atomic_load(&s->passes), atomic_load(&s->o_binds), atomic_load(&s->keys)};
        const uint64_t d = v[0] - g_last[i][0], bi = v[1] - g_last[i][1], p = v[2] - g_last[i][2], ob = v[3] - g_last[i][3];
        memcpy(g_last[i], v, sizeof v);
        D += d; B += bi; P += p; O += ob;
        if (d && o < (int)sizeof b - 160)
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu draws / %llu passes / %llu binds (%.1f %%, %.1f a pass)%s", o ? "; " : "", etr_ctx_name(i), (unsigned long long)d,
                          (unsigned long long)p, (unsigned long long)bi, 100.0 * (double)bi / (double)d, p ? (double)bi / (double)p : 0.0, "");
        if (d && g_pc >= 2 && o < (int)sizeof b - 60) o += snprintf(b + o, sizeof b - (size_t)o, ", old path %llu binds (%.1f %%)", (unsigned long long)ob, 100.0 * (double)ob / (double)d);
    }
    vkn_pso_stats ps; vkn_pso_stats_get(&ps);
    static uint64_t g_last_kp; uint64_t KP = 0; for (int i = 0; i < CTX_N; i++) KP += atomic_load(&g_ctx[i].kp_hits);   // [5.15ж]
    const uint64_t kpd = KP - g_last_kp; g_last_kp = KP;
    char oldp[48] = "";   // [2.13] (was "%s%.1f%s": a stray "0.0" when PIPECHECK < 2)
    if (g_pc >= 2) snprintf(oldp, sizeof oldp, ", old path's %.1f %%", D ? 100.0 * (double)O / (double)D : 0.0);
    LOG("[vkn] state/10s: %llu draws, %llu passes, our pipeline binds %llu (%.1f %% of draws)%s; pipeline without a table lookup %.1f %% of draws [5.15ж]; distinct keys %u, vertex layouts %u%s; by context: %s",
        (unsigned long long)D, (unsigned long long)P, (unsigned long long)B, D ? 100.0 * (double)B / (double)D : 0.0, oldp, D ? 100.0 * (double)kpd / (double)D : 0.0, ps.entries, ps.vtx_ids, ps.table_full ? " (TABLE FULL)" : "", o ? b : "no draws");
    if (g_pc < 2) return;
    const uint64_t cmp = atomic_load(&c_pc_cmp), bad = atomic_load(&c_pc_bad);
    o = 0;
    for (int f = 0; f < PF_N; f++) { const uint64_t v = atomic_load(&c_pc_field[f]); if (v - g_last_field[f]) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", k_pf[f], (unsigned long long)(v - g_last_field[f])); g_last_field[f] = v; }
    uint64_t on[4]; for (int f = 0; f < 4; f++) { const uint64_t v = atomic_load(&c_old_only[f]); on[f] = v - g_last_only[f]; g_last_only[f] = v; }
    LOG("%s[vkn] pipecheck/10s: %llu draws compared with the old path (%llu differ; untagged %llu, lost %llu, tags %llu); fields: %s; old-path binds while our key stayed: "
        "render pass object %llu, pipeline layout %llu, occlusion counting variant %llu, other %llu",
        bad - g_last_bad ? RED : "", (unsigned long long)(cmp - g_last_cmp), (unsigned long long)(bad - g_last_bad), (unsigned long long)atomic_load(&c_pc_untagged),
        (unsigned long long)atomic_load(&c_pc_lost), (unsigned long long)atomic_load(&c_tags), o ? b : "none", (unsigned long long)on[0], (unsigned long long)on[1],
        (unsigned long long)on[2], (unsigned long long)on[3]);
    g_last_cmp = cmp; g_last_bad = bad;
    if (g_hooks) {
        o = 0; int red = 0;
        for (int k = 0; k < ETR_STH_N; k++) {
            const uint64_t n = atomic_load(&c_shadow[k]), x = atomic_load(&c_shadow_bad[k]);
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu (%llu differ)", k ? ", " : "", k_hname[k], (unsigned long long)(n - g_last_shadow[k][0]), (unsigned long long)(x - g_last_shadow[k][1]));
            red |= x != g_last_shadow[k][1]; g_last_shadow[k][0] = n; g_last_shadow[k][1] = x;
        }
        LOG("%s[vkn] state hooks/10s, C twin against the original on a copy of the context: %s; sparse targets %llu", red ? RED : "", b, (unsigned long long)atomic_load(&c_sparse));
    }
}

static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
static int patch(uint64_t off, const uint32_t *repl, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] state hook: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, repl, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] state hook: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
void etr_vkn_state_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_on) return;
    g_base = base; g_size = size;
    g_native = etr_vkn_mode() == VKN_NATIVE;
    g_pc = env_int("DM_VK_NATIVE_PIPECHECK", 0);
    if (g_pc < 0 || g_pc > 2) { LOG(RED "[vkn] DM_VK_NATIVE_PIPECHECK=%d: not 0 / 1 / 2: off", g_pc); g_pc = 0; }
    if (g_native && g_pc >= 2) { LOG("[vkn] state: DM_VK_NATIVE_PIPECHECK=2 compares with the old path, which does not draw at DM_VK_NATIVE=1: counters only (1)"); g_pc = 1; }
    const int want_hooks = env_int("DM_VK_NATIVE_STATE", g_native || g_pc >= 2 ? 1 : 0) > 0;
#if defined(__aarch64__) && defined(__ELF__)
    for (int k = 0; k < ETR_STF_N; k++) if (!g_efnp[k]) g_efnp[k] = base + k_efn[k];
#else
    (void)k_efn;   // host tests set them (etr_vkn_state_set_engine_fn)
#endif
    (void)g_size;
    g_on = 1;
    if (g_pc >= 2) {
        g_ring = calloc(RING, sizeof *g_ring);
        if (!g_ring || !&xbg_pipecheck_fn || !nvn_hle_pipecheck_tag) { LOG(RED "[vkn] state: PIPECHECK=2 without the old path's door (%s): counters only", g_ring ? "xbg_pipecheck_fn / nvn_hle_pipecheck_tag absent" : "no memory"); free(g_ring); g_ring = NULL; g_pc = 1; }
        else xbg_pipecheck_fn = pc_old;
    }
    etr_vkn_state_watch = g_pc > 0 && !g_native;
    for (int i = 0; i < CTX_N; i++) { g_ctx[i].ov_n = -1; dyn_init(&g_ctx[i].dyn); g_ctx[i].dirty = D_ALL; }
    if (!want_hooks) {
        LOG("[vkn] state: DM_VK_NATIVE_PIPECHECK=%d%s; the six state wrappers stay unpatched (DM_VK_NATIVE_STATE=1 hooks them)", g_pc,
            g_pc ? ": draws counted from the command-buffer router" : " (off)");
        return;
    }
    if (!base || size < G_ATTR_TABLE + 8 || text_end < A_VTXLAYOUT + 16) { LOG(RED "[vkn] state: main image too small: no hooks"); return; }
    for (int k = 0; k < ETR_STH_N; k++)
        if (memcmp(base + k_site[k], k_words[k], 16)) {
            const uint32_t *w = (const uint32_t *)(base + k_site[k]);
            LOG(RED "[vkn] state: %s main+%#x = %08x %08x %08x %08x: not the expected build, nothing patched", k_hname[k], k_site[k], w[0], w[1], w[2], w[3]);
            return;
        }
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) { LOG(RED "[vkn] state: no page for the trampolines: no hooks"); return; }
    void *stub[ETR_STH_N];
    for (int k = 0; k < ETR_STH_N; k++) {
        uint32_t *tk = t + 8 * k; const uint64_t cont = (uint64_t)(uintptr_t)(base + k_site[k] + 16);
        memcpy(tk, k_words[k], 16); tk[4] = 0x58000050; tk[5] = 0xd61f0200; tk[6] = (uint32_t)cont; tk[7] = (uint32_t)(cont >> 32);   // ldr x16, #8; br x16; .quad
        stub[k] = etr_vkn_direct_hook ? etr_vkn_direct_hook(k_hook[k]) : etr_vkn_stack_stub(k_hook[k]);   // [1.1 27.11] the hook itself at DIRECT=1
        if (!stub[k]) { LOG(RED "[vkn] state: no host-stack stub: no hooks"); munmap(t, 4096); return; }
    }
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] state: trampoline mprotect errno %d: no hooks", errno); munmap(t, 4096); return; }
    __builtin___clear_cache((char *)t, (char *)(t + 8 * ETR_STH_N));
#if defined(__aarch64__) && defined(__ELF__)
    for (int k = 0; k < ETR_STH_N; k++) if (!g_orig[k]) g_orig[k] = (void *)(t + 8 * k);
    for (int k = 0; k < ETR_STH_N; k++) {
        const uint64_t sc = (uint64_t)(uintptr_t)stub[k];
        const uint32_t w[4] = {0x58000050, 0xd61f0200, (uint32_t)sc, (uint32_t)(sc >> 32)};   // ldr x16, #8; br x16; .quad stub
        if (patch(k_site[k], w, 4)) die("[vkn] state hook install failed half way");
    }
    g_hooks = 1;
#else
    (void)patch; g_hooks = 1;   // host tests: the hooks are called directly (etr_vkn_state_hook), originals set by the test
#endif
    LOG("[vkn] state: the six state wrappers hooked (RB_GL_State main+%#x, W_SetRT +%#x, W_PolyOfs +%#x, W_Viewport +%#x, W_Viewport2 +%#x, W_VtxLayout +%#x): %s; DM_VK_NATIVE_PIPECHECK=%d%s",
        A_GLSTATE, A_SETRT, A_POLYOFS, A_VIEWPORT, A_VIEWPORT2, A_VTXLAYOUT,
        g_native ? "our C twins write the engine's cache, no NVN call" : "the original runs (the old path draws)", g_pc,
        g_pc >= 2 ? " (each hook's C twin checked against the original on a copy of the context; draws compared with the old path's pipeline)" : "");
}
#endif
