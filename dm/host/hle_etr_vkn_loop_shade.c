// [ETERNAL route B 2.4 28.11] Our own surface loops of the shading pass RB_DrawModelSurfaces 0x334cb80 (what and why:
// hle_etr_vkn_loop_shade.h). The proof: dm/host/tests/etr_vkn_loop_shade_ref.py runs the GAME'S six loops of main.raw in unicorn on
// generated lists, etr_vkn_loop_shade_test.c replays those fixtures against etr_vkn_lshd_run. main = main.raw of update v983040.
//
// The loop (x25 = ctx, st = ctx+0x110, L = [arg+0xc0], entries E = [arg+0xc8] + {0, 0x100010, 0x80008}, entry i at E + 32 i: u16 at +4,
// r0 = [+8], r1 = [+16]; state prog = 0, tog = 0; Q also lo_prev = -1, pend = 0, ring = 0):
//   range  L1 / L2: [0, count); L3: [s, e) of the range code; Q: s >= 1 && count > s -> s moves past the entries whose model (r0 & 0xffff)
//          is that of entry s-1 (at most to count); the loop runs on after e while i < count and model(i) == model(e-1) (64-bit signed)
//   Q      model lo = r0 & 0xffff != lo_prev: pend -> 0x3302870(ctx, ring); r0 bit 60 -> ring = [0x788a888]++ (acq_rel), slot = ring % 4096
//          signed, owner p = [[0x788abf0] + 16 slot]: p -> [p+8] = 0, [p] = -1; ResetCounter(cb, 1); [[arg+0x118] + 0x201f8 + 8 lo] = ring;
//          pend = r0 bit 60; lo_prev = lo
//   6b8    r1 bit 30 -> ctx+0x6b8 = u32 [[L] + 8 lo]
//   view   flags [[L+0xa8] + 8 lo] bit 18 clear -> v = -1 (ctx+0x410 = -1 when ctx+0x6bc != -1); set -> v = i32 [[L+0x2528] + 12 idx]
//          (+ u16 at +2 + 2 sub when sub && v != -1), ctx+0x410 = -1 when it changes to or from -1; ctx+0x6bc = v   (idx = r0 >> 16 &
//          0x3ffff, sub = r0 >> 61)
//   entry  k5 = r0 >> 47 & 0x1f: <= 3 -> D = [L + 0x2498 + 24 k5] + 12 idx, else [[L+0x24f8] + 8 idx] + 12 k5 - 0x30; word = u32 [D]
//   prog   pi = word >> 22; (tog ^ (v != -1)) & 1 or pi != prog: P = [[0x767f608] + 0x68 pi + 0x60], k = word >> 10 & 0xfff, fmt = k && k <
//          u32 [0x76724b0] ? [[0x76724a8] + 8 k] : 0; 0x328a7fc(st, P, fmt, [P]); prog = pi; tog = v != -1
//   draw   16 bytes {0, u16 sub, u32 u16 [entry+4], r1 bit 30, u32 (r1 >> 44)}, geo = [[L+0x2480] + 40 idx + 8 sub], n = r0 >> 52 & 0xff,
//          P' of u32 [D] again; s16 = r1 >> 14 & 0xffff: 0x4000 -> SetRenderEnable(cb, 1), W_Draw_B(st, D, P', 16 bytes, 0, n, geo, [P'], 0..);
//          else SetRenderEnableConditional(cb, 1, [0x76a2978] + 32 (s16 & 0x3fff)), W_DrawInd(.., [arg+0x150], 20 (s16 & 0x3fff), [arg+0x148])
//   exit   SetRenderEnable(cb, 1); Q: pend -> 0x3302870(ctx, ring)      (cb = [ctx+0x6c8] at each call)
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_loop_shade.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { G_PROGT = 0x767f608, G_LIM = 0x76724b0, G_FMT = 0x76724a8, G_REPB = 0x76a2978, G_CNT = 0x788a888, G_RING = 0x788abf0, G_DBG = 0x78d07c0,
       C_RESET = 0x76b0000, C_REN = 0x76b0010, C_RENC = 0x76b0018, F_B = 0x328b0d0, F_IND = 0x328b898, F_PROG = 0x328a7fc, F_FLUSH = 0x3302870,
       CTXB = 0x998, IMG_MIN = 0x78d07c8, TW = 48, XW = 24 };
static const uint32_t k_head[ETR_LS_W] = {0x334cfa8, 0x334d400, 0x334d860, 0x334d8c8, 0x334db90, 0x334de84};
static const uint32_t k_exit[ETR_LS_W] = {0x334e620, 0x334e650, 0x334e680, 0x334de60, 0x334e15c, 0x334e180};
static const uint32_t k_cont[3] = {0x334ce84, 0x334ceb0, 0x334cf00}, k_eoff[3] = {0, 0x100010, 0x80008}, k_coff[3] = {0x80000, 0x180010, 0x100008};
static const uint32_t k_pend[3] = {0x50, 0x58, 0x58};   // Q: the frame slot of "the last model has a query"; its ring index: x27 (L1, L2) / x28 (L3)
static const uint32_t k_head_w[ETR_LS_W][4] = {{0xf85e83a9, 0xf9002bff, 0xb90073ff, 0xf940612d}, {0xf85e83a9, 0xf9002fff, 0xb90073ff, 0xf9406135},
                                               {0xf85e83ab, 0x7100051f, 0xf940617b, 0xb940014f}, {0xf85e83a9, 0x7100059f, 0xf9406138, 0xb940011f},
                                               {0xf85e83a9, 0x7100059f, 0xf9406138, 0xb940011f}, {0xf85e83ab, 0x6b09011f, 0xf9406178, 0xb940015f}};
static const uint32_t k_exit_w[4] = {0xf94043e8, 0xf9400100, 0xd0021b08, 0xf9400908}, k_exit_w1n = 0xf0021b08;   // (L1N's adrp: other page delta)
static const uint32_t k_flush_w[4] = {0xa9be7bfd, 0xa9014ff4, 0x910003fd, 0x90022c49};   // stp; stp; mov x29, sp; adrp x9, #0x788a000
static const uint32_t k_prog_w[4] = {0xa9ba7bfd, 0xa9016ffc, 0x910003fd, 0xa90267fa};
static const char *const k_wn[ETR_LS_W] = {"L1Q", "L2Q", "L3Q", "L1N", "L2N", "L3N"};
// [2.4b 28.11] the loop's `bl W_DrawInd` per loop: the loader's game patch fwd_direct (DM_GAME_PATCH, every dm/env of the fast runs; not at
// DM_VK_NATIVE_CULL 1 / 2) turns it into `bl W_Draw_B` with zero stack slots - the culled records are never written, so the shading pass
// draws the full lists under the condition. The census of fast36: Ind 0. Our loop must do the same: g_fwd[w] read from these words.
static const uint32_t k_ind_site[ETR_LS_W] = {0x334d394, 0x334d7f4, 0x334e5b8, 0x334db28, 0x334ddf8, 0x334e0f4};
static int g_fwd[ETR_LS_W];

void etr_vkn_wrap_draw_b(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7) __attribute__((weak));   // [2.1]
void etr_vkn_wrap_draw_ind(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint64_t ind, uint32_t off,
                           uint64_t ib) __attribute__((weak));
int etr_vkn_wrap_hooked(void) __attribute__((weak));
int etr_vkn_ncull_site(uint64_t ind0, int32_t n) __attribute__((weak));   // [cull4 28.11] hle_etr_vkn_ncull.c: the records' ledger, the safety latch
int etr_vkn_ncull_small_run(const uint8_t *geo, int32_t n) __attribute__((weak));   // [cullperf 29.11] below DM_VK_NATIVE_CULL_MIN: the pre-pass fed no packet
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));   // [1.1]
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));

static uint8_t *g_base;
static int g_mode, g_on, g_vok;
static etr_lshd_ops g_real;
static void *g_eng_b, *g_eng_ind, *g_prog_fn, *g_flush_fn, *g_next_reset, *g_next_ren, *g_next_renc;
static _Atomic uint64_t c_st[ETR_LSC_N];

static inline uint64_t U64(const void *p, int64_t o) { uint64_t v; memcpy(&v, (const uint8_t *)p + o, 8); return v; }
static inline uint32_t U32(const void *p, int64_t o) { uint32_t v; memcpy(&v, (const uint8_t *)p + o, 4); return v; }
static inline int32_t I32(const void *p, int64_t o) { return (int32_t)U32(p, o); }
static inline uint16_t U16(const void *p, int64_t o) { uint16_t v; memcpy(&v, (const uint8_t *)p + o, 2); return v; }
static inline uint8_t *PTR(const void *p, int64_t o) { return (uint8_t *)(uintptr_t)U64(p, o); }
static inline void W32(void *p, int64_t o, uint32_t v) { memcpy((uint8_t *)p + o, &v, 4); }
static inline void W64(void *p, int64_t o, uint64_t v) { memcpy((uint8_t *)p + o, &v, 8); }
static inline void *cell(uint32_t c) { return __atomic_load_n((void **)(g_base + c), __ATOMIC_RELAXED); }
#define P2U(p) ((uint64_t)(uintptr_t)(p))

// ---------------------------------------------------------------- the journal (=2), per thread
enum { J_B = 1, J_IND, J_PROG, J_RESET, J_REN, J_RENC, J_FLUSH };
enum { FAKE = 0x5A00000000000000ull, TABN = 256, RINGN = 4096 };
typedef struct { uint32_t kind; uint64_t a[10]; } ls_je;
typedef struct ls_jr {
    ls_je *e; uint32_t n, cap; const uint8_t *lo; int capture, oom; const struct ls_jr *ref; int64_t bad; ls_je badv;
    uint32_t nalloc, nfl, ntab; int64_t real[RINGN]; uint32_t tab_lo[TABN]; uint64_t tab_v[TABN];   // ring slots: ours by order, the game's real ones by order
} ls_jr;
typedef struct { uint8_t c1[CTXB] __attribute__((aligned(16))); uint8_t c2[CTXB] __attribute__((aligned(16))); ls_jr ja, jb; uint8_t *real, *fsp; const uint8_t *arg;
                 uint64_t f80, f88; int w, active; int32_t s, e; } ls_v;
static __thread ls_v *t_v;
static __thread ls_jr *t_sink;
static _Atomic uint32_t g_told;
static uint64_t fnv(const void *p, uint64_t n) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static inline uint64_t nrm(const ls_jr *j, uint64_t v) { return v >= P2U(j->lo) && v < P2U(j->lo) + CTXB ? 0xE000000000000000ull | (v - P2U(j->lo)) : v; }
static void jl(ls_jr *j, uint32_t kind, const uint64_t *a, int na, unsigned pm) {   // the values of bit set pm are pointers (normalized)
    ls_je x; memset(&x, 0, sizeof x); x.kind = kind;
    for (int k = 0; k < na; k++) x.a[k] = pm >> k & 1 ? nrm(j, a[k]) : a[k];
    if (j->capture) {   // the game's loop: against ours, entry by entry
        const uint32_t i = j->n++;
        if (j->bad < 0 && (i >= j->ref->n || j->ref->e[i].kind != x.kind || memcmp(j->ref->e[i].a, x.a, sizeof x.a))) { j->bad = i; j->badv = x; }
        return;
    }
    if (j->n == j->cap) {
        const uint32_t c = j->cap ? 2 * j->cap : 4096; ls_je *ne = realloc(j->e, c * sizeof *ne);
        if (!ne) { j->oom = 1; j->n++; return; }
        j->e = ne; j->cap = c;
    }
    j->e[j->n++] = x;
}
static void j_draw(ls_jr *j, int ind, const uint64_t a[12]) {   // a[] as the hook sees it (x4, the 32-bit slots 1 / 3: their low halves)
    const uint64_t v[10] = {a[0], a[1], a[2], (uint32_t)a[4] | (uint64_t)(uint32_t)a[5] << 32, a[6], a[7], a[8], (uint32_t)a[9] | (uint64_t)(uint32_t)a[11] << 32, a[10],
                            fnv((const void *)(uintptr_t)a[3], 16)};
    jl(j, ind ? J_IND : J_B, v, 10, 0x17);
}
// the callees of our loop under verify (journalled into t_sink) - and of the game's loop (capture)
static void o_draw(int ind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint64_t s0, uint32_t s1, uint64_t s2) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint32_t)n, P2U(geo), x7, s0, s1, s2, 0};
    if (t_sink) j_draw(t_sink, ind, a);
}
static void o_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { const uint64_t a[4] = {P2U(st), P2U(P), P2U(fmt), x3}; if (t_sink) jl(t_sink, J_PROG, a, 4, 0xf); }
static void o_reset(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; if (t_sink) jl(t_sink, J_RESET, a, 2, 1); }
static void o_ren(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; if (t_sink) jl(t_sink, J_REN, a, 2, 1); }
static void o_renc(void *cb, int k, uint64_t ad) { const uint64_t a[3] = {P2U(cb), (uint32_t)k, ad}; if (t_sink) jl(t_sink, J_RENC, a, 3, 1); }
static void o_flush(uint8_t *ctx, int64_t ring) {
    ls_jr *j = t_sink;
    if (!j) return;
    uint64_t r = (uint64_t)ring;
    if (j->capture) { if (j->nfl < RINGN) j->real[j->nfl] = ring; r = FAKE | j->nfl; }   // the game's real slot -> its order
    j->nfl++;
    const uint64_t a[2] = {P2U(ctx), r}; jl(j, J_FLUSH, a, 2, 1);
}
static const etr_lshd_ops k_jops = {o_draw, o_prog, o_reset, o_ren, o_renc, o_flush, 1};
const etr_lshd_ops *etr_vkn_lshd_cap_ops(void) { return &k_jops; }
static inline int capturing(void) { return t_sink && t_sink->capture; }
int etr_vkn_lshd_cap_draw(int ind, const uint64_t a[12]) { if (!capturing()) return 0; j_draw(t_sink, ind, a); return 1; }
int etr_vkn_lshd_cap_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { if (!capturing()) return 0; o_prog(st, P, fmt, x3); return 1; }

// the ring slot and the model table (Q): real, or journalled under verify's run of ours
static int64_t q_alloc(const etr_lshd_ops *o) {
    if (o->virt) { ls_jr *j = t_sink; return j ? (int64_t)(FAKE | j->nalloc++) : 0; }
    const int64_t n = (int64_t)__atomic_fetch_add((uint64_t *)(void *)(g_base + G_CNT), 1, __ATOMIC_ACQ_REL);
    const int64_t rem = n - (int64_t)((uint64_t)(n < 0 ? n + 0xfff : n) & ~0xfffull);
    uint8_t *e = PTR(g_base, G_RING) + 16 * rem;
    if (PTR(e, 0)) { W64(PTR(e, 0), 8, 0); W64(PTR(e, 0), 0, ~0ull); }
    return n;
}
static void q_tab(const etr_lshd_ops *o, const uint8_t *arg, uint32_t lo, int64_t ring) {
    if (o->virt) { ls_jr *j = t_sink; if (j && j->ntab < TABN) { j->tab_lo[j->ntab] = lo; j->tab_v[j->ntab] = (uint64_t)ring; } if (j) j->ntab++; return; }
    W64(PTR(arg, 0x118), 0x201f8 + 8 * (int64_t)lo, (uint64_t)ring);
}

// ---------------------------------------------------------------- the loop
// [cull4 28.11] the one call per W_DrawInd surface run of ours (the real draws only, not verify's journal): the compute cull's ledger learns
// which records the shading pass reads (those no pre-pass packet fed = NEVER WRITTEN); 1 = its safety latch is on: draw the full lists
// (W_Draw_B with zero slots, what the loader's fwd_direct makes of the site) - never a record nobody wrote
static inline int nc_site(const etr_lshd_ops *o, uint64_t ind0, int32_t n) { return !o->virt && etr_vkn_ncull_site && etr_vkn_ncull_site(ind0, n); }
// [cullperf 29.11] a run with a surface below DM_VK_NATIVE_CULL_MIN (its index count, the number the pre-pass note tested): the pre-pass gave
// the kernel no packet for it, so its record is not written - the run draws the full lists directly (W_Draw_B, as the latch / fwd_direct)
static inline int nc_small(const etr_lshd_ops *o, const uint8_t *geo, int32_t n) {
    return !o->virt && etr_vkn_ncull_small_run && etr_vkn_ncull_small_run(geo, n);
}
static inline void body(const etr_lshd_ops *o, uint8_t *ctx, const uint8_t *arg, const uint8_t *ent, uint32_t *prog, uint32_t *tog, uint64_t *nd, int fwd) {
    const uint8_t *L = PTR(arg, 0xc0);
    const uint64_t r0 = U64(ent, 8), r1 = U64(ent, 16);
    const uint32_t lo = (uint32_t)(r0 & 0xffff), idx = (uint32_t)(r0 >> 16 & 0x3ffff), sub = (uint32_t)(r0 >> 61);
    if (r1 & 1u << 30) W32(ctx, 0x6b8, U32(PTR(PTR(L, 0), 8 * (int64_t)lo), 0));
    int32_t v;
    if (!(U64(PTR(L, 0xa8), 8 * (int64_t)lo) & 1u << 18)) {
        v = -1;
        if (I32(ctx, 0x6bc) != -1) W32(ctx, 0x410, 0xffffffffu);
    } else {
        const uint8_t *t = PTR(L, 0x2528) + 12 * (int64_t)idx;
        v = I32(t, 0);
        if (sub && v != -1) v = (int32_t)((uint32_t)v + U16(t, 2 + 2 * (int64_t)sub));
        const int32_t cur = I32(ctx, 0x6bc);
        if (cur != v && (v == -1 || cur == -1)) W32(ctx, 0x410, 0xffffffffu);
    }
    W32(ctx, 0x6bc, (uint32_t)v);
    const uint32_t k5 = (uint32_t)(r0 >> 47 & 0x1f);
    const uint8_t *D = k5 <= 3 ? PTR(L, 0x2498 + 24 * (int64_t)k5) + 12 * (int64_t)idx : PTR(PTR(L, 0x24f8), 8 * (int64_t)idx) + 12 * (int64_t)k5 - 0x30;
    const uint32_t word = U32(D, 0), pi = word >> 22, wv = v != -1;
    uint8_t *st = ctx + 0x110;
    if (((*tog ^ wv) & 1) || (*prog & 0xffff) != pi) {
        const uint8_t *P = PTR(PTR(g_base, G_PROGT) + 0x68 * (int64_t)pi, 0x60);
        const uint32_t k = word >> 10 & 0xfff;
        const void *fmt = k && U32(g_base, G_LIM) > k ? (const void *)PTR(PTR(g_base, G_FMT), 8 * (int64_t)k) : NULL;
        o->prog(st, P, fmt, U64(P, 0)); nd[2]++;
        *prog = pi; *tog = wv;
    }
    uint8_t par[16] __attribute__((aligned(8))) = {0};
    const uint16_t h = (uint16_t)sub; memcpy(par + 2, &h, 2);
    W32(par, 4, U16(ent, 4)); W32(par, 8, (uint32_t)(r1 >> 30 & 1)); W32(par, 12, (uint32_t)(r1 >> 44));
    const uint8_t *geo = PTR(PTR(L, 0x2480) + 40 * (int64_t)idx, 8 * (int64_t)sub);
    const int32_t n = (int32_t)(r0 >> 52 & 0xff);
    const uint8_t *P2 = PTR(PTR(g_base, G_PROGT) + 0x68 * (int64_t)(U32(D, 0) >> 22), 0x60);
    const uint32_t s16 = (uint32_t)(r1 >> 14 & 0xffff);
    if (s16 == 0x4000) {
        o->ren(PTR(ctx, 0x6c8), 1);
        o->draw(0, st, D, P2, par, n, geo, U64(P2, 0), 0, 0, 0); nd[0]++;
    } else {
        o->renc(PTR(ctx, 0x6c8), 1, U64(g_base, G_REPB) + ((uint64_t)(s16 & 0x3fff) << 5));
        if (fwd) { o->draw(0, st, D, P2, par, n, geo, U64(P2, 0), 0, 0, 0); nd[0]++; }   // (fwd_direct: W_Draw_B under the condition)
        else if (nc_small(o, geo, n) || nc_site(o, U64(arg, 0x150) + 20u * (s16 & 0x3fff), n)) { o->draw(0, st, D, P2, par, n, geo, U64(P2, 0), 0, 0, 0); nd[0]++; nd[4]++; }   // [cull4] latched
        else { o->draw(1, st, D, P2, par, n, geo, U64(P2, 0), U64(arg, 0x150), 20u * (s16 & 0x3fff), U64(arg, 0x148)); nd[1]++; }
    }
}
void etr_vkn_lshd_run_body(const etr_lshd_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int32_t s, int32_t e, uint64_t *pend_out, int64_t *ring_out) {
    const int li = w % 3, q = w < 3, fwd = g_fwd[w];
    const uint8_t *E = PTR(arg, 0xc8) + k_eoff[li];
    const int32_t cnt = I32(PTR(arg, 0xc8), k_coff[li]);
    uint32_t prog = 0, tog = 0;
    uint64_t nd[5] = {0}, ns = 0;
    if (!q) {
        int64_t i = li == 2 ? s : 0, m = li == 2 ? (s < e ? (int64_t)e - s : 0) : (cnt < 1 ? 0 : cnt);
        for (; m > 0; m--, i++, ns++) body(o, ctx, arg, E + 32 * i, &prog, &tog, nd, fwd);
    } else {
        if (li != 2) { s = 0; e = cnt; }
        else if (s >= 1 && cnt > s) {   // (the record before the chunk is another chunk's model)
            const uint16_t ref = U16(E, 32 * (int64_t)(s - 1) + 8);
            while (U16(E, 32 * (int64_t)s + 8) == ref) { s++; if (s == cnt) break; }
        }
        uint32_t lo_prev = 0xffffffffu;
        uint64_t pend = 0;
        int64_t ring = 0;
        for (int64_t i = s;; i++, ns++) {
            if (i >= e && (i >= cnt || U16(E, 32 * i + 8) != U16(E, 32 * ((int64_t)e - 1) + 8))) break;   // (on over the last model)
            const uint8_t *ent = E + 32 * i;
            const uint64_t r0 = U64(ent, 8);
            const uint32_t lo = (uint32_t)(r0 & 0xffff);
            if (lo != lo_prev) {
                if (pend) o->flush(ctx, ring);
                if (r0 >> 60 & 1) { ring = q_alloc(o); o->reset(PTR(ctx, 0x6c8), 1); q_tab(o, arg, lo, ring); nd[3]++; }
                pend = r0 >> 60 & 1; lo_prev = lo;
            }
            body(o, ctx, arg, ent, &prog, &tog, nd, fwd);
        }
        if (pend_out) { *pend_out = pend; *ring_out = ring; return; }   // (the host test's stand-in of the game's loop: its exit block is the stub's)
        o->ren(PTR(ctx, 0x6c8), 1);
        if (pend) o->flush(ctx, ring);
        if (o != &g_real) return;
        goto count;
    }
    if (pend_out) { *pend_out = 0; *ring_out = 0; return; }
    o->ren(PTR(ctx, 0x6c8), 1);
    if (o != &g_real) return;   // (counted once: not the journal runs of =2)
count:
    if (ns) atomic_fetch_add_explicit(&c_st[ETR_LSC_SURF], ns, RLX);
    if (nd[0]) atomic_fetch_add_explicit(&c_st[ETR_LSC_B], nd[0], RLX);
    if (nd[1]) atomic_fetch_add_explicit(&c_st[ETR_LSC_IND], nd[1], RLX);
    if (nd[2]) atomic_fetch_add_explicit(&c_st[ETR_LSC_PROG], nd[2], RLX);
    if (nd[3]) atomic_fetch_add_explicit(&c_st[ETR_LSC_QUERY], nd[3], RLX);
    if (nd[4]) atomic_fetch_add_explicit(&c_st[ETR_LSC_FULL], nd[4], RLX);
}

void etr_vkn_lshd_run(const etr_lshd_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int32_t s, int32_t e) { etr_vkn_lshd_run_body(o, w, ctx, arg, s, e, NULL, NULL); }

// ---------------------------------------------------------------- the device's hooks under verify: 0x328a7fc, 0x3302870, three cells
typedef void (*f_prog4)(uint8_t *, const uint8_t *, const void *, uint64_t);
typedef void (*f_flush)(uint8_t *, int64_t);
typedef void (*f_cb1)(void *, int);
typedef void (*f_cb2)(void *, int, uint64_t);
static void h_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { if (capturing()) { o_prog(st, P, fmt, x3); return; } ((f_prog4)g_prog_fn)(st, P, fmt, x3); }
static void h_flush(uint8_t *ctx, int64_t ring) { if (capturing()) { o_flush(ctx, ring); return; } ((f_flush)g_flush_fn)(ctx, ring); }
static void s_reset(void *cb, int k) { if (capturing()) { o_reset(cb, k); return; } ((f_cb1)g_next_reset)(cb, k); }
static void s_ren(void *cb, int k) { if (capturing()) { o_ren(cb, k); return; } ((f_cb1)g_next_ren)(cb, k); }
static void s_renc(void *cb, int k, uint64_t a) { if (capturing()) { o_renc(cb, k, a); return; } ((f_cb2)g_next_renc)(cb, k, a); }
static pthread_once_t g_shim_once = PTHREAD_ONCE_INIT;
static _Atomic int g_shims;
static void shim_install(void) {   // the cells are the game's (its NVN loader fills them before any draw): swapped once, the old value chained
    g_next_reset = cell(C_RESET); g_next_ren = cell(C_REN); g_next_renc = cell(C_RENC);
    if (!g_next_reset || !g_next_ren || !g_next_renc) { LOG(RED "[vkn] loop shade: DM_VK_NATIVE_OWNLOOP_SHADE=2: a counter / condition cell is empty: verify off (runs as 1)"); return; }
    __atomic_store_n((void **)(g_base + C_RESET), (void *)s_reset, __ATOMIC_RELEASE);
    __atomic_store_n((void **)(g_base + C_REN), (void *)s_ren, __ATOMIC_RELEASE);
    __atomic_store_n((void **)(g_base + C_RENC), (void *)s_renc, __ATOMIC_RELEASE);
    atomic_store(&g_shims, 1);
}

// ---------------------------------------------------------------- the real callees
typedef void (*o_w)(void *, const void *, const void *, const void *, uint64_t, int32_t, const void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static void r_draw_wrap(int ind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint64_t s0, uint32_t s1, uint64_t s2) {
    if (ind) etr_vkn_wrap_draw_ind(st, rec, P, par, n, geo, x7, s0, s1, s2);
    else etr_vkn_wrap_draw_b(st, rec, P, par, n, geo, x7);
}
static void r_draw_eng(int ind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint64_t s0, uint32_t s1, uint64_t s2) {
    ((o_w)(ind ? g_eng_ind : g_eng_b))(st, rec, P, par, 0, n, geo, x7, s0, s1, s2, 0);
}
static void r_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { ((f_prog4)(g_base + F_PROG))(st, P, fmt, x3); }   // (through 2.2's hook)
static void r_reset(void *cb, int k) { ((f_cb1)cell(C_RESET))(cb, k); }
static void r_ren(void *cb, int k) { ((f_cb1)cell(C_REN))(cb, k); }
static void r_renc(void *cb, int k, uint64_t a) { ((f_cb2)cell(C_RENC))(cb, k, a); }
static void r_flush(uint8_t *ctx, int64_t ring) { ((f_flush)(g_base + F_FLUSH))(ctx, ring); }

// ---------------------------------------------------------------- entry / exit
static ls_v *vget(void) {
    if (!t_v) { t_v = calloc(1, sizeof *t_v); if (t_v) { t_v->ja.bad = t_v->jb.bad = -1; } }
    return t_v;
}
static void jr_reset(ls_jr *j, const uint8_t *lo, int capture, const ls_jr *ref) { j->n = 0; j->lo = lo; j->capture = capture; j->oom = 0; j->ref = ref; j->bad = -1; j->nalloc = j->nfl = j->ntab = 0; }
uint64_t etr_vkn_lshd_entry(uint8_t *ctx, uint8_t *arg, uint32_t w, int32_t s, int32_t e, uint8_t *fsp) {
    ETR_VKN_CALLER_SCOPE();   // [1.1b] called directly at DIRECT=1: the trampoline is the caller
    if (w >= ETR_LS_W) w = 0;
    atomic_fetch_add_explicit(&c_st[w], 1, RLX);
    if (w < 3) { const uint8_t *d = PTR(g_base, G_DBG); if (d && U32(d, 8)) { atomic_fetch_add_explicit(&c_st[ETR_LSC_GAME], 1, RLX); return 1; } }   // (its debug print)
    if (g_mode == 2 && g_vok) {
        pthread_once(&g_shim_once, shim_install);
        ls_v *v = atomic_load_explicit(&g_shims, RLX) ? vget() : NULL;
        if (v && !v->active) {
            memcpy(v->c1, ctx, CTXB); memcpy(v->c2, ctx, CTXB);
            jr_reset(&v->ja, v->c1, 0, NULL);
            t_sink = &v->ja; etr_vkn_lshd_run(&k_jops, (int)w, v->c1, arg, s, e); t_sink = NULL;
            if (!v->ja.oom) {
                jr_reset(&v->jb, v->c2, 1, &v->ja);
                v->real = ctx; v->arg = arg; v->w = (int)w; v->s = s; v->e = e; v->fsp = fsp; v->active = 1;
                v->f80 = U64(fsp, 0x80); v->f88 = U64(fsp, 0x88);
                W64(fsp, 0x80, P2U(v->c2 + 0x6c8)); W64(fsp, 0x88, P2U(v->c2 + 0x110));   // the frame's command-buffer / st slots -> the copy
                t_sink = &v->jb;
                return P2U(v->c2);   // the trampoline: x25 = the copy, the game's loop from its head
            }
        }
        atomic_fetch_add_explicit(&c_st[ETR_LSC_SKIP], 1, RLX);
    }
    etr_vkn_lshd_run(&g_real, (int)w, ctx, arg, s, e);
    return 0;
}
uint64_t etr_vkn_lshd_exit(uint8_t *x25, uint32_t w, uint64_t x27, uint64_t x28, uint8_t *fsp) {
    ETR_VKN_CALLER_SCOPE();
    if (w >= ETR_LS_W) w = 0;
    const int li = (int)w % 3, q = w < 3;
    const uint64_t pend = q ? U64(fsp, k_pend[li]) : 0, ring = li == 2 ? x28 : x27;
    ls_v *v = t_v;
    if (!v || !v->active || x25 != v->c2) {   // the game's loop ran for real (its debug print): its exit block
        g_real.ren(PTR(x25, 0x6c8), 1);
        if (pend) g_real.flush(x25, (int64_t)ring);
        return P2U(x25);
    }
    o_ren(PTR(x25, 0x6c8), 1);   // (the game's exit block, which the stub replaced, into its journal)
    if (pend) o_flush(x25, (int64_t)ring);
    t_sink = NULL; v->active = 0;
    W64(fsp, 0x80, v->f80); W64(fsp, 0x88, v->f88);
    const int jbad = v->jb.n != v->ja.n || v->jb.bad >= 0 || (int)w != v->w;
    int cbad = -1, tbad = 0;
    for (int k = 0; k < CTXB; k++) if (v->c1[k] != v->c2[k]) { cbad = k; break; }
    for (uint32_t k = 0; k < v->ja.ntab && k < TABN; k++) {   // the model table: the last slot of each model, by order
        int last = 1;
        for (uint32_t m = k + 1; m < v->ja.ntab && m < TABN; m++) if (v->ja.tab_lo[m] == v->ja.tab_lo[k]) last = 0;
        if (!last) continue;
        const uint64_t ord = v->ja.tab_v[k] & ~FAKE;
        if (ord >= v->jb.nfl || ord >= RINGN || U64(PTR(v->arg, 0x118), 0x201f8 + 8 * (int64_t)v->ja.tab_lo[k]) != (uint64_t)v->jb.real[ord]) tbad = 1;
    }
    atomic_fetch_add_explicit(&c_st[ETR_LSC_CMP], 1, RLX);
    if (jbad) atomic_fetch_add_explicit(&c_st[ETR_LSC_JBAD], 1, RLX);
    if (cbad >= 0) atomic_fetch_add_explicit(&c_st[ETR_LSC_CBAD], 1, RLX);
    if (tbad) atomic_fetch_add_explicit(&c_st[ETR_LSC_TBAD], 1, RLX);
    if ((jbad || cbad >= 0 || tbad) && atomic_fetch_add(&g_told, 1) < 8) {
        LOG(RED "[vkn] loop shade verify: loop %s [%d, %d): %s%s%s (ours %u calls, the game's %u; exit of %s)", k_wn[v->w], v->s, v->e, jbad ? "journal differs " : "",
            cbad >= 0 ? "context differs " : "", tbad ? "model table differs" : "", v->ja.n, v->jb.n, k_wn[w]);
        if (v->jb.bad >= 0) {
            const ls_je *x = (uint32_t)v->jb.bad < v->ja.n ? &v->ja.e[v->jb.bad] : NULL, *y = &v->jb.badv;
            LOG(RED "[vkn] loop shade verify: call %lld: ours kind %u %llx %llx %llx %llx %llx %llx; the game's kind %u %llx %llx %llx %llx %llx %llx", (long long)v->jb.bad,
                x ? x->kind : 0, x ? (unsigned long long)x->a[0] : 0, x ? (unsigned long long)x->a[1] : 0, x ? (unsigned long long)x->a[2] : 0, x ? (unsigned long long)x->a[3] : 0,
                x ? (unsigned long long)x->a[7] : 0, x ? (unsigned long long)x->a[9] : 0, y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1], (unsigned long long)y->a[2],
                (unsigned long long)y->a[3], (unsigned long long)y->a[7], (unsigned long long)y->a[9]);
        }
        if (cbad >= 0) LOG(RED "[vkn] loop shade verify: first context byte apart ctx+%#x: ours %02x the game's %02x", cbad, v->c1[cbad], v->c2[cbad]);
    }
    etr_vkn_lshd_run(&g_real, v->w, v->real, v->arg, v->s, v->e);   // ours draws
    return P2U(v->real);
}

// ---------------------------------------------------------------- trampolines (aarch64 words; built on any host for the tests)
static uint32_t ldrlit(int rt, int64_t delta) { return 0x58000000u | ((uint32_t)(delta / 4) & 0x7ffff) << 5 | (unsigned)rt; }
static uint32_t bcond(int cond, int64_t delta) { return 0x54000000u | ((uint32_t)(delta / 4) & 0x7ffff) << 5 | (unsigned)cond; }
static uint32_t cbz(int rt, int64_t delta) { return 0xb4000000u | ((uint32_t)(delta / 4) & 0x7ffff) << 5 | (unsigned)rt; }
enum { SUB60 = 0xd10183ff, ADD60 = 0x910183ff, STPFP = 0xa9007bfd, LDPFP = 0xa9407bfd, BLR16 = 0xd63f0200, BR16 = 0xd61f0200,
       MOVZ22 = 0x52800316, MOVK22 = 0x72a00216 };   // movz w22, #0x18; movk w22, #0x10, lsl #16 (the function's w22 = 0x100018)
static const uint32_t k_save[4] = {0xa90127e8, 0xa9022fea, 0xa90337ec, 0xa9043fee}, k_load[4] = {0xa94127e8, 0xa9422fea, 0xa94337ec, 0xa9443fee};   // x8..x15 at sp+0x10
// heads [TW words each] then exits [XW each]; off[0..5] heads, [6..11] exits
int etr_vkn_lshd_build(uint32_t *t, uint64_t at, uint64_t base, uint64_t stub_entry, uint64_t stub_exit, uint32_t off[12]) {
    (void)at;
    for (int w = 0; w < ETR_LS_W; w++) {
        uint32_t *p = t + TW * w; int n = 0;
        off[w] = (uint32_t)(TW * w);
        p[n++] = SUB60; p[n++] = STPFP; for (int k = 0; k < 4; k++) p[n++] = k_save[k];
        p[n++] = 0xaa1903e0; p[n++] = 0xf85e83a1; p[n++] = 0x52800002u | (unsigned)w << 5;   // mov x0, x25; ldur x1, [x29, #-0x18]; mov w2, #w
        p[n++] = 0x2a0803e3; p[n++] = 0x2a0903e4; p[n++] = 0x910183e5;                       // mov w3, w8; mov w4, w9; add x5, sp, #0x60
        const int l_stub = n++; p[n++] = BLR16;
        for (int k = 0; k < 4; k++) p[n++] = k_load[k];
        p[n++] = LDPFP; p[n++] = ADD60;
        const int l_cbz = n++;                                                               // cbz x0, done
        p[n++] = 0xf100041f; const int l_beq = n++;                                          // cmp x0, #1; b.eq orig
        p[n++] = 0xaa0003f9;                                                                 // mov x25, x0 (=2: the copy)
        const int l_orig = n; for (int k = 0; k < 4; k++) p[n++] = k_head_w[w][k];          // orig: the head's words, then on in the game's loop
        const int l_h16 = n++; p[n++] = BR16;
        const int l_done = n; p[n++] = MOVZ22; p[n++] = MOVK22;
        const int l_cont = n++; p[n++] = BR16;
        p[l_cbz] = cbz(0, 4 * (int64_t)(l_done - l_cbz)); p[l_beq] = bcond(0, 4 * (int64_t)(l_orig - l_beq));
        n = (n + 1) & ~1;
        const uint64_t lits[3] = {stub_entry, base + k_head[w] + 16, base + k_cont[w % 3]}; const int at_l[3] = {l_stub, l_h16, l_cont};
        for (int k = 0; k < 3; k++) { p[at_l[k]] = ldrlit(16, 4 * (int64_t)(n - at_l[k])); p[n++] = (uint32_t)lits[k]; p[n++] = (uint32_t)(lits[k] >> 32); }
    }
    for (int w = 0; w < ETR_LS_W; w++) {
        uint32_t *p = t + TW * ETR_LS_W + XW * w; int n = 0;
        off[6 + w] = (uint32_t)(TW * ETR_LS_W + XW * w);
        p[n++] = SUB60; p[n++] = STPFP;
        p[n++] = 0xaa1903e0; p[n++] = 0x52800001u | (unsigned)w << 5; p[n++] = 0xaa1b03e2; p[n++] = 0xaa1c03e3; p[n++] = 0x910183e4;   // x0 = x25, w1 = w, x2 = x27, x3 = x28, x4 = sp
        const int l_stub = n++; p[n++] = BLR16;
        p[n++] = 0xaa0003f9;                                                                 // mov x25, x0
        p[n++] = LDPFP; p[n++] = ADD60; p[n++] = MOVZ22; p[n++] = MOVK22;
        const int l_cont = n++; p[n++] = BR16;
        n = (n + 1) & ~1;
        const uint64_t lits[2] = {stub_exit, base + k_cont[w % 3]}; const int at_l[2] = {l_stub, l_cont};
        for (int k = 0; k < 2; k++) { p[at_l[k]] = ldrlit(16, 4 * (int64_t)(n - at_l[k])); p[n++] = (uint32_t)lits[k]; p[n++] = (uint32_t)(lits[k] >> 32); }
    }
    return TW * ETR_LS_W + XW * ETR_LS_W;
}

// ---------------------------------------------------------------- install, census, tests
int etr_vkn_lshd_mode(void) { return g_on ? g_mode : 0; }
void etr_vkn_lshd_stats(uint64_t out[ETR_LSC_N]) { for (int k = 0; k < ETR_LSC_N; k++) out[k] = atomic_load_explicit(&c_st[k], RLX); }
void etr_vkn_lshd_test_fwd(int on) { for (int w = 0; w < ETR_LS_W; w++) g_fwd[w] = on; }
void etr_vkn_lshd_test_set(uint8_t *base, int mode, const etr_lshd_ops *real) {
    g_base = base; g_mode = mode; g_on = 1; g_vok = mode == 2;
    if (real) { g_real = *real; g_real.virt = 0; }
    static pthread_once_t fresh = PTHREAD_ONCE_INIT; g_shim_once = fresh; atomic_store(&g_shims, 0);
}
static int patch(uint64_t off, const uint32_t *w, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] loop shade: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, w, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] loop shade: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
static void *host_stub(void *fn) { return etr_vkn_direct_hook ? etr_vkn_direct_hook(fn) : etr_vkn_stack_stub(fn); }
static void jump4(uint32_t w[4], const void *to) { const uint64_t a = P2U(to); w[0] = 0x58000050; w[1] = BR16; w[2] = (uint32_t)a; w[3] = (uint32_t)(a >> 32); }
int etr_vkn_lshd_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_on) return 0;
    const char *ev = getenv("DM_VK_NATIVE_OWNLOOP_SHADE");
    int m = ev && *ev ? (int)strtol(ev, NULL, 0) : 1;
    if (m < 0 || m > 2) { LOG(RED "[vkn] DM_VK_NATIVE_OWNLOOP_SHADE=%s: not 0 / 1 / 2: running 1", ev); m = 1; }
    g_base = base; g_mode = m; g_on = 1;
    if (!m) { LOG("[vkn] loop shade (2.4): DM_VK_NATIVE_OWNLOOP_SHADE=0: the engine's six surface loops of the shading pass run"); return 0; }
    if (!base || size < IMG_MIN || text_end < k_head[ETR_LS_L3N] + 16) { LOG(RED "[vkn] loop shade: main image too small: off"); g_mode = 0; return -1; }
    for (int w = 0; w < ETR_LS_W; w++) {
        uint32_t xw[4]; memcpy(xw, k_exit_w, 16); if (w == ETR_LS_L1N) xw[2] = k_exit_w1n;
        if (memcmp(base + k_head[w], k_head_w[w], 16) || (m == 2 && memcmp(base + k_exit[w], xw, 16))) {
            LOG(RED "[vkn] loop shade: loop %s at main+%#x / its exit main+%#x is not the expected build: off", k_wn[w], k_head[w], k_exit[w]); g_mode = 0; return -1;
        }
    }
    int nfwd = 0;
    for (int w = 0; w < ETR_LS_W; w++) {   // [2.4b] the loader's fwd_direct (applied before us) or the image's call
        uint32_t wd; memcpy(&wd, base + k_ind_site[w], 4);
        const int64_t t = (wd & 0xfc000000u) == 0x94000000u ? (int64_t)k_ind_site[w] + 4 * (((int64_t)(wd & 0x03ffffffu) ^ 0x02000000) - 0x02000000) : -1;
        if (t == F_B) { g_fwd[w] = 1; nfwd++; }
        else if (t != F_IND) { LOG(RED "[vkn] loop shade: loop %s: the call at main+%#x (%08x) is neither W_DrawInd nor W_Draw_B: off", k_wn[w], k_ind_site[w], wd); g_mode = 0; return -1; }
    }
    const int wrap = etr_vkn_wrap_hooked && etr_vkn_wrap_draw_b && etr_vkn_wrap_draw_ind && etr_vkn_wrap_hooked();
    g_eng_b = base + F_B; g_eng_ind = base + F_IND;
    g_real = (etr_lshd_ops){wrap ? r_draw_wrap : r_draw_eng, r_prog, r_reset, r_ren, r_renc, r_flush, 0};
    if (m == 2 && !wrap) { LOG(RED "[vkn] loop shade: DM_VK_NATIVE_OWNLOOP_SHADE=2 needs the 2.1 hooks (DM_VK_NATIVE_WRAP=1 / 2) to catch the game's draws: running 1"); m = g_mode = 1; }
    if (m == 2 && memcmp(base + F_FLUSH, k_flush_w, 16)) { LOG(RED "[vkn] loop shade: the query end main+%#x is not the expected build: running 1", F_FLUSH); m = g_mode = 1; }
    const int own_prog = m == 2 && !memcmp(base + F_PROG, k_prog_w, 16);   // (else 2.2's / 2.3's hook is there: both ask etr_vkn_lshd_cap_prog)
    uint32_t *t = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *se = host_stub((void *)etr_vkn_lshd_entry), *sx = host_stub((void *)etr_vkn_lshd_exit);
    void *sf = m == 2 ? host_stub((void *)h_flush) : NULL, *sp = own_prog ? host_stub((void *)h_prog) : NULL;
    if (t == MAP_FAILED || !se || !sx || (m == 2 && !sf) || (own_prog && !sp)) { LOG(RED "[vkn] loop shade: no trampoline page / host-stack stub: off"); g_mode = 0; return -1; }
    uint32_t off[12];
    const int nw = etr_vkn_lshd_build(t, P2U(t), P2U(base), P2U(se), P2U(sx), off);
    uint32_t *tf = t + nw + 8, *tp = tf + 16;   // =2: the originals of 0x3302870 (its adrp re-made as a literal) and 0x328a7fc
    {
        const uint64_t pg = P2U(base) + 0x788a000, rest = P2U(base + F_FLUSH + 16);
        memcpy(tf, k_flush_w, 12); tf[3] = ldrlit(9, 4 * 5); tf[4] = ldrlit(16, 4 * 6); tf[5] = BR16; tf[6] = 0xd503201f;   // ..; ldr x9, =page; ldr x16, =rest; br x16; nop
        tf[8] = (uint32_t)pg; tf[9] = (uint32_t)(pg >> 32); tf[10] = (uint32_t)rest; tf[11] = (uint32_t)(rest >> 32);   // (tf+8: 8-aligned)
        const uint64_t c = P2U(base + F_PROG + 16);
        memcpy(tp, k_prog_w, 16); tp[4] = 0x58000050; tp[5] = BR16; tp[6] = (uint32_t)c; tp[7] = (uint32_t)(c >> 32);
    }
    if (mprotect(t, 8192, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] loop shade: trampoline mprotect errno %d: off", errno); g_mode = 0; return -1; }
    __builtin___clear_cache((char *)t, (char *)(tp + 8));
    g_vok = m == 2;
    g_flush_fn = tf; g_prog_fn = tp;
#if defined(__aarch64__) && defined(__ELF__)
    uint32_t wj[4];
    if (m == 2) {
        jump4(wj, sf); if (patch(F_FLUSH, wj, 4)) die("[vkn] loop shade: the query-end hook failed half way");
        if (own_prog) { jump4(wj, sp); if (patch(F_PROG, wj, 4)) die("[vkn] loop shade: the bind hook failed half way"); }
        for (int w = 0; w < ETR_LS_W; w++) { jump4(wj, t + off[6 + w]); if (patch(k_exit[w], wj, 4)) die("[vkn] loop shade: an exit patch failed half way"); }
    }
    for (int w = 0; w < ETR_LS_W; w++) { jump4(wj, t + off[w]); if (patch(k_head[w], wj, 4)) die("[vkn] loop shade: a loop head patch failed half way"); }
#else
    (void)patch; (void)jump4;
#endif
    LOG("[vkn] loop shade (2.4): DM_VK_NATIVE_OWNLOOP_SHADE=%d: the shading loops L1 / L2 / L3 (Q main+%#x +%#x +%#x, N +%#x +%#x +%#x) of RB_DrawModelSurfaces run ours "
        "(%s, L3 chunks: the range code's / PARREC's; the indirect draws: %s)%s", m, k_head[0], k_head[1], k_head[2], k_head[3], k_head[4], k_head[5],
        wrap ? "W_Draw_B / W_DrawInd = the 2.1 twins, called directly" : "W_Draw_B / W_DrawInd = the engine's (DM_VK_NATIVE_WRAP=0)",
        nfwd == ETR_LS_W ? "W_Draw_B as the loader's fwd_direct made them" : nfwd ? "fwd_direct in part" : "W_DrawInd, the game's records",
        m == 2 ? "; verify: ours on a copy, the game's loop in place on a second copy (its draws / binds / query ends / counter and condition calls journalled and "
                 "swallowed, its ring slots real), compared at its exit, then ours for real" : "");
    return 0;
}
void etr_vkn_lshd_census(void) {
    if (!g_on || !g_mode) return;
    static uint64_t last[ETR_LSC_N], pf;
    uint64_t s[ETR_LSC_N]; etr_vkn_lshd_stats(s);
    if (!memcmp(s, last, sizeof s)) return;
    uint64_t d[ETR_LSC_N]; for (int k = 0; k < ETR_LSC_N; k++) d[k] = s[k] - last[k];
    memcpy(last, s, sizeof s);
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0; const double df = f > pf ? (double)(f - pf) : 1.0; pf = f;
    const int red = d[ETR_LSC_JBAD] || d[ETR_LSC_CBAD] || d[ETR_LSC_TBAD];
    LOG("%s[vkn] loop shade (2.4)/10s: DM_VK_NATIVE_OWNLOOP_SHADE=%d: loop calls a frame L1Q %.2f L2Q %.2f L3Q %.2f L1N %.2f L2N %.2f L3N %.2f, surfaces %.0f a frame "
        "(W_Draw_B %.0f, of them the cull's safety latch %.0f, W_DrawInd %.0f), program binds %.1f, model queries %.1f, the game's loop (debug print) %llu; verify: compared %llu, journal apart %llu, "
        "context apart %llu, model table apart %llu, skipped %llu", red ? RED : "", g_mode, (double)d[0] / df, (double)d[1] / df, (double)d[2] / df, (double)d[3] / df,
        (double)d[4] / df, (double)d[5] / df, (double)d[ETR_LSC_SURF] / df, (double)d[ETR_LSC_B] / df, (double)d[ETR_LSC_FULL] / df, (double)d[ETR_LSC_IND] / df, (double)d[ETR_LSC_PROG] / df,
        (double)d[ETR_LSC_QUERY] / df, (unsigned long long)d[ETR_LSC_GAME], (unsigned long long)d[ETR_LSC_CMP], (unsigned long long)d[ETR_LSC_JBAD],
        (unsigned long long)d[ETR_LSC_CBAD], (unsigned long long)d[ETR_LSC_TBAD], (unsigned long long)d[ETR_LSC_SKIP]);
}
#endif
