// [ETERNAL route B 2.3 27.11] Our own surface loop of the pre-pass RB_Draw_3313f20 (what and why: hle_etr_vkn_loop_pre.h). The proof:
// dm/host/tests/etr_vkn_loop_pre_ref.py runs the GAME'S three loops of main.raw in unicorn on generated lists, etr_vkn_loop_pre_test.c
// replays those fixtures against etr_vkn_lpre_run (journal of the callees + every context byte written). main = main.raw of update v983040.
//
// The loop body (A 0x3314950.., B / C the same code with other registers; x22 = ctx, st = ctx+0x110, L = [arg+0x18], fw = [[0x7882728]+8],
// mask = fw bit2 -> 0x20000 | bit0 -> 0x10000 | bit3 -> 0x40000 | bit1 -> 0xc000 | 0x3fff; state: prog = 0, tog = 0, lo_prev = -1):
//   r0, r1 = record[0], [8];  lo = r0 & 0xffff;  idx = r0 >> 16 & 0x3ffff;  sub = r0 >> 61;  e24 = [L+0x24b0] + 12 idx
//   view slot: flags [[L+0xa8] + 8 lo] bit 18 clear -> v = -1 (ctx+0x410 = -1 when ctx+0x6bc != -1); set -> v = i32 [[L+0x2528] + 12 idx]
//              (+ u16 at +2 + 2 sub when sub && v != -1), ctx+0x410 = -1 when it changes to or from -1;  ctx+0x6bc = v;  w = v != -1
//   program:   pi = u32 [e24] >> 22; when (tog ^ w) & 1 or pi != prog & 0xffff: P = [[0x767f608] + 0x68 pi + 0x60], k = u32 [e24] >> 10 & 0xfff,
//              fmt = k && k < u32 [0x76724b0] ? [[0x76724a8] + 8 k] : 0; prog = pi; 0x328a7fc(st, P, fmt, [P]); tog = w
//   16 bytes:  {0, u16 sub, slotw, r1 bit 30, u32 (r1 >> 44)}, slotw = (r1 >> 14 & 0xffff) == 0x4000 ? 0 : (u32 (r1 >> 14) | 0x70000) & mask
//   geometry:  geo = [[L+0x2480] + 40 idx + (r0 >> 58 & 0x38)], n = r0 >> 52 & 0xff;  lo != lo_prev: ctx+0x6b8 = u32 [[[L] + 8 lo]] when r1
//              bit 30; lo_prev = lo
//   draw:      slot = slotw & 0x3fff: ResetCounter(ctx+0x6c8 cb, 1); W_Draw_C(st, e24, P', 16 bytes, 0, n, geo, [P'], 0, 0, 0, slotw) with P' of
//              u32 [e24] read again; ReportCounter(cb, 1, [0x76a2978] + 32 slot)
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
#include "hle_etr_vkn_loop_pre.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { G_FW = 0x7882728, G_PROGT = 0x767f608, G_LIM = 0x76724b0, G_FMT = 0x76724a8, G_REPB = 0x76a2978, C_RESET = 0x76b0000, C_REPORT = 0x76afff8,
       F_DRAWC = 0x328b4c0, F_PROG = 0x328a7fc, CTXB = 0x998, IMG_MIN = 0x7882730 };
static const uint32_t k_head[3] = {0x3314834, 0x3314b6c, 0x3314e8c}, k_post[3] = {0x331488c, 0x3314bb4, 0x3314ed4}, k_exit[3] = {0x331455c, 0x3314454, 0x331467c};
static const uint32_t k_roff[3] = {0x280030, 0x200028, 0x300038}, k_coff[3] = {0x300028, 0x280020, 0x380030};
static const uint32_t k_head_w[3][4] = {{0xd0022b68, 0xf94027e9, 0xf9439508, 0xf9400d3c}, {0xd0022b68, 0xf94027ea, 0xf9439508, 0xf9400d5c},
                                        {0xd0022b68, 0xf94027e9, 0xf9439508, 0xf9400d3b}};
static const uint32_t k_exit_w[3][4] = {{0xf94027f3, 0x350012fb, 0xf9400668, 0x39446509}, {0xf94027f3, 0xaa1603e0, 0x2a1f03e2, 0xf9403a61},
                                        {0xf94027f3, 0xaa1603e0, 0x2a1f03e2, 0xf9403a61}};
static const uint32_t k_prog_w[4] = {0xa9ba7bfd, 0xa9016ffc, 0x910003fd, 0xa90267fa};
static const char k_wn[3] = {'A', 'B', 'C'};

uint64_t etr_vkn_parrec_range(uint8_t *job, uint8_t *arg, const uint8_t *list, uint32_t i, uint32_t w) __attribute__((weak));   // [P3]
int etr_vkn_parrec_mode(void) __attribute__((weak));
void etr_vkn_wrap_draw_c(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint32_t base) __attribute__((weak));   // [2.1]
int etr_vkn_wrap_hooked(void) __attribute__((weak));
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));   // [1.1]
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));

static uint8_t *g_base;
static int g_mode, g_on, g_vok;
static etr_lpre_ops g_real;
static void *g_eng_c, *g_prog_fn, *g_next_reset, *g_next_report;
static _Atomic uint64_t c_st[ETR_LP_N];

static inline uint64_t U64(const void *p, size_t o) { uint64_t v; memcpy(&v, (const uint8_t *)p + o, 8); return v; }
static inline uint32_t U32(const void *p, size_t o) { uint32_t v; memcpy(&v, (const uint8_t *)p + o, 4); return v; }
static inline int32_t I32(const void *p, size_t o) { return (int32_t)U32(p, o); }
static inline uint16_t U16(const void *p, size_t o) { uint16_t v; memcpy(&v, (const uint8_t *)p + o, 2); return v; }
static inline const uint8_t *PTR(const void *p, size_t o) { return (const uint8_t *)(uintptr_t)U64(p, o); }
static inline void W32(void *p, size_t o, uint32_t v) { memcpy((uint8_t *)p + o, &v, 4); }
static inline void *cell(uint32_t c) { return __atomic_load_n((void **)(g_base + c), __ATOMIC_RELAXED); }

// ---------------------------------------------------------------- the loop
void etr_vkn_lpre_run(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e) {
    const uint8_t *L = PTR(arg, 0x18), *list = PTR(arg, 0x68);
    const uint32_t fw = U32(PTR(g_base, G_FW), 8);
    const uint32_t mask = ((fw << 15) & 0x20000) | (fw & 1) << 16 | (fw >> 3 & 1) << 18 | (fw & 2 ? 0xc000u : 0) | 0x3fff;
    uint8_t *st = ctx + 0x110;
    uint32_t prog = 0, tog = 0, lo_prev = 0xffffffffu;
    uint64_t np = 0, nc = 0;
    const uint8_t *r = list + k_roff[w] + 32 * s;
    for (int64_t i = s; i < e; i++, r += 32) {
        const uint64_t r0 = U64(r, 0);
        const uint32_t lo = (uint32_t)(r0 & 0xffff), idx = (uint32_t)(r0 >> 16 & 0x3ffff);
        const uint64_t f = U64(PTR(L, 0xa8), 8 * (size_t)lo);
        const uint8_t *e24 = PTR(L, 0x24b0) + 12 * (size_t)idx;
        const uint32_t lim = U32(g_base, G_LIM);
        int32_t v;
        if (!(f & 1u << 18)) {
            v = -1;
            if (I32(ctx, 0x6bc) != -1) W32(ctx, 0x410, 0xffffffffu);
        } else {
            const uint8_t *t = PTR(L, 0x2528) + 12 * (size_t)idx;
            const uint32_t sub = (uint32_t)(r0 >> 61);
            v = I32(t, 0);
            if (sub && v != -1) v = (int32_t)((uint32_t)v + U16(t, 2 + 2 * (size_t)sub));
            const int32_t cur = I32(ctx, 0x6bc);
            if (cur != v && (v == -1 || cur == -1)) W32(ctx, 0x410, 0xffffffffu);
        }
        W32(ctx, 0x6bc, (uint32_t)v);
        const uint32_t wv = v != -1, word = U32(e24, 0), pi = word >> 22;
        if (((tog ^ wv) & 1) || (prog & 0xffff) != pi) {
            const uint8_t *P = PTR(PTR(g_base, G_PROGT) + 0x68 * (size_t)pi, 0x60);
            const uint32_t k = word >> 10 & 0xfff;
            const void *fmt = k && lim > k ? (const void *)PTR(PTR(g_base, G_FMT), 8 * (size_t)k) : NULL;
            prog = pi;
            o->prog(st, P, fmt, U64(P, 0)); np++;
            tog = wv;
        }
        uint8_t par[16] __attribute__((aligned(8))) = {0};
        const uint64_t q0 = U64(r, 0), q1 = U64(r, 8);
        const uint16_t h = (uint16_t)(q0 >> 61); memcpy(par + 2, &h, 2);
        W32(par, 8, (uint32_t)(q1 >> 30 & 1)); W32(par, 12, (uint32_t)(q1 >> 44));
        const uint32_t slotw = (q1 >> 14 & 0xffff) == 0x4000 ? 0 : ((uint32_t)(q1 >> 14) | 0x70000) & mask;
        W32(par, 4, slotw);
        const uint8_t *geo = PTR(PTR(L, 0x2480) + 40 * (size_t)(q0 >> 16 & 0x3ffff), (size_t)(q0 >> 58 & 0x38));
        const int32_t n = (int32_t)(q0 >> 52 & 0xff);
        const uint32_t lo2 = (uint32_t)(q0 & 0xffff);
        if (lo_prev != lo2) {
            if (q1 & 1u << 30) W32(ctx, 0x6b8, U32(PTR(PTR(L, 0), 8 * (size_t)lo2), 0));
            lo_prev = lo2;
        }
        const uint32_t slot = slotw & 0x3fff;
        if (slot) { o->reset((void *)(uintptr_t)U64(ctx, 0x6c8), 1); nc++; }
        const uint8_t *P2 = PTR(PTR(g_base, G_PROGT) + 0x68 * (size_t)(U32(e24, 0) >> 22), 0x60);
        o->drawc(st, e24, P2, par, n, geo, U64(P2, 0), slotw);
        if (slot) o->report((void *)(uintptr_t)U64(ctx, 0x6c8), 1, U64(g_base, G_REPB) + ((uint64_t)slot << 5));
    }
    if (o != &g_real) return;   // (counted once: not the journal runs of =2)
    if (e > s) atomic_fetch_add_explicit(&c_st[ETR_LP_SURF], (uint64_t)(e - s), RLX);
    if (np) atomic_fetch_add_explicit(&c_st[ETR_LP_PROG], np, RLX);
    if (nc) atomic_fetch_add_explicit(&c_st[ETR_LP_CNT], nc, RLX);
}

// ---------------------------------------------------------------- the journal (=2)
enum { J_DRAWC = 1, J_PROG, J_RESET, J_REPORT };
typedef struct { uint32_t kind; uint64_t a[10]; } lp_je;
typedef struct lp_jr { lp_je *e; uint32_t n, cap; const uint8_t *lo; int capture, oom; const struct lp_jr *ref; int64_t bad; lp_je badv; } lp_jr;
typedef struct { uint64_t x22, fw, s, e, list, L; } lp_blk;   // the trampoline's view (offsets fixed: etr_vkn_lpre_build)
typedef struct { lp_blk blk; uint8_t c1[CTXB] __attribute__((aligned(16))); uint8_t c2[CTXB] __attribute__((aligned(16))); lp_jr ja, jb; uint8_t *real; const uint8_t *arg; int w, active; int64_t s, e; } lp_v;
static __thread lp_v *t_v;
static __thread lp_jr *t_sink;
static _Atomic uint32_t g_told;
static uint64_t fnv(const void *p, uint64_t n) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static inline uint64_t nrm(const lp_jr *j, uint64_t v) { return v >= (uint64_t)(uintptr_t)j->lo && v < (uint64_t)(uintptr_t)j->lo + CTXB ? 0xE000000000000000ull | (v - (uint64_t)(uintptr_t)j->lo) : v; }
static void jl(lp_jr *j, uint32_t kind, const uint64_t *a, int na, unsigned pm) {   // the values of bit set pm are pointers (normalized)
    lp_je x; memset(&x, 0, sizeof x); x.kind = kind;
    for (int k = 0; k < na; k++) x.a[k] = pm >> k & 1 ? nrm(j, a[k]) : a[k];
    if (j->capture) {   // the game's loop: against ours, entry by entry
        const uint32_t i = j->n++;
        if (j->bad < 0 && (i >= j->ref->n || j->ref->e[i].kind != x.kind || memcmp(j->ref->e[i].a, x.a, sizeof x.a))) { j->bad = i; j->badv = x; }
        return;
    }
    if (j->n == j->cap) {
        const uint32_t c = j->cap ? 2 * j->cap : 4096; lp_je *ne = realloc(j->e, c * sizeof *ne);
        if (!ne) { j->oom = 1; j->n++; return; }
        j->e = ne; j->cap = c;
    }
    j->e[j->n++] = x;
}
static void j_drawc(lp_jr *j, const uint64_t a[12]) {
    const uint64_t v[10] = {a[0], a[1], a[2], (uint32_t)a[4] | (uint64_t)(uint32_t)a[5] << 32, a[6], a[7], a[8], a[10], (uint32_t)a[9] | (uint64_t)(uint32_t)a[11] << 32,
                            fnv((const void *)(uintptr_t)a[3], 16)};
    jl(j, J_DRAWC, v, 10, 0xf7);   // (not the packed n / slot words, not the hash)
}
#define P2U(p) ((uint64_t)(uintptr_t)(p))
// ours under verify: journalled into t_sink, swallowed
static void o_drawc(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint32_t)n, P2U(geo), x7, 0, 0, 0, base};
    if (t_sink) j_drawc(t_sink, a);
}
static void o_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { const uint64_t a[4] = {P2U(st), P2U(P), P2U(fmt), x3}; if (t_sink) jl(t_sink, J_PROG, a, 4, 0xf); }
static void o_reset(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; if (t_sink) jl(t_sink, J_RESET, a, 2, 1); }
static void o_report(void *cb, int k, uint64_t ad) { const uint64_t a[3] = {P2U(cb), (uint32_t)k, ad}; if (t_sink) jl(t_sink, J_REPORT, a, 3, 5); }
static const etr_lpre_ops k_jops = {o_drawc, o_prog, o_reset, o_report};
const etr_lpre_ops *etr_vkn_lpre_cap_ops(void) { return &k_jops; }   // (the same journal: under capture it compares)
int etr_vkn_lpre_cap_drawc(const uint64_t a[12]) {
    lp_jr *j = t_sink;
    if (!j || !j->capture) return 0;
    j_drawc(j, a);
    return 1;
}
// the device's hooks under verify: the bind 0x328a7fc and the two counter cells
typedef void (*f_prog4)(uint8_t *, const uint8_t *, const void *, uint64_t);
typedef void (*f_reset)(void *, int);
typedef void (*f_report)(void *, int, uint64_t);
int etr_vkn_lshd_cap_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) __attribute__((weak));   // [2.4 28.11] the shading loop's verify
static void h_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) {
    if (etr_vkn_lshd_cap_prog && etr_vkn_lshd_cap_prog(st, P, fmt, x3)) return;
    if (t_sink && t_sink->capture) { o_prog(st, P, fmt, x3); return; }
    ((f_prog4)g_prog_fn)(st, P, fmt, x3);
}
static void s_reset(void *cb, int k) { if (t_sink && t_sink->capture) { o_reset(cb, k); return; } ((f_reset)g_next_reset)(cb, k); }
static void s_report(void *cb, int k, uint64_t ad) { if (t_sink && t_sink->capture) { o_report(cb, k, ad); return; } ((f_report)g_next_report)(cb, k, ad); }
static pthread_once_t g_shim_once = PTHREAD_ONCE_INIT;
static _Atomic int g_shims;
static void shim_install(void) {   // the cells are the game's (its NVN loader fills them before any draw): swapped once
    g_next_reset = cell(C_RESET); g_next_report = cell(C_REPORT);
    if (!g_next_reset || !g_next_report) { LOG(RED "[vkn] loop pre: DM_VK_NATIVE_OWNLOOP_PRE=2: a counter cell is empty: verify off (runs as 1)"); return; }
    __atomic_store_n((void **)(g_base + C_RESET), (void *)s_reset, __ATOMIC_RELEASE);
    __atomic_store_n((void **)(g_base + C_REPORT), (void *)s_report, __ATOMIC_RELEASE);
    atomic_store(&g_shims, 1);
}

// ---------------------------------------------------------------- the real callees
typedef void (*o_c)(void *, const void *, const void *, const void *, uint64_t, int32_t, const void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static void r_drawc_wrap(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    etr_vkn_wrap_draw_c(st, rec, P, par, n, geo, x7, base);
}
static void r_drawc_eng(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    ((o_c)g_eng_c)(st, rec, P, par, 0, n, geo, x7, 0, 0, 0, base);
}
static void r_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { ((f_prog4)g_prog_fn)(st, P, fmt, x3); }
static void r_reset(void *cb, int k) { ((f_reset)cell(C_RESET))(cb, k); }
static void r_report(void *cb, int k, uint64_t ad) { ((f_report)cell(C_REPORT))(cb, k, ad); }

// ---------------------------------------------------------------- entry / exit
static uint64_t orig_range(int32_t n, int32_t i) {   // the image's: 32-bit products, signed compares
    const int32_t a = (int32_t)((uint32_t)n * (uint32_t)i), b = (int32_t)((uint32_t)n * (uint32_t)(i + 1));
    return (uint32_t)(a < n ? a : n) | (uint64_t)(uint32_t)(b < n ? b : n) << 32;
}
static lp_v *vget(void) {
    if (!t_v) { t_v = calloc(1, sizeof *t_v); if (t_v) { t_v->ja.bad = t_v->jb.bad = -1; } }
    return t_v;
}
uint64_t etr_vkn_lpre_entry(uint8_t *job, uint8_t *arg, uint8_t *ctx, uint32_t i, uint32_t w) {
    ETR_VKN_CALLER_SCOPE();   // [1.1b] called directly at DIRECT=1: the trampoline is the caller; counts an entry off the host stack
    if (w > 2) w = 0;
    atomic_fetch_add_explicit(&c_st[ETR_LP_A + w], 1, RLX);
    const uint8_t *list = PTR(arg, 0x68);
    int64_t s, e;
    if (w == 0) {
        const uint64_t rg = etr_vkn_parrec_range && etr_vkn_parrec_mode && etr_vkn_parrec_mode() ? etr_vkn_parrec_range(job, arg, list, i, 0) : orig_range(I32(list, k_coff[0]), (int32_t)i);
        s = (int32_t)(uint32_t)rg; e = (int32_t)(uint32_t)(rg >> 32);
    } else {
        const int32_t n = I32(list, k_coff[w]);
        s = n < 0 ? n : 0; e = n;
    }
    if (s >= e) return 0;
    if (g_mode == 2 && g_vok) {
        pthread_once(&g_shim_once, shim_install);
        lp_v *v = atomic_load_explicit(&g_shims, RLX) ? vget() : NULL;
        if (v && !v->active) {
            memcpy(v->c1, ctx, CTXB); memcpy(v->c2, ctx, CTXB);
            v->ja.n = 0; v->ja.lo = v->c1; v->ja.capture = 0; v->ja.oom = 0; v->ja.bad = -1;
            t_sink = &v->ja; etr_vkn_lpre_run(&k_jops, (int)w, v->c1, arg, s, e); t_sink = NULL;
            if (!v->ja.oom) {
                v->jb.n = 0; v->jb.lo = v->c2; v->jb.capture = 1; v->jb.ref = &v->ja; v->jb.bad = -1;
                v->real = ctx; v->arg = arg; v->w = (int)w; v->s = s; v->e = e; v->active = 1;
                v->blk = (lp_blk){P2U(v->c2), U32(PTR(g_base, G_FW), 8), (uint64_t)(uint32_t)s, (uint64_t)(uint32_t)e, P2U(list), U64(arg, 0x18)};
                t_sink = &v->jb;
                return P2U(&v->blk);   // the trampoline: the game's loop on c2, after its range code
            }
        }
        atomic_fetch_add_explicit(&c_st[ETR_LP_SKIP], 1, RLX);
    }
    etr_vkn_lpre_run(&g_real, (int)w, ctx, arg, s, e);
    return 0;
}
uint64_t etr_vkn_lpre_exit(uint8_t *x22, uint32_t w) {
    ETR_VKN_CALLER_SCOPE();
    lp_v *v = t_v;
    if (!v || !v->active || x22 != v->c2) return P2U(x22);
    t_sink = NULL; v->active = 0;
    const int jbad = v->jb.n != v->ja.n || v->jb.bad >= 0 || (int)w != v->w;
    int cbad = -1;
    for (int k = 0; k < CTXB; k++) if (v->c1[k] != v->c2[k]) { cbad = k; break; }
    atomic_fetch_add_explicit(&c_st[ETR_LP_CMP], 1, RLX);
    if (jbad) atomic_fetch_add_explicit(&c_st[ETR_LP_JBAD], 1, RLX);
    if (cbad >= 0) atomic_fetch_add_explicit(&c_st[ETR_LP_CBAD], 1, RLX);
    if ((jbad || cbad >= 0) && atomic_fetch_add(&g_told, 1) < 8) {
        LOG(RED "[vkn] loop pre verify: loop %c [%lld, %lld): %s%s (ours %u calls, the game's %u; exit of loop %c)", k_wn[v->w], (long long)v->s, (long long)v->e,
            jbad ? "journal differs" : "", cbad >= 0 ? (jbad ? " + context differs" : "context differs") : "", v->ja.n, v->jb.n, k_wn[w % 3]);
        if (v->jb.bad >= 0) {
            const lp_je *x = (uint32_t)v->jb.bad < v->ja.n ? &v->ja.e[v->jb.bad] : NULL, *y = &v->jb.badv;
            LOG(RED "[vkn] loop pre verify: call %lld: ours kind %u %llx %llx %llx %llx %llx %llx; the game's kind %u %llx %llx %llx %llx %llx %llx", (long long)v->jb.bad,
                x ? x->kind : 0, x ? (unsigned long long)x->a[0] : 0, x ? (unsigned long long)x->a[1] : 0, x ? (unsigned long long)x->a[2] : 0, x ? (unsigned long long)x->a[3] : 0,
                x ? (unsigned long long)x->a[4] : 0, x ? (unsigned long long)x->a[8] : 0, y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1], (unsigned long long)y->a[2],
                (unsigned long long)y->a[3], (unsigned long long)y->a[4], (unsigned long long)y->a[8]);
        }
        if (cbad >= 0) LOG(RED "[vkn] loop pre verify: first context byte apart ctx+%#x: ours %02x the game's %02x", cbad, v->c1[cbad], v->c2[cbad]);
    }
    etr_vkn_lpre_run(&g_real, v->w, v->real, v->arg, v->s, v->e);   // ours draws
    return P2U(v->real);
}

// ---------------------------------------------------------------- trampolines (aarch64 words; built on any host for the tests)
static uint32_t ldrx(int rt, int rn, unsigned imm) { return 0xf9400000u | (imm / 8) << 10 | (unsigned)rn << 5 | (unsigned)rt; }
static uint32_t ldrw(int rt, int rn, unsigned imm) { return 0xb9400000u | (imm / 4) << 10 | (unsigned)rn << 5 | (unsigned)rt; }
static uint32_t ldrlit(int rt, int64_t delta) { return 0x58000000u | ((uint32_t)(delta / 4) & 0x7ffff) << 5 | (unsigned)rt; }
enum { ADD16_22 = 0x910442d0, STUR16_FP18 = 0xf81e83b0,   // add x16, x22, #0x110; stur x16, [x29, #-0x18]
       SUBSP = 0xd10043ff, ADDSP = 0x910043ff, STPFP = 0xa9007bfd, LDPFP = 0xa9407bfd, BLR16 = 0xd63f0200, BR16 = 0xd61f0200 };
// one page: [0] entry trampolines A B C (32 words each), [96] exit stubs A B C (32 words each); off[0..2] entries, off[3..5] exits (words)
int etr_vkn_lpre_build(uint32_t *t, uint64_t at, uint64_t base, uint64_t stub_entry, uint64_t stub_exit, uint32_t off[6]) {
    static const int k_reg[3][6] = {{10, 9, 11, 8, 28, 22}, {9, 11, 10, 8, 28, 22}, {11, 10, 9, 8, 27, 22}};   // fw, s, e, list, L, x22 per loop
    for (int w = 0; w < 3; w++) {
        uint32_t *p = t + 32 * w; const uint64_t pa = at + 4 * 32 * (uint64_t)w; int n = 0;
        off[w] = (uint32_t)(32 * w);
        p[n++] = SUBSP; p[n++] = STPFP;
        p[n++] = ldrx(0, 31, 0x40); p[n++] = ldrx(1, 31, 0x58);       // job [sp+0x30], arg [sp+0x48] of the function
        p[n++] = 0xaa1603e2; p[n++] = 0x2a1b03e3; p[n++] = 0x52800004u | (unsigned)w << 5;   // mov x2, x22; mov w3, w27; mov w4, #w
        const int l_stub = n++; p[n++] = BLR16;
        p[n++] = LDPFP; p[n++] = ADDSP;
        p[n++] = 0xb5000000u | 3u << 5;                               // cbnz x0, ref
        const int l_exit = n++; p[n++] = BR16;
        const int *R = k_reg[w];                                      // ref: the game's loop after its range code, on the copy
        p[n++] = ldrw(R[0], 0, 8); p[n++] = ldrw(R[1], 0, 16); p[n++] = ldrw(R[2], 0, 24); p[n++] = ldrx(R[3], 0, 32); p[n++] = ldrx(R[4], 0, 40); p[n++] = ldrx(R[5], 0, 0);
        if (w == 1) { p[n++] = ADD16_22; p[n++] = STUR16_FP18; }   // B takes st from the frame (the setup's x19 = ctx+0x110 at x29-0x18): the copy's
        const int l_post = n++; p[n++] = BR16;
        n = (n + 1) & ~1;
        const uint64_t lits[3] = {stub_entry, base + k_exit[w], base + k_post[w]}; const int at_l[3] = {l_stub, l_exit, l_post};
        for (int k = 0; k < 3; k++) { p[at_l[k]] = ldrlit(16, 4 * (int64_t)(n - at_l[k])); p[n++] = (uint32_t)lits[k]; p[n++] = (uint32_t)(lits[k] >> 32); }
        (void)pa;
    }
    for (int w = 0; w < 3; w++) {
        uint32_t *p = t + 96 + 32 * w; int n = 0;
        off[3 + w] = (uint32_t)(96 + 32 * w);
        p[n++] = SUBSP; p[n++] = STPFP;
        p[n++] = 0xaa1603e0; p[n++] = 0x52800001u | (unsigned)w << 5;   // mov x0, x22; mov w1, #w
        const int l_stub = n++; p[n++] = BLR16;
        p[n++] = 0xaa0003f6;                                             // mov x22, x0
        if (w == 1) { p[n++] = ADD16_22; p[n++] = STUR16_FP18; }         // (B: the frame's st back to the real context's)
        p[n++] = LDPFP; p[n++] = ADDSP;
        int l_a = -1;
        if (w == 0) {   // ldr x19, [sp, #0x48]; cbnz w27, 0x33147bc (as cbz over a far jump); ldr x8, [x19, #8]; ldrb w9, [x8, #0x119]
            p[n++] = k_exit_w[0][0]; p[n++] = 0x34000000u | 3u << 5 | 27; l_a = n++; p[n++] = BR16; p[n++] = k_exit_w[0][2]; p[n++] = k_exit_w[0][3];
        } else for (int k = 0; k < 4; k++) p[n++] = k_exit_w[w][k];   // position independent (x22 restored above)
        const int l_cont = n++; p[n++] = BR16;
        n = (n + 1) & ~1;
        const uint64_t lits[3] = {stub_exit, base + k_exit[w] + 16, base + 0x33147bc}; const int at_l[3] = {l_stub, l_cont, l_a};
        for (int k = 0; k < 3; k++) { if (at_l[k] < 0) continue; p[at_l[k]] = ldrlit(16, 4 * (int64_t)(n - at_l[k])); p[n++] = (uint32_t)lits[k]; p[n++] = (uint32_t)(lits[k] >> 32); }
    }
    return 192;
}

// ---------------------------------------------------------------- install, census, tests
int etr_vkn_lpre_mode(void) { return g_on ? g_mode : 0; }
void etr_vkn_lpre_stats(uint64_t out[ETR_LP_N]) { for (int k = 0; k < ETR_LP_N; k++) out[k] = atomic_load_explicit(&c_st[k], RLX); }
void etr_vkn_lpre_test_set(uint8_t *base, int mode, const etr_lpre_ops *real) {
    g_base = base; g_mode = mode; g_on = 1; g_vok = mode == 2;
    if (real) g_real = *real;
    static pthread_once_t fresh = PTHREAD_ONCE_INIT; g_shim_once = fresh; atomic_store(&g_shims, 0);
}
static int patch(uint64_t off, const uint32_t *w, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] loop pre: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, w, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] loop pre: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
static void *host_stub(void *fn) { return etr_vkn_direct_hook ? etr_vkn_direct_hook(fn) : etr_vkn_stack_stub(fn); }
int etr_vkn_lpre_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    if (g_on) return 0;
    const char *ev = getenv("DM_VK_NATIVE_OWNLOOP_PRE");
    int m = ev && *ev ? (int)strtol(ev, NULL, 0) : 1;
    if (m < 0 || m > 2) { LOG(RED "[vkn] DM_VK_NATIVE_OWNLOOP_PRE=%s: not 0 / 1 / 2: running 1", ev); m = 1; }
    g_base = base; g_mode = m; g_on = 1;
    if (!m) { LOG("[vkn] loop pre (2.3): DM_VK_NATIVE_OWNLOOP_PRE=0: the engine's three surface loops of the pre-pass run"); return 0; }
    if (!base || size < IMG_MIN || text_end < k_post[2] + 16) { LOG(RED "[vkn] loop pre: main image too small: off"); g_mode = 0; return -1; }
    for (int w = 0; w < 3; w++)
        if (memcmp(base + k_head[w], k_head_w[w], 16) || (m == 2 && memcmp(base + k_exit[w], k_exit_w[w], 16))) {
            LOG(RED "[vkn] loop pre: loop %c at main+%#x / its exit main+%#x is not the expected build: off", k_wn[w], k_head[w], k_exit[w]); g_mode = 0; return -1;
        }
    const int wrap = etr_vkn_wrap_hooked && etr_vkn_wrap_draw_c && etr_vkn_wrap_hooked();
    g_eng_c = base + F_DRAWC; g_prog_fn = base + F_PROG;
    g_real = (etr_lpre_ops){wrap ? r_drawc_wrap : r_drawc_eng, r_prog, r_reset, r_report};
    if (m == 2 && !wrap) { LOG(RED "[vkn] loop pre: DM_VK_NATIVE_OWNLOOP_PRE=2 needs the 2.1 hooks (DM_VK_NATIVE_WRAP=1 / 2) to catch the game's W_Draw_C calls: running 1"); m = g_mode = 1; }
    if (m == 2 && memcmp(base + F_PROG, k_prog_w, 16)) { LOG(RED "[vkn] loop pre: the bind main+%#x is not the expected build: running 1", F_PROG); m = g_mode = 1; }
    uint32_t *t = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    void *se = host_stub((void *)etr_vkn_lpre_entry), *sx = host_stub((void *)etr_vkn_lpre_exit), *sp = m == 2 ? host_stub((void *)h_prog) : NULL;
    if (t == MAP_FAILED || !se || !sx || (m == 2 && !sp)) { LOG(RED "[vkn] loop pre: no trampoline page / host-stack stub: off"); g_mode = 0; return -1; }
    uint32_t off[6];
    etr_vkn_lpre_build(t, (uint64_t)(uintptr_t)t, (uint64_t)(uintptr_t)base, (uint64_t)(uintptr_t)se, (uint64_t)(uintptr_t)sx, off);
    uint32_t *tp = t + 192;   // =2: the original first 4 words of 0x328a7fc + a jump to the rest
    { const uint64_t c = (uint64_t)(uintptr_t)(base + F_PROG + 16); memcpy(tp, k_prog_w, 16); tp[4] = 0x58000050; tp[5] = BR16; tp[6] = (uint32_t)c; tp[7] = (uint32_t)(c >> 32); }
    if (mprotect(t, 8192, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] loop pre: trampoline mprotect errno %d: off", errno); g_mode = 0; return -1; }
    __builtin___clear_cache((char *)t, (char *)(t + 200));
    g_vok = m == 2;
#if defined(__aarch64__) && defined(__ELF__)
    if (m == 2) {
        g_prog_fn = tp;
        const uint64_t a = (uint64_t)(uintptr_t)sp; const uint32_t wp[4] = {0x58000050, BR16, (uint32_t)a, (uint32_t)(a >> 32)};
        if (patch(F_PROG, wp, 4)) die("[vkn] loop pre: the bind hook failed half way");
        for (int w = 0; w < 3; w++) {
            const uint64_t x = (uint64_t)(uintptr_t)(t + off[3 + w]); const uint32_t wx[4] = {0x58000050, BR16, (uint32_t)x, (uint32_t)(x >> 32)};
            if (patch(k_exit[w], wx, 4)) die("[vkn] loop pre: an exit patch failed half way");
        }
    }
    for (int w = 0; w < 3; w++) {
        const uint64_t x = (uint64_t)(uintptr_t)(t + off[w]); const uint32_t wh[4] = {0x58000050, BR16, (uint32_t)x, (uint32_t)(x >> 32)};
        if (patch(k_head[w], wh, 4)) die("[vkn] loop pre: a loop head patch failed half way");
    }
#else
    (void)patch; (void)tp;
#endif
    LOG("[vkn] loop pre (2.3): DM_VK_NATIVE_OWNLOOP_PRE=%d: the pre-pass loops A main+%#x, B +%#x, C +%#x of RB_Draw_3313f20 run ours (%s, chunks: %s)%s", m,
        k_head[0], k_head[1], k_head[2], wrap ? "W_Draw_C = the 2.1 twin, called directly" : "W_Draw_C = the engine's (DM_VK_NATIVE_WRAP=0)",
        etr_vkn_parrec_mode && etr_vkn_parrec_mode() ? "PARREC's ranges" : "the image's range",
        m == 2 ? "; verify: ours on a copy, the game's loop in place on a second copy (its W_Draw_C / 0x328a7fc / counter calls journalled and swallowed), compared, then ours for real" : "");
    return 0;
}
void etr_vkn_lpre_census(void) {
    if (!g_on || !g_mode) return;
    static uint64_t last[ETR_LP_N], pf;
    uint64_t s[ETR_LP_N]; etr_vkn_lpre_stats(s);
    if (!memcmp(s, last, sizeof s)) return;
    uint64_t d[ETR_LP_N]; for (int k = 0; k < ETR_LP_N; k++) d[k] = s[k] - last[k];
    memcpy(last, s, sizeof s);
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0; const double df = f > pf ? (double)(f - pf) : 1.0; pf = f;
    const int red = d[ETR_LP_JBAD] || d[ETR_LP_CBAD];
    LOG("%s[vkn] loop pre (2.3)/10s: DM_VK_NATIVE_OWNLOOP_PRE=%d: loop calls a frame A %.2f B %.2f C %.2f, surfaces %.0f a frame (ours), program binds %.1f, counter pairs %.0f; "
        "verify: compared %llu, journal apart %llu, context apart %llu, skipped %llu", red ? RED : "", g_mode, (double)d[ETR_LP_A] / df, (double)d[ETR_LP_B] / df, (double)d[ETR_LP_C] / df,
        (double)d[ETR_LP_SURF] / df, (double)d[ETR_LP_PROG] / df, (double)d[ETR_LP_CNT] / df, (unsigned long long)d[ETR_LP_CMP], (unsigned long long)d[ETR_LP_JBAD],
        (unsigned long long)d[ETR_LP_CBAD], (unsigned long long)d[ETR_LP_SKIP]);
}
#endif
