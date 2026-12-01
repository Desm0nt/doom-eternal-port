// [ETERNAL route B 2.1 27.11] The C twins of the engine's five draw wrappers: one call of ours per draw. What and why:
// hle_etr_vkn_wrap.h; the proof: dm/host/tests/etr_vkn_wrap_ref.py runs the GAME'S code of each wrapper in unicorn on generated
// contexts, etr_vkn_wrap_test.c replays those fixtures against the twins (journal of NVN calls + every byte written). main = main.raw
// of update v983040. st = ctx+0x110 (the state block the wrappers get; ETR-MAP-2 2), cb = [st+0x5b8].
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "hle_etr_vkn_draw.h"
#include "hle_etr_vkn_rec_ops.h"   // [dl 28.11] etr_vkn_ops_ctx (DIRECTDRAW=2)
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_wrap.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));                          // hle_etr_vkn_direct.c [1.1]
void etr_vkn_draw_wrapped(void *nvn_cb, const etr_vkn_wdraw *d) __attribute__((weak));  // hle_etr_vkn_draw.c
void *etr_vkn_draw_native_fn(const char *name) __attribute__((weak));                   // hle_etr_vkn_draw.c
// [dl 28.11] DM_VK_NATIVE_DIRECTDRAW: the draws of B / C / Ind straight into our recording (hle_etr_vkn_draw.h), their BindUniformBuffers
// into the binding table of hle_etr_vkn_rec_ops.c - one context lookup a wrapper call instead of one a table call / a draw
int etr_vkn_draw_direct_open(void *nvn_cb, etr_vkn_ddraw *h) __attribute__((weak));
void etr_vkn_draw_direct(const etr_vkn_ddraw *h, const etr_vkn_wdraw *d) __attribute__((weak));
int etr_vkn_draw_direct_same(void *nvn_cb, const etr_vkn_ddraw *h) __attribute__((weak));
int etr_vkn_ops_bind_ubos_rec(void *rec, int st, int first, int n, const void *rg) __attribute__((weak));
void *etr_vkn_ops_native_fn(const char *name) __attribute__((weak));
const etr_vkn_ops_ctx *etr_vkn_ops_state(int ctx) __attribute__((weak));

enum { A_DRAW_A = 0x328abd4, A_DRAW_B = 0x328b0d0, A_DRAW_C = 0x328b4c0, A_DRAWIND = 0x328b898, A_DRAWIND2 = 0x328bb84 };
enum { G_O58 = 0x7658128, G_O71 = 0x7671370, G_NP0 = 0x65cc050, G_POOLTAB = 0x78e4518, IMG_MIN = 0x78e4518 + 8 * 65536 };
static const uint32_t k_site[ETR_WR_N] = {A_DRAW_A, A_DRAW_B, A_DRAW_C, A_DRAWIND, A_DRAWIND2};
static const char *const k_wname[ETR_WR_N] = {"W_Draw_A", "W_Draw_B", "W_Draw_C", "W_DrawInd", "W_DrawInd2"};
static const uint32_t k_words[ETR_WR_N][4] = {   // the first 4 instructions (stp / str / mov / sub / add: position independent)
    {0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10243ff, 0xfd0013e8, 0xa9037bfd, 0x9100c3fd}, {0xd10243ff, 0x6d0223e9, 0xa9037bfd, 0x9100c3fd},
    {0xd10203ff, 0xfd000be8, 0xa9027bfd, 0x910083fd}, {0xa9bc7bfd, 0xa9015ff8, 0x910003fd, 0xa90257f6}};
// the game's NVN table cells the twins use (getters inline; the rest called through the cell, or the one call)
enum { C_GBA, C_STRIDE, C_UBU, C_VBS, C_UBOS, C_PROG, C_DRAW, C_DRAWI, C_VATTR, C_VSTREAM, C_N };
static const uint32_t k_cell[C_N] = {0x76af1c0, 0x76afcc8, 0x76afff0, 0x76afdb8, 0x76afdc8, 0x76afda8, 0x76afe60, 0x76afe88, 0x76afd98, 0x76afda0};
static const char *const k_nat_name[4] = {"nvnCommandBufferUpdateUniformBuffer", "nvnCommandBufferBindVertexBuffers", "nvnCommandBufferDrawElements",
                                          "nvnCommandBufferDrawElementsIndirect"};

typedef void (*f_ubu)(void *, uint64_t, uint64_t, int64_t, uint64_t, const void *);
typedef void (*f_vbs)(void *, int, int, const void *);
typedef void (*f_ubos)(void *, int, int, int, const void *);
typedef void (*f_prog)(void *, const void *, int);
typedef void (*f_draw)(void *, int, int, int, uint64_t);
typedef void (*f_drawi)(void *, int, int, uint64_t, uint64_t);
typedef void (*f_vst)(void *, int, const void *);
typedef uint64_t (*f_gba)(const void *);
typedef int64_t (*f_stride)(const void *);
typedef void (*f_glstate)(void *, uint64_t, uint64_t);
typedef void (*f_vb2)(void *, const void *, uint32_t);
typedef void (*o_a)(void *, const void *, const void *, uint64_t, const void *);
typedef void (*o_b)(void *, const void *, const void *, const void *, uint64_t, int32_t, const void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef void (*o_i2)(void *, const void *, const void *, uint64_t, int32_t, uint64_t, uint64_t, const void *);

static uint8_t *g_base;
static int g_mode, g_on, g_hooks, g_dd = 1;   // [dl 28.11] g_dd: DM_VK_NATIVE_DIRECTDRAW
static void *g_nat_ubos;                      // [dl 28.11] hle_etr_vkn_rec_ops.c's BindUniformBuffers (the cell must hold it)
static void *g_orig[ETR_WR_N], *g_eng[2], *g_nat[4];

// ---------------------------------------------------------------- memory
static inline uint64_t U64(const void *p, size_t o) { uint64_t v; memcpy(&v, (const uint8_t *)p + o, 8); return v; }
static inline uint32_t U32(const void *p, size_t o) { uint32_t v; memcpy(&v, (const uint8_t *)p + o, 4); return v; }
static inline int32_t I32(const void *p, size_t o) { return (int32_t)U32(p, o); }
static inline uint16_t U16(const void *p, size_t o) { uint16_t v; memcpy(&v, (const uint8_t *)p + o, 2); return v; }
static inline uint8_t U8(const void *p, size_t o) { return ((const uint8_t *)p)[o]; }
static inline void *PTR(const void *p, size_t o) { return (void *)(uintptr_t)U64(p, o); }
static inline void W64(void *p, int64_t o, uint64_t v) { memcpy((uint8_t *)p + o, &v, 8); }
static inline void W32(void *p, size_t o, uint32_t v) { memcpy((uint8_t *)p + o, &v, 4); }
static inline void W16(void *p, size_t o, uint16_t v) { memcpy((uint8_t *)p + o, &v, 2); }
static inline void W8(void *p, size_t o, uint8_t v) { ((uint8_t *)p)[o] = v; }
static inline void *cell(int k) { return __atomic_load_n((void **)(g_base + k_cell[k]), __ATOMIC_RELAXED); }

// ---------------------------------------------------------------- per-thread counters (no shared cache line on the draw path)
typedef struct wr_tl { _Atomic uint64_t c[ETR_WRC_N]; struct wr_tl *next; } wr_tl;
static _Atomic(wr_tl *) g_tl;
// [5.15е 1.12] the draw path's thread-locals in one block (one TLSDESC call a function: WTLS at its top - each __thread variable of a
// dlopen'ed library is its own call to bionic's resolver)
struct wr_jrn;
typedef struct { wr_tl *tl; struct wr_jrn *j; } wr_w;
static __thread wr_w t_w;
#define WTLS wr_w *const W __attribute__((unused)) = &t_w
#define t_tl (W->tl)
#define t_j (W->j)
static wr_tl *tl_new(void) {
    WTLS;   // [5.15е]
    wr_tl *t = calloc(1, sizeof *t);
    if (!t) { static wr_tl spare; return &spare; }   // (never; the counters are only counters)
    wr_tl *h = atomic_load(&g_tl);
    do t->next = h; while (!atomic_compare_exchange_weak(&g_tl, &h, t));
    return t_tl = t;
}
static inline void TC(int k, uint64_t v) { WTLS; wr_tl *t = t_tl ? t_tl : tl_new(); atomic_store_explicit(&t->c[k], atomic_load_explicit(&t->c[k], RLX) + v, RLX); }
void etr_vkn_wrap_stats(uint64_t out[ETR_WRC_N]) {
    memset(out, 0, sizeof(uint64_t) * ETR_WRC_N);
    for (wr_tl *t = atomic_load(&g_tl); t; t = t->next) for (int k = 0; k < ETR_WRC_N; k++) out[k] += atomic_load_explicit(&t->c[k], RLX);
}

// ---------------------------------------------------------------- the verify journal (DM_VK_NATIVE_WRAP=2)
enum { J_UBU = 1, J_VBS, J_UBOS, J_PROG, J_DRAW, J_DRAWI, J_VATTR, J_VSTREAM, J_MAX = 768, CTXB = 0x9a0 };
typedef struct { int kind; uint64_t a[6], h; } wr_je;
typedef struct wr_jrn { wr_je e[J_MAX]; int n; const uint8_t *lo; int swallow; } wr_jrn;
static void *g_next[C_N];   // what the shimmed cells held
static uint64_t fnv(const void *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p;
    for (uint64_t i = 0; b && i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}
static inline uint64_t nrm(const wr_jrn *j, uint64_t v) { return v >= (uint64_t)(uintptr_t)j->lo && v < (uint64_t)(uintptr_t)j->lo + CTXB ? 0xF000000000000000ull | (v - (uint64_t)(uintptr_t)j->lo) : v; }
static void jl(int kind, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t h) {
    WTLS;   // [5.15е]
    wr_jrn *j = t_j;
    if (j->n < J_MAX) { wr_je *e = &j->e[j->n]; e->kind = kind; e->a[0] = nrm(j, a0); e->a[1] = nrm(j, a1); e->a[2] = nrm(j, a2); e->a[3] = nrm(j, a3); e->a[4] = nrm(j, a4); e->a[5] = 0; e->h = h; }
    j->n++;
}
#define P2U(p) ((uint64_t)(uintptr_t)(p))
static void s_ubu(void *cb, uint64_t b, uint64_t s, int64_t o, uint64_t n, const void *d) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_UBU, P2U(cb), b, s, (uint64_t)o, n, n <= 4096 ? fnv(d, n) : 0); if (t_j->swallow) return; }
    ((f_ubu)g_next[C_UBU])(cb, b, s, o, n, d);
}
static void s_vbs(void *cb, int f, int n, const void *r) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_VBS, P2U(cb), (uint32_t)f, (uint32_t)n, 0, 0, n >= 0 && n < 64 ? fnv(r, 16u * (unsigned)n) : 0); if (t_j->swallow) return; }
    ((f_vbs)g_next[C_VBS])(cb, f, n, r);
}
static void s_ubos(void *cb, int st, int f, int n, const void *r) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_UBOS, P2U(cb), (uint32_t)st, (uint32_t)f, (uint32_t)n, 0, n >= 0 && n < 64 ? fnv(r, 16u * (unsigned)n) : 0); if (t_j->swallow) return; }
    ((f_ubos)g_next[C_UBOS])(cb, st, f, n, r);
}
static void s_prog(void *cb, const void *p, int s) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_PROG, P2U(cb), P2U(p), (uint32_t)s, 0, 0, 0); if (t_j->swallow) return; }
    ((f_prog)g_next[C_PROG])(cb, p, s);
}
static void s_draw(void *cb, int pr, int it, int n, uint64_t ib) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_DRAW, P2U(cb), (uint32_t)pr, (uint32_t)it, (uint32_t)n, ib, 0); if (t_j->swallow) return; }
    ((f_draw)g_next[C_DRAW])(cb, pr, it, n, ib);
}
static void s_drawi(void *cb, int pr, int it, uint64_t ib, uint64_t ind) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_DRAWI, P2U(cb), (uint32_t)pr, (uint32_t)it, ib, ind, 0); if (t_j->swallow) return; }
    ((f_drawi)g_next[C_DRAWI])(cb, pr, it, ib, ind);
}
static void s_vattr(void *cb, int n, const void *s) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_VATTR, P2U(cb), (uint32_t)n, 0, 0, 0, n >= 0 && n < 64 ? fnv(s, 4u * (unsigned)n) : 0); if (t_j->swallow) return; }
    ((f_vst)g_next[C_VATTR])(cb, n, s);
}
static void s_vstream(void *cb, int n, const void *s) {
    WTLS;   // [5.15е]
    if (t_j) { jl(J_VSTREAM, P2U(cb), (uint32_t)n, 0, 0, 0, n >= 0 && n < 64 ? fnv(s, 8u * (unsigned)n) : 0); if (t_j->swallow) return; }
    ((f_vst)g_next[C_VSTREAM])(cb, n, s);
}
static void *const k_shim[C_N] = {NULL, NULL, (void *)s_ubu, (void *)s_vbs, (void *)s_ubos, (void *)s_prog, (void *)s_draw, (void *)s_drawi, (void *)s_vattr, (void *)s_vstream};
static pthread_once_t g_shim_once = PTHREAD_ONCE_INIT;
static _Atomic int g_shims;
static void shim_install(void) {   // the cells are the game's (filled by its NVN loader before any draw): swapped once, atomically per cell
    for (int k = 0; k < C_N; k++) if (k_shim[k]) {
        void *old = cell(k);
        g_next[k] = old;
        if (!old) { LOG(RED "[vkn] wrap: DM_VK_NATIVE_WRAP=2: the NVN cell main+%#x is empty: verify off", k_cell[k]); return; }
    }
    for (int k = 0; k < C_N; k++) if (k_shim[k]) __atomic_store_n((void **)(g_base + k_cell[k]), k_shim[k], __ATOMIC_RELEASE);
    atomic_store(&g_shims, 1);
    LOG("[vkn] wrap: DM_VK_NATIVE_WRAP=2: journal shims in the game's NVN cells of UpdateUniformBuffer, BindVertexBuffers, BindUniformBuffers, BindProgram, DrawElements(Indirect), BindVertex{Attrib,Stream}State");
}
// what a call through cell k reaches (past our own shim)
static inline void *eff(int k) { void *v = cell(k); return k_shim[k] && v == k_shim[k] ? g_next[k] : v; }

// ---------------------------------------------------------------- the getters (inline; checked against the cells at =2)
static inline uint64_t gba_idx(unsigned idx) {
    WTLS;   // [5.15е]
    const uint8_t *pool = PTR(g_base, G_POOLTAB + 8 * (uint64_t)idx);
    const uint64_t v = U64(pool, 8);   // pool_t.mem (nvn_obj.h): hle_nvn.c and hle_etr_vkn_make.c f_paddr both return it
    if (__builtin_expect(t_j != NULL, 0) && !t_j->swallow && ((f_gba)cell(C_GBA))(pool) != v) TC(ETR_WRC_GBAD, 1);
    return v;
}
static inline int64_t stride(const uint8_t *vs) {
    WTLS;   // [5.15е]
    const int64_t v = (int64_t)U32(vs, 0);   // vs_st.stride (nvn_obj.h), as both GetStride functions return it
    if (__builtin_expect(t_j != NULL, 0) && !t_j->swallow && ((f_stride)cell(C_STRIDE))(vs) != v) TC(ETR_WRC_GBAD, 1);
    return v;
}
static inline int np0_set(void) { const uint32_t *p = PTR(g_base, G_NP0); return p && *p; }

// ---------------------------------------------------------------- the twins
// W_BindUBOs 0x328ae24: the skinning block of vertex slot 2, BindUniformBuffers(VERTEX, 0, 3) and, with fragment blocks, (FRAGMENT, 0, 2)
static _Atomic uint32_t g_dd_told;
static void dd_bad(const char *what) {
    TC(ETR_WRC_DDBAD, 1);
    if (atomic_fetch_add(&g_dd_told, 1) < 4) LOG(RED "[vkn] wrap direct [dl] verify: %s", what);
}
// [dl 28.11] BindUniformBuffers straight into the table of the recording h holds (=2: then through the cell too, the table compared)
static void dd_ubos(const etr_vkn_ddraw *h, void *cb, int stage, int n, const void *rg) {
    if (etr_vkn_ops_bind_ubos_rec(h->r, stage, 0, n, rg) < 0) { ((f_ubos)cell(C_UBOS))(cb, stage, 0, n, rg); TC(ETR_WRC_TABLE, 1); return; }
    TC(ETR_WRC_DUBOS, 1);
    if (g_dd != 2) return;
    const etr_vkn_ops_ctx *s = etr_vkn_ops_state ? etr_vkn_ops_state(h->i) : NULL;
    etr_vkn_range was[3]; memset(was, 0, sizeof was); if (s) memcpy(was, s->ub[stage], sizeof was);
    ((f_ubos)cell(C_UBOS))(cb, stage, 0, n, rg);
    TC(ETR_WRC_DDCMP, 1);
    if (!s || memcmp(was, s->ub[stage], sizeof was) || memcmp(was, rg, 16 * (size_t)n)) dd_bad("BindUniformBuffers: the table differs from what the cell writes");
}
static void t_ubos(uint8_t *st, const etr_vkn_ddraw *h) {
    if (I32(st, 0x5a8) != -1) {
        const uint8_t *o = PTR(g_base, G_O58);
        const uint64_t a = gba_idx(U16(o, 0x504)) + U32(o, 0x4f8) + (uint64_t)(int64_t)I32(st, 0x5a8);
        W64(st, 0x328, a); W64(st, 0x330, 0x10000);
    }
    void *cb = PTR(st, 0x5b8); W8(cb, 0x10, 1);
    if (h) dd_ubos(h, cb, 0, 3, st + 0x308);
    else { ((f_ubos)cell(C_UBOS))(cb, 0, 0, 3, st + 0x308); TC(ETR_WRC_TABLE, 1); }
    if (U8(st, 0x6d)) {
        cb = PTR(st, 0x5b8); W8(cb, 0x10, 1);
        if (h) dd_ubos(h, cb, 1, 2, st + 0x3e8);
        else { ((f_ubos)cell(C_UBOS))(cb, 1, 0, 2, st + 0x3e8); TC(ETR_WRC_TABLE, 1); }
    }
}
// W_BindVB 0x328a46c up to its call: the vertex ranges of geo into st+0x270.. (+ the extra stream); -> the count of the bind
static int t_vb_mem(uint8_t *st, const uint8_t *geo, const uint8_t *P) {
    const int32_t x5ac = I32(st, 0x5ac);
    const uint64_t b0 = gba_idx(U16(geo, 0x3c));
    if (U32(P, 0xa4)) {
        const uint64_t x26 = b0 + U32(geo, 0x30) + (uint64_t)(int64_t)I32(geo, 4);
        for (uint32_t k = 0; k < U32(P, 0xa4); k++) {   // (the original's order: range, then the stride of stream k, then the size)
            W64(st, 0x270 + 16 * (int64_t)k, x26 + U32(geo, 0xf4 + 4 * (size_t)k));
            const int64_t s = stride(st + 0x220 + 8 * (size_t)k);
            W64(st, 0x278 + 16 * (int64_t)k, (uint64_t)s * (uint64_t)(int64_t)I32(geo, 0xc8));
        }
    }
    if (I32(st, 0x5ac) != -1) {   // the extra stream (ctx+0x6bc): pool of G_7671370, at index n (n - 1 if it was -1 at entry: never)
        const uint8_t *o = PTR(g_base, G_O71);
        const uint32_t w22 = x5ac == -1;
        const uint64_t a = gba_idx(U16(o, 0x3c)) + U32(o, 0x30) + U32(st, 0x5ac);
        W64(st, 0x270 + 16 * (int64_t)(int32_t)(U32(P, 0xa4) - w22), a);
        W64(st, 0x278 + 16 * (int64_t)(int32_t)(U32(P, 0xa4) - w22), (uint64_t)(int64_t)I32(geo, 0xc8));
    }
    return I32(st, 0x268);
}
static inline uint64_t idx_addr(const uint8_t *geo) { return gba_idx(U16(geo, 0x84)) + U32(geo, 0x78) + (uint64_t)(int64_t)I32(geo, 0x4c); }
// may the draw's UpdateUniformBuffer + BindVertexBuffers + draw be the one call (the cells reach the draw package's natives)?
static inline int fusable(int ind) {
    return g_nat[0] && etr_vkn_draw_wrapped && eff(C_UBU) == g_nat[0] && eff(C_VBS) == g_nat[1] && eff(ind ? C_DRAWI : C_DRAW) == g_nat[ind ? 3 : 2];
}
// [dl 28.11] may this wrapper call's draws go straight into our recording? (the cells reach our natives, the functions are linked)
static inline int dd_ok(int ind) {
    WTLS;   // [5.15е]
    return g_dd && g_nat_ubos && etr_vkn_draw_direct_open && etr_vkn_draw_direct && etr_vkn_ops_bind_ubos_rec && !t_j && eff(C_UBOS) == g_nat_ubos && fusable(ind);
}
static void one_call(void *cb, const etr_vkn_wdraw *d) {
    WTLS;   // [5.15е]
    if (t_j) {   // =2: the journal of what the three entries would have got
        jl(J_UBU, P2U(cb), d->ubo_buf, d->ubo_size, (uint64_t)d->ubo_off, d->ubo_n, fnv(d->ubo_data, d->ubo_n));
        if (d->has_vb) jl(J_VBS, P2U(cb), 0, (uint32_t)d->nvb, 0, 0, d->nvb >= 0 && d->nvb < 64 ? fnv(d->vb, 16u * (unsigned)d->nvb) : 0);
        if (d->ind) jl(J_DRAWI, P2U(cb), (uint32_t)d->prim, (uint32_t)d->itype, d->ib, d->ind_addr, 0);
        else jl(J_DRAW, P2U(cb), (uint32_t)d->prim, (uint32_t)d->itype, (uint32_t)d->count, d->ib, 0);
        if (t_j->swallow) return;   // (a stand-in original of the host test: its calls are swallowed like the shims swallow them)
    }
    etr_vkn_draw_wrapped(cb, d); TC(ETR_WRC_FUSED, 1);
}
// one draw of W_Draw_B / W_Draw_C / W_DrawInd, its 16 bytes already at st+8: UpdateUniformBuffer, W_BindVB, the draw
static void t_draw3(uint8_t *st, const uint8_t *geo, const uint8_t *P, int ind, int prim, int itype, uint64_t ib, uint64_t ind_addr, const etr_vkn_ddraw *h) {
    WTLS;   // [5.15е] (TC in its branches: one TLSDESC call)
    const int fz = h || fusable(ind);
    void *cb = PTR(st, 0x5b8); const uint64_t buf = U64(st, 0x388), sz = U64(st, 0x390); W8(cb, 0x10, 1);
    if (!fz) { ((f_ubu)cell(C_UBU))(cb, buf, sz, 0, 16, st + 8); TC(ETR_WRC_TABLE, 1); }
    const int nvb = t_vb_mem(st, geo, P);
    cb = PTR(st, 0x5b8); W8(cb, 0x10, 1);
    if (!fz) { ((f_vbs)cell(C_VBS))(cb, 0, nvb, st + 0x270); TC(ETR_WRC_TABLE, 1); }
    cb = PTR(st, 0x5b8);
    int count = 0;
    if (!ind) { count = (int)U32(geo, 0xc4); ib = idx_addr(geo); W8(cb, 0x10, 1); }
    TC(ETR_WRC_DRAWS, 1);
    if (fz) {
        const etr_vkn_wdraw d = {.ubo_buf = buf, .ubo_size = sz, .ubo_off = 0, .ubo_n = 16, .ubo_data = st + 8, .has_ubo = 1, .has_vb = 1, .nvb = nvb, .vb = st + 0x270,
                                 .ind = ind, .prim = prim, .itype = itype, .count = count, .ib = ib, .ind_addr = ind_addr};
        if (h) {   // [dl 28.11]
            if (g_dd == 2) { TC(ETR_WRC_DDCMP, 1); if (!etr_vkn_draw_direct_same || !etr_vkn_draw_direct_same(cb, h)) dd_bad("the draw's context lookup differs from the wrapper call's"); }
            etr_vkn_draw_direct(h, &d); TC(ETR_WRC_DDRAW, 1); TC(ETR_WRC_FUSED, 1);
            return;
        }
        one_call(cb, &d);
        return;
    }
    if (ind) ((f_drawi)cell(C_DRAWI))(cb, prim, itype, ib, ind_addr);
    else ((f_draw)cell(C_DRAW))(cb, prim, itype, count, ib);
    TC(ETR_WRC_TABLE, 1);
}
static void ubo_rec(uint8_t *st, const uint8_t *rec) {   // blocks 0 / 1 of the surface record (shifted by 8, 64 KiB windows)
    const uint32_t a = U32(rec, 4), b = U32(rec, 8);
    if (a) { W64(st, 0x308, (uint64_t)a << 8); W64(st, 0x310, 0x10000); W64(st, 0x3e8, (uint64_t)a << 8); W64(st, 0x3f0, 0x10000); W64(st, 0x4c8, (uint64_t)a << 8); W64(st, 0x4d0, 0x10000); }
    if (b) { W64(st, 0x318, (uint64_t)b << 8); W64(st, 0x320, 0x10000); W64(st, 0x3f8, (uint64_t)b << 8); W64(st, 0x400, 0x10000); }
}
int etr_vkn_ncull_full_on(void) __attribute__((weak));        // [cull4 28.11] hle_etr_vkn_ncull.c: the compute cull's safety latch
void etr_vkn_ncull_surf(uint64_t ind, uint64_t ib, uint32_t count, int nvn_itype, const uint8_t *vb16, int nvb) __attribute__((weak));   // [cull5 28.11] CULL=2
int etr_vkn_ncull_mode(void) __attribute__((weak));
int etr_vkn_ncull_full_at(uint64_t ind) __attribute__((weak));
int etr_vkn_ncull_small(int ctx, uint32_t count) __attribute__((weak));   // [cullperf 29.11]
// W_Draw_B 0x328b0d0 (kind 0), W_Draw_C 0x328b4c0 (1), W_DrawInd 0x328b898 (2)
// [cull4 28.11] W_DrawInd while the compute cull's safety latch is on: a surface whose record is the cull's is drawn as W_Draw_B with zero
// slots draws it (its full list under the condition: the loader's fwd_direct form) - the game's own shading loop, other callers
static void tw_bci(int kind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    uint8_t p14[14]; memcpy(p14, par + 2, 14);
    const uint16_t c_hi = U16(par, 2); const uint64_t c_q = U64(par, 8);
    const int b_itype = kind == 0 ? I32(P, 0x98) : 1, b_prim = kind == 0 ? I32(P, 0x9c) : 4;
    const int full = kind == 2 && etr_vkn_ncull_full_on && etr_vkn_ncull_full_on() && etr_vkn_ncull_full_at;
    const int surf = kind == 2 && etr_vkn_ncull_surf && etr_vkn_ncull_mode && etr_vkn_ncull_mode() == 2;   // [cull5 28.11] the per-surface check (CULL=2)
    const int smallq = kind == 2 && etr_vkn_ncull_small && etr_vkn_ncull_mode && etr_vkn_ncull_mode();   // [cullperf 29.11] DM_VK_NATIVE_CULL_MIN
    ubo_rec(st, rec);
    etr_vkn_ddraw hd, *h = NULL;   // [dl 28.11] DM_VK_NATIVE_DIRECTDRAW: the context once for the call
    if (dd_ok(kind == 2) && etr_vkn_draw_direct_open(PTR(st, 0x5b8), &hd)) h = &hd;
    t_ubos(st, h);
    if (n < 1) return;
    for (uint32_t i = 0; i < (uint32_t)n; i++, geo += 0x148) {
        W16(st, 8, (uint16_t)i);
        if (kind == 1) { W16(st, 0xa, c_hi); W32(st, 0xc, (uint32_t)s3 + i); W64(st, 0x10, c_q); }
        else memcpy(st + 0xa, p14, 14);
        if (kind == 2) {
            const uint64_t ia = s0 + (uint64_t)(int64_t)(int32_t)((uint32_t)s1 + 0x14u * i);
            if ((full && etr_vkn_ncull_full_at(ia)) || (smallq && etr_vkn_ncull_small(-1, U32(geo, 0xc4)))) t_draw3(st, geo, P, 0, I32(P, 0x9c), I32(P, 0x98), 0, 0, h);   // [cull4] W_Draw_B's draw; [cullperf] a surface the pre-pass fed no packet
            else {
                t_draw3(st, geo, P, 1, 4, 1, s2, ia, h);
                if (surf) etr_vkn_ncull_surf(ia, idx_addr(geo), U32(geo, 0xc4), I32(P, 0x98), st + 0x270, I32(st, 0x268));   // [cull5] the record against the surface's own list
            }
        }
        else t_draw3(st, geo, P, 0, b_prim, b_itype, 0, 0, h);
    }
}
// W_Draw_A 0x328abd4 (ind 0) / W_DrawInd2 0x328bb84 (ind 1): the word, the program, the blocks, the 16 bytes, W_VB2, one draw
static void tw_a(int ind, uint8_t *st, const uint8_t *prog, const uint8_t *geo, uint64_t word, const void *push16, uint64_t ind_base, int32_t ind_off, uint64_t ib) {
    uint8_t q[16]; memcpy(q, push16, 16);
    const uint64_t diff = U64(st, 0x18) ^ word;
    memcpy(st + 8, q, 16);
    if (diff) ((f_glstate)g_eng[0])(st, word, diff);
    W8(st, 0x6d, (uint8_t)(U8(prog, 0x2c08) >> 1 & 1));
    if (PTR(st, 0x20) != (const void *)prog && U64(prog, 0x38) != U64(st, 0x28)) {
        ((f_prog)cell(C_PROG))(PTR(st, 0x5b8), prog + 0x2b88, 0x1f); TC(ETR_WRC_TABLE, 1);
        W64(st, 0x28, U64(prog, 0x38));
    }
    W64(st, 0x20, (uint64_t)(uintptr_t)prog);
    t_ubos(st, NULL);
    const int vb2 = U32(geo, 0x114) != 0, fz = !vb2 && fusable(ind);
    void *cb = PTR(st, 0x5b8); const uint64_t buf = U64(st, 0x388), sz = U64(st, 0x390); W8(cb, 0x10, 1);
    if (!fz) { ((f_ubu)cell(C_UBU))(cb, buf, sz, 0, 16, st + 8); TC(ETR_WRC_TABLE, 1); }
    if (vb2) ((f_vb2)g_eng[1])(st, geo, U32(prog, 0x1454));
    const uint32_t f = U32(geo, 0x118); const uint8_t b = U8(geo, 0x141);
    const int itype = f & 0x100 ? 2 : 1, prim = b == 2 ? 0 : b == 1 ? 1 : f & 0x200 ? 5 : 4;
    cb = PTR(st, 0x5b8);
    int count = 0; uint64_t ia = 0;
    if (!ind) { count = (int)U32(geo, 0xc4); ib = idx_addr(geo); W8(cb, 0x10, 1); }
    else ia = ind_base + (uint64_t)(int64_t)ind_off;
    TC(ETR_WRC_DRAWS, 1);
    if (fz) {
        const etr_vkn_wdraw d = {.ubo_buf = buf, .ubo_size = sz, .ubo_off = 0, .ubo_n = 16, .ubo_data = st + 8, .has_ubo = 1, .has_vb = 0,
                                 .ind = ind, .prim = prim, .itype = itype, .count = count, .ib = ib, .ind_addr = ia};
        one_call(cb, &d);
        return;
    }
    if (ind) ((f_drawi)cell(C_DRAWI))(cb, prim, itype, ib, ia);
    else ((f_draw)cell(C_DRAW))(cb, prim, itype, count, ib);
    TC(ETR_WRC_TABLE, 1);
}
// a[] = the hook's arguments (x0..x7, then the stack slots)
static void twin(int k, const uint64_t *a) {
    uint8_t *st = (uint8_t *)(uintptr_t)a[0];
    if (k == ETR_WR_A) tw_a(0, st, (const uint8_t *)(uintptr_t)a[1], (const uint8_t *)(uintptr_t)a[2], a[3], (const void *)(uintptr_t)a[4], 0, 0, 0);
    else if (k == ETR_WR_IND2) tw_a(1, st, (const uint8_t *)(uintptr_t)a[1], (const uint8_t *)(uintptr_t)a[2], a[6], (const void *)(uintptr_t)a[7], a[3], (int32_t)a[4], a[5]);
    else tw_bci(k == ETR_WR_B ? 0 : k == ETR_WR_C ? 1 : 2, st, (const uint8_t *)(uintptr_t)a[1], (const uint8_t *)(uintptr_t)a[2], (const uint8_t *)(uintptr_t)a[3],
                (int32_t)a[5], (const uint8_t *)(uintptr_t)a[6], a[8], a[9], a[10], a[11]);
}
static void orig(int k, const uint64_t *a) {
    void *f = g_orig[k];
    if (!f) return;
    if (k == ETR_WR_A) ((o_a)f)((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], a[3], (const void *)(uintptr_t)a[4]);
    else if (k == ETR_WR_IND2) ((o_i2)f)((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], a[3], (int32_t)a[4], a[5], a[6], (const void *)(uintptr_t)a[7]);
    else ((o_b)f)((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], (const void *)(uintptr_t)a[3], a[4], (int32_t)a[5],
                  (const void *)(uintptr_t)a[6], a[7], a[8], a[9], a[10], a[11]);
}
void etr_vkn_wrap_test_twin(int k, const uint64_t a[12]);
void etr_vkn_wrap_test_twin(int k, const uint64_t a[12]) { twin(k, a); }

// ---------------------------------------------------------------- verify (=2): the twin for real, the original on a copy, compared
typedef struct { wr_jrn ja, jb; uint8_t copy[CTXB] __attribute__((aligned(16))); } wr_v;
static __thread wr_v *t_v;
static _Atomic uint32_t g_told;
static void verify(int k, const uint64_t *a) {
    WTLS;   // [5.15е]
    wr_v *v = t_v;
    if (!v && !(v = t_v = calloc(1, sizeof *v))) { twin(k, a); return; }
    uint8_t *ctx = (uint8_t *)(uintptr_t)a[0] - 0x110;
    memcpy(v->copy, ctx, CTXB);
    v->ja.n = 0; v->ja.lo = ctx; v->ja.swallow = 0; t_j = &v->ja;
    twin(k, a);
    uint64_t b[12]; memcpy(b, a, sizeof b); b[0] = (uint64_t)(uintptr_t)(v->copy + 0x110);
    v->jb.n = 0; v->jb.lo = v->copy; v->jb.swallow = 1; t_j = &v->jb;
    orig(k, b);
    t_j = NULL;
    TC(ETR_WRC_CMP, 1);
    int jbad = v->ja.n != v->jb.n, at = -1;
    for (int i = 0; !jbad && i < v->ja.n && i < J_MAX; i++)
        if (v->ja.e[i].kind != v->jb.e[i].kind || memcmp(v->ja.e[i].a, v->jb.e[i].a, sizeof v->ja.e[i].a) || v->ja.e[i].h != v->jb.e[i].h) { jbad = 1; at = i; }
    int cbad = -1;
    for (int i = 0; i < CTXB; i++) if (ctx[i] != v->copy[i]) { cbad = i; break; }
    if (jbad) TC(ETR_WRC_JBAD, 1);
    if (cbad >= 0) TC(ETR_WRC_CBAD, 1);
    if ((jbad || cbad >= 0) && atomic_fetch_add(&g_told, 1) < 8) {
        LOG(RED "[vkn] wrap verify: %s: %s%s (twin %d calls, original %d)%s", k_wname[k], jbad ? "journal differs" : "", cbad >= 0 ? (jbad ? " + cache differs" : "cache differs") : "",
            v->ja.n, v->jb.n, "");
        if (at >= 0) {
            const wr_je *x = &v->ja.e[at], *y = &v->jb.e[at];
            LOG(RED "[vkn] wrap verify: call %d: twin kind %d %llx %llx %llx %llx %llx h %llx; original kind %d %llx %llx %llx %llx %llx h %llx", at,
                x->kind, (unsigned long long)x->a[0], (unsigned long long)x->a[1], (unsigned long long)x->a[2], (unsigned long long)x->a[3], (unsigned long long)x->a[4], (unsigned long long)x->h,
                y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1], (unsigned long long)y->a[2], (unsigned long long)y->a[3], (unsigned long long)y->a[4], (unsigned long long)y->h);
        }
        if (cbad >= 0) LOG(RED "[vkn] wrap verify: first cache byte apart ctx+%#x: twin %02x original %02x", cbad, ctx[cbad], v->copy[cbad]);
    }
}

// ---------------------------------------------------------------- the hooks
static void go(int k, const uint64_t *a) {
    TC(k, 1);
    if (np0_set()) { TC(ETR_WRC_NP0, 1); orig(k, a); return; }   // the Switch's direct method path: the original
    if (g_mode == 2) { pthread_once(&g_shim_once, shim_install); if (atomic_load_explicit(&g_shims, RLX)) { verify(k, a); return; } }
    twin(k, a);
}
static void h_draw_a(void *st, const void *prog, const void *geo, uint64_t word, const void *push16) {
    const uint64_t a[12] = {P2U(st), P2U(prog), P2U(geo), word, P2U(push16)};
    go(ETR_WR_A, a);
}
#define H_B(fn, K) static void fn(void *st, const void *rec, const void *P, const void *par, uint64_t x4, int32_t n, const void *geo, uint64_t x7, \
                                  uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) { \
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), x4, (uint64_t)(uint32_t)n, P2U(geo), x7, s0, s1, s2, s3}; go(K, a); }
int etr_vkn_lshd_cap_draw(int ind, const uint64_t a[12]) __attribute__((weak));   // [2.4 28.11] hle_etr_vkn_loop_shade.c: the game's shading loop under its verify
static void h_draw_b(void *st, const void *rec, const void *P, const void *par, uint64_t x4, int32_t n, const void *geo, uint64_t x7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), x4, (uint64_t)(uint32_t)n, P2U(geo), x7, s0, s1, s2, s3};
    if (etr_vkn_lshd_cap_draw && etr_vkn_lshd_cap_draw(0, a)) return;   // (journalled and swallowed there)
    go(ETR_WR_B, a);
}
int etr_vkn_lpre_cap_drawc(const uint64_t a[12]) __attribute__((weak));   // [2.3 27.11] hle_etr_vkn_loop_pre.c: the game's loop under its verify
static void h_draw_c(void *st, const void *rec, const void *P, const void *par, uint64_t x4, int32_t n, const void *geo, uint64_t x7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), x4, (uint64_t)(uint32_t)n, P2U(geo), x7, s0, s1, s2, s3};
    if (etr_vkn_lpre_cap_drawc && etr_vkn_lpre_cap_drawc(a)) return;   // (journalled and swallowed there)
    go(ETR_WR_C, a);
}
// [2.3 27.11] W_Draw_C for our own pre-pass loop (hle_etr_vkn_loop_pre.c): what the hook does, without the hook's entry
void etr_vkn_wrap_draw_c(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint32_t base);
void etr_vkn_wrap_draw_c(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint32_t base) {
    if (__builtin_expect(g_mode == 1, 1) && !np0_set()) { TC(ETR_WR_C, 1); tw_bci(1, st, rec, P, par, n, geo, 0, 0, 0, base); return; }
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint64_t)(uint32_t)n, P2U(geo), x7, 0, 0, 0, base};
    go(ETR_WR_C, a);
}
int etr_vkn_wrap_hooked(void);
int etr_vkn_wrap_hooked(void) { return g_on && g_mode && g_hooks; }
static void h_drawind(void *st, const void *rec, const void *P, const void *par, uint64_t x4, int32_t n, const void *geo, uint64_t x7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), x4, (uint64_t)(uint32_t)n, P2U(geo), x7, s0, s1, s2, s3};
    if (etr_vkn_lshd_cap_draw && etr_vkn_lshd_cap_draw(1, a)) return;
    go(ETR_WR_IND, a);
}
// [2.4 28.11] W_Draw_B / W_DrawInd for our own shading loop (hle_etr_vkn_loop_shade.c): what the hooks do, without the hook's entry
void etr_vkn_wrap_draw_b(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7);
void etr_vkn_wrap_draw_b(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7) {
    if (__builtin_expect(g_mode == 1, 1) && !np0_set()) { TC(ETR_WR_B, 1); tw_bci(0, st, rec, P, par, n, geo, 0, 0, 0, 0); return; }
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint64_t)(uint32_t)n, P2U(geo), x7, 0, 0, 0, 0};
    go(ETR_WR_B, a);
}
void etr_vkn_wrap_draw_ind(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint64_t ind, uint32_t off, uint64_t ib);
void etr_vkn_wrap_draw_ind(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint64_t ind, uint32_t off, uint64_t ib) {
    if (__builtin_expect(g_mode == 1, 1) && !np0_set()) { TC(ETR_WR_IND, 1); tw_bci(2, st, rec, P, par, n, geo, ind, off, ib, 0); return; }
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint64_t)(uint32_t)n, P2U(geo), x7, ind, off, ib, 0};
    go(ETR_WR_IND, a);
}
static void h_drawind2(void *st, const void *prog, const void *geo, uint64_t ind, int32_t off, uint64_t ib, uint64_t word, const void *push16) {
    const uint64_t a[12] = {P2U(st), P2U(prog), P2U(geo), ind, (uint64_t)(uint32_t)off, ib, word, P2U(push16)};
    go(ETR_WR_IND2, a);
}
static void *const k_hook[ETR_WR_N] = {(void *)h_draw_a, (void *)h_draw_b, (void *)h_draw_c, (void *)h_drawind, (void *)h_drawind2};
void *etr_vkn_wrap_hook(int k) { return k >= 0 && k < ETR_WR_N ? k_hook[k] : NULL; }
void etr_vkn_wrap_set_original(int k, void *fn) { if (k >= 0 && k < ETR_WR_N) g_orig[k] = fn; }
void etr_vkn_wrap_set_engine(void *glstate, void *vb2) { g_eng[0] = glstate; g_eng[1] = vb2; }
int etr_vkn_wrap_mode(void) { return g_on ? g_mode : 0; }
static void natives(void) {
    for (int k = 0; k < 4; k++) g_nat[k] = etr_vkn_draw_native_fn ? etr_vkn_draw_native_fn(k_nat_name[k]) : NULL;
    for (int k = 0; k < 4; k++) if (!g_nat[k]) { memset(g_nat, 0, sizeof g_nat); break; }
    g_nat_ubos = etr_vkn_ops_native_fn ? etr_vkn_ops_native_fn("nvnCommandBufferBindUniformBuffers") : NULL;   // [dl 28.11]
    const char *e = getenv("DM_VK_NATIVE_DIRECTDRAW"); g_dd = e && *e ? (int)strtol(e, NULL, 0) : 1; if (g_dd < 0 || g_dd > 2) g_dd = 1;
}
void etr_vkn_wrap_test_mode(uint8_t *base, int mode) {
    g_base = base; g_mode = mode; g_on = 1; g_hooks = 1; natives();
    if (mode == 2) {   // a test re-arms the shims on its own cells
        static pthread_once_t fresh = PTHREAD_ONCE_INIT; g_shim_once = fresh; atomic_store(&g_shims, 0);
    }
}

// ---------------------------------------------------------------- install, census
static int patch(uint64_t off, const uint32_t *repl, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] wrap: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, repl, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] wrap: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
void etr_vkn_wrap_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_on) return;
    const char *e = getenv("DM_VK_NATIVE_WRAP");
    int m = e && *e ? (int)strtol(e, NULL, 0) : 1;
    if (m < 0 || m > 2) { LOG(RED "[vkn] DM_VK_NATIVE_WRAP=%s: not 0 / 1 / 2: running 1", e); m = 1; }
    g_base = base; g_mode = m; g_on = 1;
    if (!m) { LOG("[vkn] wrap (2.1): DM_VK_NATIVE_WRAP=0: the engine's five draw wrappers run (each draw = its NVN sequence through the table)"); return; }
    if (!base || size < IMG_MIN || text_end < A_DRAWIND2 + 16) { LOG(RED "[vkn] wrap: main image too small: no hooks"); g_mode = 0; return; }
    for (int k = 0; k < ETR_WR_N; k++)
        if (memcmp(base + k_site[k], k_words[k], 16)) {
            const uint32_t *w = (const uint32_t *)(base + k_site[k]);
            LOG(RED "[vkn] wrap: %s main+%#x = %08x %08x %08x %08x: not the expected build, nothing patched", k_wname[k], k_site[k], w[0], w[1], w[2], w[3]);
            g_mode = 0; return;
        }
    natives();
    g_eng[0] = base + ETR_WR_A_GLSTATE; g_eng[1] = base + ETR_WR_A_VB2;   // the engine's functions (RB_GL_State itself is 2.2's hook)
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) { LOG(RED "[vkn] wrap: no page for the trampolines: no hooks"); g_mode = 0; return; }
    void *stub[ETR_WR_N];
    for (int k = 0; k < ETR_WR_N; k++) {
        uint32_t *tk = t + 8 * k; const uint64_t cont = (uint64_t)(uintptr_t)(base + k_site[k] + 16);
        memcpy(tk, k_words[k], 16); tk[4] = 0x58000050; tk[5] = 0xd61f0200; tk[6] = (uint32_t)cont; tk[7] = (uint32_t)(cont >> 32);   // ldr x16, #8; br x16; .quad
        stub[k] = etr_vkn_direct_hook ? etr_vkn_direct_hook(k_hook[k]) : etr_vkn_stack_stub(k_hook[k]);   // (the stub passes 12 stack slots: enough)
        if (!stub[k]) { LOG(RED "[vkn] wrap: no host-stack stub: no hooks"); munmap(t, 4096); g_mode = 0; return; }
    }
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] wrap: trampoline mprotect errno %d: no hooks", errno); munmap(t, 4096); g_mode = 0; return; }
    __builtin___clear_cache((char *)t, (char *)(t + 8 * ETR_WR_N));
#if defined(__aarch64__) && defined(__ELF__)
    for (int k = 0; k < ETR_WR_N; k++) g_orig[k] = (void *)(t + 8 * k);
    for (int k = 0; k < ETR_WR_N; k++) {
        const uint64_t sc = (uint64_t)(uintptr_t)stub[k];
        const uint32_t w[4] = {0x58000050, 0xd61f0200, (uint32_t)sc, (uint32_t)(sc >> 32)};   // ldr x16, #8; br x16; .quad stub
        if (patch(k_site[k], w, 4)) die("[vkn] wrap hook install failed half way");
    }
#else
    (void)patch;   // host tests call the hooks (etr_vkn_wrap_hook) with their own originals
#endif
    g_hooks = 1;
    LOG("[vkn] wrap (2.1): DM_VK_NATIVE_WRAP=%d: the five draw wrappers hooked (W_Draw_A main+%#x, W_Draw_B +%#x, W_Draw_C +%#x, W_DrawInd +%#x, W_DrawInd2 +%#x): %s; "
        "the one call per draw %s; [dl] DM_VK_NATIVE_DIRECTDRAW=%d: B / C / Ind %s", m, A_DRAW_A, A_DRAW_B, A_DRAW_C, A_DRAWIND, A_DRAWIND2,
        m == 2 ? "the C twins for real + the originals on a copy of the context, journals and cache compared" : "the C twins write the engine's cache",
        g_nat[0] ? "when the NVN cells hold the draw package's natives (else the twins call through the cells)" : "unavailable (no draw package natives): the twins call through the cells",
        g_dd, !g_dd ? "as 2.1 (BindUniformBuffers through the cell, one lookup a draw)" : g_nat_ubos && g_nat[0] ? (g_dd == 2 ? "straight into our recording, each also through the cells and compared" : "straight into our recording (one context lookup a wrapper call, BindUniformBuffers into the table)") : "unavailable (no natives): through the cells");
}
void etr_vkn_wrap_census(void) {
    if (!g_on || !g_mode || !g_hooks) return;
    static uint64_t last[ETR_WRC_N];
    uint64_t s[ETR_WRC_N]; etr_vkn_wrap_stats(s);
    if (!memcmp(s, last, sizeof s)) return;
    uint64_t d[ETR_WRC_N]; for (int k = 0; k < ETR_WRC_N; k++) d[k] = s[k] - last[k];
    memcpy(last, s, sizeof s);
    const uint64_t calls = d[0] + d[1] + d[2] + d[3] + d[4];
    const int red = d[ETR_WRC_JBAD] || d[ETR_WRC_CBAD] || d[ETR_WRC_GBAD];
    LOG("%s[vkn] wrap/10s (2.1): calls A %llu B %llu C %llu Ind %llu Ind2 %llu; draws %llu, one call %llu (%.1f %%), NVN table calls of the twins %llu (%.2f a draw, "
        "BindUniformBuffers / BindProgram / the cells' path), original (nvnPrivate0) %llu; verify: compared %llu, journal apart %llu, cache apart %llu, getters apart %llu; "
        "[dl] direct: draws %llu, BindUniformBuffers into the table %llu (%.2f a draw), =2 compared %llu, apart %llu",
        red || d[ETR_WRC_DDBAD] ? RED : "", (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2], (unsigned long long)d[3], (unsigned long long)d[4],
        (unsigned long long)d[ETR_WRC_DRAWS], (unsigned long long)d[ETR_WRC_FUSED], d[ETR_WRC_DRAWS] ? 100.0 * (double)d[ETR_WRC_FUSED] / (double)d[ETR_WRC_DRAWS] : 0.0,
        (unsigned long long)d[ETR_WRC_TABLE], d[ETR_WRC_DRAWS] ? (double)d[ETR_WRC_TABLE] / (double)d[ETR_WRC_DRAWS] : 0.0, (unsigned long long)d[ETR_WRC_NP0],
        (unsigned long long)d[ETR_WRC_CMP], (unsigned long long)d[ETR_WRC_JBAD], (unsigned long long)d[ETR_WRC_CBAD], (unsigned long long)d[ETR_WRC_GBAD],
        (unsigned long long)d[ETR_WRC_DDRAW], (unsigned long long)d[ETR_WRC_DUBOS], d[ETR_WRC_DDRAW] ? (double)d[ETR_WRC_DUBOS] / (double)d[ETR_WRC_DDRAW] : 0.0,
        (unsigned long long)d[ETR_WRC_DDCMP], (unsigned long long)d[ETR_WRC_DDBAD]);
    (void)calls;
}
#endif
