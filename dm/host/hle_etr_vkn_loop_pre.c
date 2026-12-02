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
void etr_vkn_hiz_loop_begin(const uint8_t *arg, int w) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c: the two-phase pre-pass
void etr_vkn_hiz_surf(uint32_t lo, uint32_t idx, uint64_t r1) __attribute__((weak));
void etr_vkn_hiz_surf_end(void) __attribute__((weak));
void etr_vkn_hiz_loop_end(uint8_t *ctx) __attribute__((weak));
int etr_vkn_sort_class(uint64_t word, uint32_t nrt, int writer, int fs_storage, int mode) __attribute__((weak));   // [5.5f.12] hle_etr_vkn_sort.c

static uint8_t *g_base;
static int g_mode, g_on, g_vok;
static int g_preorder;   // [5.14 30.11] DM_VK_NATIVE_PREORDER in effect (the header); 0 until the install reads it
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
static int po_run(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e);
static void run_plain(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e, const uint32_t *pk, int *pred);
void etr_vkn_lpre_run(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e) {
    // [5.4г 1.12] the real loop: each surface's draws carry its record's entity / world surface to the two-phase pre-pass (hle_etr_vkn_hiz.c),
    // the call's end is its boundary (phase 2 tested against the depth of phase 1)
    const int hz = o == &g_real && etr_vkn_hiz_loop_begin && etr_vkn_hiz_loop_end;
    if (hz) etr_vkn_hiz_loop_begin(arg, w);
    if (!(o == &g_real && g_preorder && e - s > 1 && po_run(o, w, ctx, arg, s, e))) run_plain(o, w, ctx, arg, s, e, NULL, NULL);   // [5.14 30.11] DM_VK_NATIVE_PREORDER
    if (hz) etr_vkn_hiz_loop_end(ctx);
}
// pk: [5.5f.12] a checked call's keys (po_run: the predicted class of record i - s in bits 28..29) and where the coming draw's goes
// (the thread's check state: no TLS access a draw), else NULL
static void run_plain(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e, const uint32_t *pk, int *pred) {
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
        if (o == &g_real && etr_vkn_hiz_surf) etr_vkn_hiz_surf(lo2, (uint32_t)(q0 >> 16 & 0x3ffff), q1);   // [5.4г]
        if (pk) *pred = (int)(pk[i - s] >> 28 & 3);   // [5.5f.12]
        o->drawc(st, e24, P2, par, n, geo, U64(P2, 0), slotw);
        if (o == &g_real && etr_vkn_hiz_surf_end) etr_vkn_hiz_surf_end();
        if (slot) o->report((void *)(uintptr_t)U64(ctx, 0x6c8), 1, U64(g_base, G_REPB) + ((uint64_t)slot << 5));
    }
    if (o != &g_real) return;   // (counted once: not the journal runs of =2)
    if (e > s) atomic_fetch_add_explicit(&c_st[ETR_LP_SURF], (uint64_t)(e - s), RLX);
    if (np) atomic_fetch_add_explicit(&c_st[ETR_LP_PROG], np, RLX);
    if (nc) atomic_fetch_add_explicit(&c_st[ETR_LP_CNT], nc, RLX);
}

// ---------------------------------------------------------------- [5.14 30.11] the pre-pass in program order (DM_VK_NATIVE_PREORDER, the header)
// Pass 1 walks the range in the engine's order and notes per record what the engine's loop would give its draw: the group key (program,
// the vertex format of the bind in force - the engine binds only when the program or the view-slot validity changes -, the validity, an
// occlusion slot or not: what picks the Vulkan pipeline) and the word ctx+0x6b8 at its draw. Pass 2 draws the records group by group (the
// groups in the order they first appear, each in the engine's order: stable), binds when the group's binding changes, sets ctx+0x6b8 to
// the noted word, and leaves ctx+0x6b8 / +0x6bc and the bound program as the engine's order leaves them (ctx+0x410 = -1 when the last
// view slot differs: the engine's own "changed" mark). Every draw of a checked call reports its class (hle_etr_vkn_draw.c ->
// etr_vkn_lpre_po_class): only depth "min" or only "max" draws (stencil off, no colour or a "в" writer: the SORT=3 rule) keep the result.
enum { PO_GMAX = 64, PO_NMAX = 1 << 16, PO_NOBIND = 0x1000 };
// sl / sseen: the last record of each occlusion slot (14 bits) and a generation mark - a later bracket of a slot decides its predicate (the
// Switch's last report wins), so grouping must not change which record of a shared slot comes last; a call where it would is drawn in
// the engine's order (counted). Per thread, on the heap (no big TLS).
typedef struct { uint32_t *key, *w6b8, *gid, *perm; int64_t cap; uint32_t *sl, *sseen, sgen; } po_buf;
// a checked call is running on this thread (po): draws reported, bad ones, the class of the first. [5.15е 1.12] one thread-local block
// (each __thread variable of a dlopen'ed library is its own TLSDESC call; po_note runs once a draw): LPTLS at a function's top
typedef struct { po_buf pb; int po, po_n, po_bad, po_cls, po_pv, po_pred, po_mis; } lp_tls;   // [5.5f.12] prediction on, the coming draw's, draws mispredicted
static __thread lp_tls t_lp;
#define LPTLS lp_tls *const LP __attribute__((unused)) = &t_lp
#define t_pb (LP->pb)
#define t_po (LP->po)
#define t_po_n (LP->po_n)
#define t_po_bad (LP->po_bad)
#define t_po_cls (LP->po_cls)
static _Atomic int g_po_off[3];                          // a loop kind found order-dependent: engine order from then on (sticky)
static _Atomic uint32_t g_po_clean[3];                   // checked calls of a kind without a bad draw (grouped once PO probation passed)
static uint32_t g_po_probe = 30;                         // DM_VK_NATIVE_PREORDER_PROBE: clean calls of a kind before it is grouped
static _Atomic uint64_t c_po[ETR_PO_N];
// [5.5f.12 2.12] the class prediction per kind: off after PO_SAFE_MAX calls predicted bad whose draws all reported fine (sticky)
enum { PO_SAFE_MAX = 16 };
static _Atomic int g_po_predoff[3]; static _Atomic uint32_t g_po_safe[3];
// [5.15з 2.12] (Fable review 14) threads inside a checked call: every draw asks etr_vkn_lpre_po_on, the shading's too - with none inside, the
// answer needs no TLS access (a thread inside one counted itself first, so its own answer is still its t_po)
static _Atomic int g_po_live;
int etr_vkn_lpre_po_on(void) { if (!atomic_load_explicit(&g_po_live, RLX)) return 0; LPTLS; return t_po; }
void etr_vkn_lpre_po_class(int cls) {
    LPTLS;   // [5.15е]
    if (!t_po) return;
    t_po_n++;
    if (LP->po_pv && cls != LP->po_pred) LP->po_mis++;   // [5.5f.12]
    if (cls != 1 && cls != 2) { t_po_bad++; return; }   // (ETR_SORT_C_MIN 1 / ETR_SORT_C_MAX 2: anything else depends on its place)
    if (t_po_cls < 0) t_po_cls = cls; else if (t_po_cls != cls) t_po_bad++;   // (min after max is not max after min)
}
static po_buf *pbuf(int64_t n) {
    LPTLS;   // [5.15е]
    po_buf *b = &t_pb;
    if (!b->sl && !(b->sl = calloc(2u << 14, 4))) return NULL;
    b->sseen = b->sl + (1u << 14);
    if (b->cap >= n) return b;
    const int64_t c = n < 4096 ? 4096 : n;
    uint32_t *k = realloc(b->key, (size_t)c * 16);
    if (!k) return NULL;
    b->key = k; b->w6b8 = k + c; b->gid = k + 2 * c; b->perm = k + 3 * c; b->cap = c;
    return b;
}
// the view slot of a record (the engine's reads) and the ctx+0x410 / +0x6bc writes of its step
static inline int32_t po_view(const uint8_t *L, uint64_t r0, uint32_t lo, uint32_t idx) {
    if (!(U64(PTR(L, 0xa8), 8 * (size_t)lo) & 1u << 18)) return -1;
    const uint8_t *t = PTR(L, 0x2528) + 12 * (size_t)idx;
    const uint32_t sub = (uint32_t)(r0 >> 61);
    int32_t v = I32(t, 0);
    if (sub && v != -1) v = (int32_t)((uint32_t)v + U16(t, 2 + 2 * (size_t)sub));
    return v;
}
static inline void po_view_step(uint8_t *ctx, int32_t v) {
    const int32_t cur = I32(ctx, 0x6bc);
    if (v == -1) { if (cur != -1) W32(ctx, 0x410, 0xffffffffu); }
    else if (cur != v && cur == -1) W32(ctx, 0x410, 0xffffffffu);
    W32(ctx, 0x6bc, (uint32_t)v);
}
static inline void po_bind(const etr_lpre_ops *o, uint8_t *st, uint32_t pi, uint32_t k) {
    const uint32_t lim = U32(g_base, G_LIM);
    const uint8_t *P = PTR(PTR(g_base, G_PROGT) + 0x68 * (size_t)pi, 0x60);
    const void *fmt = k && lim > k ? (const void *)PTR(PTR(g_base, G_FMT), 8 * (size_t)k) : NULL;
    o->prog(st, P, fmt, U64(P, 0));
}
static int po_run(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e) {
    LPTLS;   // [5.15е]
    const int64_t n = e - s;
    if (n > PO_NMAX || atomic_load_explicit(&g_po_off[w], RLX)) return 0;
    po_buf *b = pbuf(n);
    if (!b) { atomic_fetch_add_explicit(&c_po[ETR_PO_NOMEM], 1, RLX); return 0; }
    const uint8_t *L = PTR(arg, 0x18), *list = PTR(arg, 0x68);
    const uint32_t fw = U32(PTR(g_base, G_FW), 8);
    const uint32_t mask = ((fw << 15) & 0x20000) | (fw & 1) << 16 | (fw >> 3 & 1) << 18 | (fw & 2 ? 0xc000u : 0) | 0x3fff;
    const uint8_t *r0p = list + k_roff[w] + 32 * s;
    // pass 1: the engine's order
    const uint32_t lim = U32(g_base, G_LIM);
    uint32_t prog = 0, tog = 0, lo_prev = 0xffffffffu, kb = PO_NOBIND, w6 = U32(ctx, 0x6b8), gk[PO_GMAX], ng = 0, nch = 0, gcnt[PO_GMAX];
    int32_t v_last = I32(ctx, 0x6bc);
    int many = 0;
    // [5.5f.12 2.12] the class each draw will report, before anything is recorded (the header): the word of the binding in force, the
    // colour targets; writer 0 / no storage (mode 3: a writer changes no class; a storing fragment stage is not known here - the report
    // catches it)
    const int pred_on = etr_vkn_sort_class && !atomic_load_explicit(&g_po_predoff[w], RLX);
    const uint32_t nrt = U32(ctx, 0x140);
    uint32_t pcls = pred_on ? (uint32_t)etr_vkn_sort_class(U64(ctx, 0x128), nrt, 0, 0, 3) & 3 : 1, pmask = 0;
    const uint8_t *r = r0p;
    for (int64_t i = 0; i < n; i++, r += 32) {
        const uint64_t q0 = U64(r, 0), q1 = U64(r, 8);
        const uint32_t lo = (uint32_t)(q0 & 0xffff), idx = (uint32_t)(q0 >> 16 & 0x3ffff);
        const int32_t v = po_view(L, q0, lo, idx); v_last = v;
        const uint32_t wv = v != -1, word = U32(PTR(L, 0x24b0) + 12 * (size_t)idx, 0), pi = word >> 22;
        if (((tog ^ wv) & 1) || (prog & 0xffff) != pi) {
            prog = pi; tog = wv; kb = word >> 10 & 0xfff; if (!(lim > kb)) kb = 0;   // (formats past the table: none, as 0)
            if (pred_on) pcls = (uint32_t)etr_vkn_sort_class(U64(PTR(PTR(g_base, G_PROGT) + 0x68 * (size_t)pi, 0x60), 0), nrt, 0, 0, 3) & 3;   // [5.5f.12] the bind's word
        }
        if (lo_prev != lo) { if (q1 & 1u << 30) w6 = U32(PTR(PTR(L, 0), 8 * (size_t)lo), 0); lo_prev = lo; }
        const uint32_t slotw = (q1 >> 14 & 0xffff) == 0x4000 ? 0 : ((uint32_t)(q1 >> 14) | 0x70000) & mask;
        // key: program 10 bits | the bound format 13 bits (PO_NOBIND: the binding from before the loop) | validity | slot
        const uint32_t key = pi | kb << 10 | wv << 23 | (uint32_t)((slotw & 0x3fff) != 0) << 24;
        b->key[i] = key | pcls << 28; b->w6b8[i] = w6; pmask |= 1u << pcls;   // [5.5f.12] (bits 28..29: the predicted class; the binding: bits 0..23)
        if (i && key != (b->key[i - 1] & 0x0fffffffu)) nch++;
        uint32_t g = 0; while (g < ng && gk[g] != key) g++;
        if (g == ng) { if (ng == PO_GMAX) { many = 1; g = 0; } else { gk[ng] = key; gcnt[ng] = 0; ng++; } }
        b->gid[i] = g; gcnt[g]++;
        if (slotw & 0x3fff) b->sl[slotw & 0x3fff] = (uint32_t)i;
    }
    const uint32_t e_pi = prog, e_k = kb, e_tog = tog, e_w6 = w6;
    // the grouping (records before the engine's first bind - program 0, no view slot - keep the binding from before the loop: they are a prefix, so
    // their groups appear first and are drawn before any bind)
    // [5.5f.12] grouped only when every draw is predicted one class "min" or one class "max" (else the engine's order, decided now)
    const int pred_good = !pred_on || pmask == 1u << 1 || pmask == 1u << 2;
    if (!pred_good) atomic_fetch_add_explicit(&c_po[ETR_PO_PRED], 1, RLX);
    int group = g_preorder == 1 && !many && ng > 1 && pred_good;
    if (group) {   // the engine's last record of every slot must stay the last of its slot (the reverse walk meets the grouped last first)
        uint32_t at[PO_GMAX], a = 0;
        for (uint32_t g = 0; g < ng; g++) { at[g] = a; a += gcnt[g]; }
        for (int64_t i = 0; i < n; i++) b->perm[at[b->gid[i]]++] = (uint32_t)i;
        for (int64_t j = n - 1; j >= 0 && group; j--) {
            const uint32_t i = b->perm[j]; const uint64_t q1 = U64(r0p + 32 * (size_t)i, 8);
            const uint32_t sw = (q1 >> 14 & 0xffff) == 0x4000 ? 0 : (uint32_t)(q1 >> 14) & 0x3fff;
            if (!sw || b->sseen[sw] == b->sgen + 1) continue;
            b->sseen[sw] = b->sgen + 1;
            if (b->sl[sw] != i) group = 0;
        }
        if (!group) atomic_fetch_add_explicit(&c_po[ETR_PO_SLOT], 1, RLX);
    }
    b->sgen++;
    const int probe = group && atomic_load_explicit(&g_po_clean[w], RLX) < g_po_probe;
    if (probe) group = 0;   // (after the slot check: probation counts calls that would be grouped)
    if (many) atomic_fetch_add_explicit(&c_po[ETR_PO_MANY], 1, RLX);
    atomic_fetch_add_explicit(&g_po_live, 1, RLX);   // [5.15з]
    t_po = 1; t_po_n = 0; t_po_bad = 0; t_po_cls = -1; LP->po_pv = pred_on; LP->po_mis = 0;
    if (!group) run_plain(o, w, ctx, arg, s, e, b->key, &LP->po_pred);
    else {
        uint8_t *st = ctx + 0x110;
        uint32_t bound = PO_NOBIND << 10;   // (pi | k << 10 | wv << 23 of the binding in force; the one from before the loop at first)
        uint64_t np = 0, nc = 0;
        int32_t v_ours = I32(ctx, 0x6bc);
        for (int64_t j = 0; j < n; j++) {
            const uint32_t i = b->perm[j];
            const uint8_t *q = r0p + 32 * (size_t)i;
            const uint64_t q0 = U64(q, 0), q1 = U64(q, 8);
            const uint32_t lo = (uint32_t)(q0 & 0xffff), idx = (uint32_t)(q0 >> 16 & 0x3ffff);
            const int32_t v = po_view(L, q0, lo, idx); v_ours = v;
            po_view_step(ctx, v);
            const uint32_t key = b->key[i], bk = key & 0xffffffu;
            if (bk != bound) { po_bind(o, st, key & 0x3ff, key >> 10 & 0x1fff); bound = bk; np++; }
            uint8_t par[16] __attribute__((aligned(8))) = {0};
            const uint16_t h = (uint16_t)(q0 >> 61); memcpy(par + 2, &h, 2);
            W32(par, 8, (uint32_t)(q1 >> 30 & 1)); W32(par, 12, (uint32_t)(q1 >> 44));
            const uint32_t slotw = (q1 >> 14 & 0xffff) == 0x4000 ? 0 : ((uint32_t)(q1 >> 14) | 0x70000) & mask;
            W32(par, 4, slotw);
            const uint8_t *geo = PTR(PTR(L, 0x2480) + 40 * (size_t)idx, (size_t)(q0 >> 58 & 0x38));
            if (U32(ctx, 0x6b8) != b->w6b8[i]) W32(ctx, 0x6b8, b->w6b8[i]);
            const uint32_t slot = slotw & 0x3fff;
            const uint8_t *e24 = PTR(L, 0x24b0) + 12 * (size_t)idx;
            if (slot) { o->reset((void *)(uintptr_t)U64(ctx, 0x6c8), 1); nc++; }
            const uint8_t *P2 = PTR(PTR(g_base, G_PROGT) + 0x68 * (size_t)(U32(e24, 0) >> 22), 0x60);
            if (etr_vkn_hiz_surf) etr_vkn_hiz_surf(lo, idx, q1);   // [5.4г] (po_run is the real loop only)
            LP->po_pred = (int)(key >> 28 & 3);   // [5.5f.12]
            o->drawc(st, e24, P2, par, (int32_t)(q0 >> 52 & 0xff), geo, U64(P2, 0), slotw);
            if (etr_vkn_hiz_surf_end) etr_vkn_hiz_surf_end();
            if (slot) o->report((void *)(uintptr_t)U64(ctx, 0x6c8), 1, U64(g_base, G_REPB) + ((uint64_t)slot << 5));
        }
        // leave what the engine's order leaves: the word, the view slot (0x410 marked when it differs), the binding in force
        if (v_ours != v_last) { W32(ctx, 0x410, 0xffffffffu); W32(ctx, 0x6bc, (uint32_t)v_last); }
        W32(ctx, 0x6b8, e_w6);
        const uint32_t eb = e_pi | e_k << 10 | (e_tog & 1) << 23;
        if (e_k != PO_NOBIND && bound != eb) { po_bind(o, st, e_pi, e_k); np++; atomic_fetch_add_explicit(&c_po[ETR_PO_REBIND], 1, RLX); }
        atomic_fetch_add_explicit(&c_st[ETR_LP_SURF], (uint64_t)n, RLX);
        if (np) atomic_fetch_add_explicit(&c_st[ETR_LP_PROG], np, RLX);
        if (nc) atomic_fetch_add_explicit(&c_st[ETR_LP_CNT], nc, RLX);
    }
    t_po = 0;
    atomic_fetch_sub_explicit(&g_po_live, 1, RLX);   // [5.15з]
    atomic_fetch_add_explicit(&c_po[ETR_PO_CALLS], 1, RLX);
    atomic_fetch_add_explicit(&c_po[ETR_PO_CH_ENG], nch, RLX);
    atomic_fetch_add_explicit(&c_po[ETR_PO_CH_GRP], ng ? ng - 1 : 0, RLX);
    atomic_fetch_add_explicit(&c_po[ETR_PO_CHECKED], (uint64_t)t_po_n, RLX);
    if (group) { atomic_fetch_add_explicit(&c_po[ETR_PO_GROUPED], 1, RLX); atomic_fetch_add_explicit(&c_po[ETR_PO_SURF], (uint64_t)n, RLX); }
    if (probe) atomic_fetch_add_explicit(&c_po[ETR_PO_PROBE], 1, RLX);
    if (LP->po_mis) atomic_fetch_add_explicit(&c_po[ETR_PO_MISPRED], (uint64_t)LP->po_mis, RLX);   // [5.5f.12]
    if (t_po_bad) {
        atomic_fetch_add_explicit(&c_po[ETR_PO_BAD], (uint64_t)t_po_bad, RLX);
        // [5.5f.12] a call predicted bad was drawn in the engine's order: expected. One predicted fine: the safety net of 5.14 (kind off)
        if (pred_good && g_preorder == 1 && !atomic_exchange(&g_po_off[w], 1))
            LOG(RED "[vkn] loop pre [5.14]: loop %c: %d of %d draws of a call depend on their place (not one depth class \"min\" / \"max\" without stencil and colour)%s%s: "
                "the engine's order for loop %c from now on", k_wn[w], t_po_bad, t_po_n, group ? " - this call was grouped" : "",
                pred_on ? " - MISPREDICTED by the class model (5.5f.12)" : "", k_wn[w]);
    } else if (t_po_n && g_preorder == 1 && pred_good) atomic_fetch_add_explicit(&g_po_clean[w], 1, RLX);
    if (!pred_good && !t_po_bad && t_po_n && atomic_fetch_add_explicit(&g_po_safe[w], 1, RLX) + 1 >= PO_SAFE_MAX && !atomic_exchange(&g_po_predoff[w], 1))   // [5.5f.12]
        LOG(RED "[vkn] loop pre [5.5f.12]: loop %c: %u calls predicted to hold a draw of another class drew none (the class model is wrong here): "
            "the prediction off for loop %c (grouping decided by the draws' reports, as 5.14)", k_wn[w], (unsigned)PO_SAFE_MAX, k_wn[w]);
    (void)e_tog;
    return 1;
}
void etr_vkn_lpre_po_stats(uint64_t out[ETR_PO_N]) { for (int k = 0; k < ETR_PO_N; k++) out[k] = atomic_load_explicit(&c_po[k], RLX); }
void etr_vkn_lpre_test_preorder(int mode, uint32_t probe) {
    g_preorder = mode; g_po_probe = probe;
    for (int w = 0; w < 3; w++) { atomic_store(&g_po_off[w], 0); atomic_store(&g_po_clean[w], 0); atomic_store(&g_po_predoff[w], 0); atomic_store(&g_po_safe[w], 0); }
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
    {   // [5.14 30.11] DM_VK_NATIVE_PREORDER (1 default; never with the 2.3 verify, which compares against the game's order)
        const char *pe = getenv("DM_VK_NATIVE_PREORDER"); int po = pe && *pe ? (int)strtol(pe, NULL, 0) : 1;
        if (po < 0 || po > 2) { LOG(RED "[vkn] DM_VK_NATIVE_PREORDER=%s: not 0 / 1 / 2: running 1", pe); po = 1; }
        const char *pp = getenv("DM_VK_NATIVE_PREORDER_PROBE"); if (pp && *pp) g_po_probe = (uint32_t)strtoul(pp, NULL, 0);
        g_preorder = m == 1 ? po : 0;
        if (m) LOG("[vkn] loop pre [5.14]: DM_VK_NATIVE_PREORDER=%d in effect %d = %s", po, g_preorder,
                   g_preorder == 1 ? "the records of a call drawn by program (groups in first-appearance order, stable), each kind after its first clean checked calls (_PROBE)" :
                   g_preorder == 2 ? "verify: the engine's order, every draw's class checked and the grouping counted" : m == 2 ? "off (the 2.3 verify compares against the game's order)" : "the engine's order");
    }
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
    if (g_preorder) {   // [5.14 30.11]
        static uint64_t pl[ETR_PO_N]; uint64_t p[ETR_PO_N], q[ETR_PO_N]; etr_vkn_lpre_po_stats(p);
        for (int k = 0; k < ETR_PO_N; k++) { q[k] = p[k] - pl[k]; pl[k] = p[k]; }
        LOG("%s[vkn] loop pre [5.14]/10s: DM_VK_NATIVE_PREORDER=%d: checked calls %.2f a frame (grouped %.2f, surfaces %.0f; probation %llu), pipeline-key changes a frame "
            "in the engine's order %.1f -> grouped %.1f, draws checked %llu, ORDER-DEPENDENT %llu (kinds off A %d B %d C %d), end rebinds %llu, a shared occlusion slot would change its last bracket %llu, too many groups %llu, no memory %llu; "
            "[5.5f.12] kept in the engine's order by the class prediction %llu calls, MISPREDICTED draws %llu (prediction off A %d B %d C %d)",
            q[ETR_PO_MISPRED] || atomic_load(&g_po_off[0]) || atomic_load(&g_po_off[1]) || atomic_load(&g_po_off[2]) ? RED : "", g_preorder, (double)q[ETR_PO_CALLS] / df, (double)q[ETR_PO_GROUPED] / df, (double)q[ETR_PO_SURF] / df, (unsigned long long)q[ETR_PO_PROBE],
            (double)q[ETR_PO_CH_ENG] / df, (double)q[ETR_PO_CH_GRP] / df, (unsigned long long)q[ETR_PO_CHECKED], (unsigned long long)q[ETR_PO_BAD],
            atomic_load(&g_po_off[0]), atomic_load(&g_po_off[1]), atomic_load(&g_po_off[2]), (unsigned long long)q[ETR_PO_REBIND], (unsigned long long)q[ETR_PO_SLOT], (unsigned long long)q[ETR_PO_MANY],
            (unsigned long long)q[ETR_PO_NOMEM], (unsigned long long)q[ETR_PO_PRED], (unsigned long long)q[ETR_PO_MISPRED],
            atomic_load(&g_po_predoff[0]), atomic_load(&g_po_predoff[1]), atomic_load(&g_po_predoff[2]));
    }
}
#endif
