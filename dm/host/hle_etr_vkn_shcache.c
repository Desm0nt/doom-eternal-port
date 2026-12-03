// [ETERNAL route B] Package 4.6: the shadow cache (hle_etr_vkn_shcache.h has the rule, why it is exact, the switches). One context holds
// (CLUSTER_SETUP_SHADOWS); its state is written by the thread recording it only; the census reads atomics; the GPU-write registry is
// written by every recording thread (lock-free appends) and read under one mutex for its merged part.
#include "hle.h"
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_shcache.h"
#include "hle_etr_vkn_policy.h"   // [4.1] the family table (VKN_RB_SHCACHE: 0 on every class since 2.12)
#include "hle_etr_vkn_rsort.h"    // [Р8 2.12] the registry's sort

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// the doors of the draw path / the recorder / the core (weak: the host test links this file alone and gives its own)
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) __attribute__((weak));
void etr_vkn_draw_emit_end(int ctx) __attribute__((weak));
void etr_vkn_sort_flush(int ctx) __attribute__((weak));
int etr_vkn_rec_inside_pass_rect(etr_vkn_rec *r, const VkRect2D *rect) __attribute__((weak));
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why) __attribute__((weak));
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r) __attribute__((weak));
int vkn_rp_feedback_asp(vkn_rp_rec *r, const vkn_img *im, int asp) __attribute__((weak));   // [Р10 3.12] a held atlas copy: the pass hears its read first
vkn_img *vkn_rp_target0(const vkn_rp_rec *r) __attribute__((weak));
int vkn_rp_is_target(const vkn_rp_rec *r, const vkn_img *im) __attribute__((weak));
VkImageLayout vkn_rp_rest(const vkn_img *im) __attribute__((weak));
void vkn_rp_area_hint(vkn_rp_rec *r, const VkRect2D *u) __attribute__((weak));   // [4.1 29.11]
const vkn_dev *vkn_device(void) __attribute__((weak));
int vkn_block_alloc(int cls, uint64_t size, uint32_t align, vkn_block *out) __attribute__((weak));
void vkn_retire_block(const vkn_block *b) __attribute__((weak));
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) __attribute__((weak));   // [Р10 2.12] held clears
VkRect2D vkn_rp_clear_area(const vkn_rp_rec *r, int *full) __attribute__((weak));
void vkn_rp_clear_ds_rect(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *rect) __attribute__((weak));

enum { MAXD = 256, NSEQ = 8, NGRP = 64, NEV = 64, EVR = 16, LATE_R = 512, LATE_T = 64 };
enum { RB_N = 8, RB_CAP = 16384, MG_CAP = 3 * RB_CAP };

// ---------------------------------------------------------------- switches
static int g_mode = -1;   // -1 = not installed (the draw path never asks then)
static uint64_t g_budget = 4096ull << 10;
static uint32_t g_vn = 32;
static int g_clr = 1;   // [Р10 2.12] DM_VK_NATIVE_SHCACHE_CLEAR: page clears held as items
static int g_samp = 1;  // [Р10 3.12] DM_VK_NATIVE_SHCACHE_SAMPLE: the engine's page restores (depth copies inside the atlas) held as items
int etr_vkn_shc_mode(void) { return g_mode > 0 ? g_mode : 0; }
int etr_vkn_shc_sample_mode(void) { return g_mode > 0 && g_samp; }

// ---------------------------------------------------------------- the census
enum { S_HELD, S_SEQ, S_PAGES, S_KEPT_PAGES, S_KEPT_DRAWS, S_REDRAWN_PAGES, S_NEW_PAGES, S_DIFF_PAGES, S_NOPASS, S_SAVED_KB, S_UNCHECKED_PAGES,
       S_REF_NONE, S_REF_WSEQ, S_REF_OURS, S_REF_DIRTY, S_REF_OLD, S_OVERLAP, S_GROUPS_MANY, S_BARRIER_HELD, S_FULL, S_LOST, S_LATE, S_LATE_UNCHECKED,
       S_HASH_B, S_HASH_NS, S_V_CHECK, S_V_BAD, S_V_SKIP, S_EMIT_FAIL, S_DIRTY, S_REG_FULL, S_CLR_HELD, S_CLR_KEPT, S_CLR_OUT,
       // [Р10 3.12] who wrote the GPU-written ranges draws read; the vertex bytes read against those bound; the atlas copies; =2 with GPU bytes trusted
       S_GW_R0, S_GW_W0 = S_GW_R0 + ETR_SHC_R_N, S_GW_SZ0 = S_GW_W0 + ETR_SHC_W_N, S_VFOOT = S_GW_SZ0 + 3, S_VFULL, S_SAMP_HELD, S_SAMP_RAW, S_SAMP_WAR,
       S_SAMP_SELF, S_SAMP_PAGES, S_SAMP_KEPT, S_SAMP_EV, S_SAMP_BAR, S_SAMP_FB, S_LAG_PAGES, S_LAG_KEPT,
       // [shad 3.12] =2, each draw on its own (no page / reference rule in the way): its whole input with the GPU-written bytes trusted equal
       // to a draw of the previous recording's same sequence; pages whose draws all are; the size of the GPU-written range a draw reads
       S_PD_DRAWS, S_PD_EQ, S_PD_GW, S_PD_GW_EQ, S_PD_PAGES, S_PD_PAGES_EQ, S_GR_SZ0, S_GR_SZ3 = S_GR_SZ0 + 3,
       S_EV0, S_B0 = S_EV0 + ETR_SHC_EV_N, S_N = S_B0 + ETR_SHC_B_N };
static _Atomic uint64_t g_s[S_N], g_s_last[S_N];
#define SADD(k, v) atomic_fetch_add_explicit(&g_s[k], (uint64_t)(v), RLX)
static const char *const k_ev_name[ETR_SHC_EV_N] = {"draw", "outside", "barrier", "targets", "clear", "close", "vis"};
static const char *const k_b_name[ETR_SHC_B_N] = {"ok", "indirect", "vis", "fs storage", "geometry stage", "heaps", "address table", "gpu-written",
                                                    "registry busy", "budget", "samples the atlas", "no pipeline", "no resource",
                                                    "atlas copy, source not found"};
static const char *const k_r_name[ETR_SHC_R_N] = {"other", "uniform", "storage", "vertex", "index"};
static const char *const k_w_name[ETR_SHC_W_N] = {"other", "dispatch storage", "fill", "copy", "fragment storage", "our cull"};

// ---------------------------------------------------------------- XXH64 (Yann Collet's algorithm, BSD-2; written out here)
#define P1 11400714785074694791ull
#define P2 14029467366897019727ull
#define P3 1609587929392839161ull
#define P4 9650029242287828579ull
#define P5 2870177450012600261ull
static inline uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t round1(uint64_t acc, uint64_t in) { acc += in * P2; acc = rotl(acc, 31); return acc * P1; }
static inline uint64_t merge1(uint64_t acc, uint64_t v) { acc ^= round1(0, v); return acc * P1 + P4; }
uint64_t etr_vkn_shc_xxh64(const void *in, uint64_t n, uint64_t seed) {
    const uint8_t *p = in, *const end = p + n; uint64_t h;
    if (n >= 32) {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const uint8_t *const lim = end - 32;
        do { v1 = round1(v1, rd64(p)); v2 = round1(v2, rd64(p + 8)); v3 = round1(v3, rd64(p + 16)); v4 = round1(v4, rd64(p + 24)); p += 32; } while (p <= lim);
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = merge1(h, v1); h = merge1(h, v2); h = merge1(h, v3); h = merge1(h, v4);
    } else h = seed + P5;
    h += n;
    while (p + 8 <= end) { h ^= round1(0, rd64(p)); h = rotl(h, 27) * P1 + P4; p += 8; }
    if (p + 4 <= end) { h ^= (uint64_t)rd32(p) * P1; h = rotl(h, 23) * P2 + P3; p += 4; }
    while (p < end) { h ^= (*p) * P5; h = rotl(h, 11) * P1; p++; }
    h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
    return h;
}

// ---------------------------------------------------------------- the GPU-write registry (game address ranges, by frame)
typedef struct { _Atomic uint64_t lo, hi; _Atomic uint32_t kind; } rent;   // [Р10 3.12] kind: 1 << ETR_SHC_W_*
typedef struct { _Atomic uint32_t n; rent r[RB_CAP]; } rbucket;
static rbucket g_rb[RB_N];
static _Atomic uint64_t g_frame;
typedef struct { uint64_t lo, hi, kind; } rng;   // [Р10 3.12] kind: the writers' bits (or-ed when ranges merge)
static rng g_mgb[2][MG_CAP], *g_mg = g_mgb[0]; static uint32_t g_mgn; static pthread_mutex_t g_mg_mu = PTHREAD_MUTEX_INITIALIZER;   // [Р8] two buffers (the sort)
void etr_vkn_shc_gpu_wrote_k(uint64_t addr, uint64_t n, int kind) {
    if (g_mode <= 0 || !addr || !n) return;
    rbucket *b = &g_rb[atomic_load_explicit(&g_frame, RLX) % RB_N];
    const uint32_t k = atomic_fetch_add_explicit(&b->n, 1, RLX);
    if (k >= RB_CAP) { SADD(S_REG_FULL, 1); return; }
    atomic_store_explicit(&b->r[k].lo, addr, RLX);
    atomic_store_explicit(&b->r[k].kind, 1u << (kind > 0 && kind < ETR_SHC_W_N ? kind : 0), RLX);
    atomic_store_explicit(&b->r[k].hi, addr + n, memory_order_release);
}
void etr_vkn_shc_gpu_wrote(uint64_t addr, uint64_t n) { etr_vkn_shc_gpu_wrote_k(addr, n, ETR_SHC_W_OTHER); }
// a bucket's entries [from, n): 1 = one overlaps [lo, hi) (its writer bits and size in *wk / *wsz), 2 = one is being written (unknown),
// 3 = the bucket overflowed
static int bucket_hit(const rbucket *b, uint32_t from, uint64_t lo, uint64_t hi, uint32_t *wk, uint64_t *wsz) {
    uint32_t n = atomic_load_explicit(&b->n, memory_order_acquire); int out = 0;
    if (n > RB_CAP) { n = RB_CAP; out = 3; }
    for (uint32_t k = from; k < n; k++) {
        const uint64_t h = atomic_load_explicit(&b->r[k].hi, memory_order_acquire);
        if (!h) { if (!out) out = 2; continue; }
        const uint64_t l = atomic_load_explicit(&b->r[k].lo, RLX);
        if (l < hi && lo < h) { if (wk) *wk = atomic_load_explicit(&b->r[k].kind, RLX); if (wsz) *wsz = h - l; return 1; }
    }
    return out;
}
// 0 = no GPU write of [lo, hi) in the last frames, 1 = written (by *wk, a range of *wsz bytes), 2 = unknown (an entry being written / a full bucket)
static int reg_hit(uint64_t lo, uint64_t hi, uint32_t *wk, uint64_t *wsz) {
    const uint64_t f = atomic_load_explicit(&g_frame, RLX);
    int r1 = bucket_hit(&g_rb[f % RB_N], 0, lo, hi, wk, wsz); if (r1 == 1) return 1;
    int r2 = f ? bucket_hit(&g_rb[(f - 1) % RB_N], 0, lo, hi, wk, wsz) : 0; if (r2 == 1) return 1;
    pthread_mutex_lock(&g_mg_mu);
    uint32_t a = 0, z = g_mgn;   // the first merged range with hi > lo (coalesced: sorted by lo and by hi)
    while (a < z) { const uint32_t m = (a + z) / 2; if (g_mg[m].hi <= lo) a = m + 1; else z = m; }
    const int hit = a < g_mgn && g_mg[a].lo < hi;
    if (hit) { if (wk) *wk = (uint32_t)g_mg[a].kind; if (wsz) *wsz = g_mg[a].hi - g_mg[a].lo; }
    pthread_mutex_unlock(&g_mg_mu);
    if (hit) return 1;
    return r1 || r2 ? 2 : 0;
}
void etr_vkn_shc_frame_end(uint64_t frame) {
    if (g_mode <= 0) return;
    // the merged view of the frames before the new one (f-1 .. f-3: their appends are done; f-1 is also scanned whole by readers)
    pthread_mutex_lock(&g_mg_mu);
    uint32_t n = 0;
    for (uint64_t d = 1; d <= 3 && d <= frame; d++) {
        rbucket *b = &g_rb[(frame - d) % RB_N];
        uint32_t m = atomic_load_explicit(&b->n, memory_order_acquire); if (m > RB_CAP) m = RB_CAP;
        for (uint32_t k = 0; k < m && n < MG_CAP; k++) {
            const uint64_t h = atomic_load_explicit(&b->r[k].hi, memory_order_acquire);
            if (h) { g_mg[n].lo = atomic_load_explicit(&b->r[k].lo, RLX); g_mg[n].hi = h; g_mg[n].kind = atomic_load_explicit(&b->r[k].kind, RLX); n++; }
        }
    }
    {   // [Р8 2.12] radix (hle_etr_vkn_rsort.h): the frame's registry is thousands of ranges; qsort took a share of Р8's local_qsort
        static uint32_t cnt[8][256];   // (under g_mg_mu)
        rng *const other = g_mg == g_mgb[0] ? g_mgb[1] : g_mgb[0];
        g_mg = etr_rsort_u64(g_mg, other, n, sizeof *g_mg, cnt);
    }
    uint32_t w = 0;
    for (uint32_t k = 0; k < n; k++) { if (w && g_mg[k].lo <= g_mg[w - 1].hi) { if (g_mg[k].hi > g_mg[w - 1].hi) g_mg[w - 1].hi = g_mg[k].hi; g_mg[w - 1].kind |= g_mg[k].kind; } else g_mg[w++] = g_mg[k]; }
    g_mgn = w;
    pthread_mutex_unlock(&g_mg_mu);
    // the bucket two frames ahead is emptied (it held frame - 6: no reader looks at it, no writer is that late)
    rbucket *e = &g_rb[(frame + 2) % RB_N];
    uint32_t m = atomic_load_explicit(&e->n, RLX); if (m > RB_CAP) m = RB_CAP;
    for (uint32_t k = 0; k < m; k++) { atomic_store_explicit(&e->r[k].hi, 0, RLX); atomic_store_explicit(&e->r[k].kind, 0, RLX); }
    atomic_store_explicit(&e->n, 0, memory_order_release);
    atomic_store_explicit(&g_frame, frame, memory_order_release);
}

// ---------------------------------------------------------------- the context's state
// [Р10] clr: a held depth clear of rc (to depth). [Р10 3.12] wr: the texels it can write; samp / sr: a copy reading the atlas inside sr;
// seg: the barriers held over before it; la / lb / lok: =2 - the lanes with GPU-written bytes trusted
typedef struct { uint64_t a, b, la, lb; VkRect2D rc, wr, sr; uint8_t ok, clr, samp, lok, gw; uint16_t seg; float depth; } item;   // [shad 3.12] gw: read GPU-written bytes
typedef struct { item it[MAXD]; uint32_t n; uint64_t recno, epoch; const vkn_img *atlas; uint32_t wseq; uint8_t valid; } sref;
typedef struct { uint64_t lo[ETR_SHC_NR], hi[ETR_SHC_NR]; vkn_img *tex[ETR_SHC_NT]; uint32_t tseq[ETR_SHC_NT]; uint32_t nr, nt; } lin;
typedef struct { uint8_t full, dirty; uint32_t nr; VkRect2D rc[EVR]; } emev;   // a write of ours (or a dirty mark: full) since the refs
typedef struct { int on; vkn_block blk; uint64_t bytes; VkRect2D rc; } vjob;
typedef struct {
    etr_vkn_rec *r; VkCommandBuffer cb; vkn_img *atlas, *last_atlas; uint32_t n;
    etr_vkn_pkt pk[MAXD]; item it[MAXD]; lin li[MAXD];
    uint64_t recno; uint32_t ord, slot; uint64_t hashed;
    uint16_t seg;   // [Р10 3.12] barriers held over since the held list began
    sref ref[NSEQ];
    emev ev[NEV]; uint64_t epoch;
    // the late check of the last recording's kept pages
    uint64_t llo[LATE_R], lhi[LATE_R]; vkn_img *ltex[LATE_T]; uint32_t ltseq[LATE_T]; uint32_t lnr, lnt; uint8_t lover, lon;
    uint64_t lfr; uint32_t lsnap[2];
    vjob vj[2]; uint32_t vcount;
} shx;
static shx g_x;
static __thread int t_in;   // inside our own decision (its recorder calls must not decide again)

static int rect_overlap(const VkRect2D *a, const VkRect2D *b) {
    return (int64_t)a->offset.x < (int64_t)b->offset.x + b->extent.width && (int64_t)b->offset.x < (int64_t)a->offset.x + a->extent.width &&
           (int64_t)a->offset.y < (int64_t)b->offset.y + b->extent.height && (int64_t)b->offset.y < (int64_t)a->offset.y + a->extent.height &&
           a->extent.width && a->extent.height && b->extent.width && b->extent.height;
}
static int rect_eq(const VkRect2D *a, const VkRect2D *b) { return a->offset.x == b->offset.x && a->offset.y == b->offset.y && a->extent.width == b->extent.width && a->extent.height == b->extent.height; }
static void ev_push(shx *x, const VkRect2D *rc, uint32_t nr, int dirty) {
    emev *e = &x->ev[++x->epoch % NEV]; memset(e, 0, sizeof *e);
    e->dirty = (uint8_t)dirty;
    if (!rc || nr > EVR) { e->full = 1; return; }
    e->nr = nr; memcpy(e->rc, rc, sizeof *rc * nr);
}
static void mark_dirty(shx *x) { ev_push(x, NULL, 0, 1); SADD(S_DIRTY, 1); }

// ---------------------------------------------------------------- hashing
void etr_vkn_shc_h_begin(etr_vkn_shc_h *h) { memset(h, 0, offsetof(etr_vkn_shc_h, lo)); h->a = P5; h->b = P3; }
static inline void lanes(uint64_t *a, uint64_t *b, uint64_t v) { *a = rotl(*a ^ round1(0, v), 27) * P1 + P4; *b = rotl(*b + v * P2, 31) * P1; }
void etr_vkn_shc_h_u64(etr_vkn_shc_h *h, uint64_t v) { lanes(&h->a, &h->b, v); }
void etr_vkn_shc_h_bytes(etr_vkn_shc_h *h, const void *p, uint64_t n) { etr_vkn_shc_h_u64(h, n); etr_vkn_shc_h_u64(h, etr_vkn_shc_xxh64(p, n, 0)); }
void etr_vkn_shc_h_bad(etr_vkn_shc_h *h, int why) { if (!h->bad) h->bad = (uint8_t)why; }
void etr_vkn_shc_h_mem(etr_vkn_shc_h *h, const void *p, uint64_t n) { etr_vkn_shc_h_mem_k(h, p, n, ETR_SHC_R_OTHER); }
// [Р10 3.12] a range is only noted here (its length goes into the lanes in its place); h_end checks every range against the GPU-write
// registry first and hashes the bytes only when the draw is still checkable - before, a draw whose last range was GPU-written had all its
// earlier ranges hashed for nothing (s65: 854 MB / 100 ms of hashing in 10 s, every draw "gpu-written")
void etr_vkn_shc_h_mem_k(etr_vkn_shc_h *h, const void *p, uint64_t n, int kind) {
    if (!n) { etr_vkn_shc_h_u64(h, 0x5ee0); return; }
    if (h->bad || h->fin) return;   // (not checkable already: no more work)
    if (!p) { etr_vkn_shc_h_bad(h, ETR_SHC_B_NORES); return; }
    if (h->nr >= ETR_SHC_NR) { etr_vkn_shc_h_bad(h, ETR_SHC_B_BUDGET); return; }   // (the late check needs every range)
    const uint64_t lo = (uint64_t)(uintptr_t)p;
    h->lo[h->nr] = lo; h->hi[h->nr] = lo + n; h->rk[h->nr] = (uint8_t)(kind > 0 && kind < ETR_SHC_R_N ? kind : 0); h->nr++;
    // [Р10 2.12] the bytes and their length, not where they lie: the game's per-frame rings put the same constants at another address
    // every frame (the GPU reads the bytes: equal bytes = an equal draw); the late check keeps the ranges themselves
    etr_vkn_shc_h_u64(h, n);
}
void etr_vkn_shc_h_end(etr_vkn_shc_h *h) {
    if (h->fin) return;
    h->fin = 1;
    h->la = h->a; h->lb = h->b; h->lbad = h->bad;
    if (h->bad) return;
    shx *x = &g_x;
    int gw = 0, busy = 0; uint64_t sum = 0;
    for (uint32_t k = 0; k < h->nr; k++) {
        uint32_t wk = 0; uint64_t wsz = 0;
        const int rh = reg_hit(h->lo[k], h->hi[k], &wk, &wsz);
        sum += h->hi[k] - h->lo[k];
        if (rh == 1) { if (!gw) { h->gw_read = h->rk[k]; h->gw_wmask = (uint8_t)wk; h->gw_wsize = wsz; h->gw_rsize = h->hi[k] - h->lo[k]; } gw = 1; }
        else if (rh) busy = 1;
    }
    const int lag = g_mode == ETR_SHC_VERIFY;   // =2: the GPU-written bytes as the CPU sees them now go into la / lb (would the page be kept)
    if (gw || busy) { etr_vkn_shc_h_bad(h, gw ? ETR_SHC_B_GPUW : ETR_SHC_B_BUSY); if (!lag) return; }
    if (x->hashed + sum > g_budget) { etr_vkn_shc_h_bad(h, ETR_SHC_B_BUDGET); h->lbad = ETR_SHC_B_BUDGET; return; }
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (uint32_t k = 0; k < h->nr; k++) {
        const uint64_t v = etr_vkn_shc_xxh64((const void *)(uintptr_t)h->lo[k], h->hi[k] - h->lo[k], 0);
        if (!h->bad) etr_vkn_shc_h_u64(h, v);
        lanes(&h->la, &h->lb, v);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    x->hashed += sum; h->bytes += sum; SADD(S_HASH_B, sum); SADD(S_HASH_NS, (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)));
}
void etr_vkn_shc_h_samples(etr_vkn_shc_h *h, const VkRect2D *sr) {
    if (!sr || !g_samp) { etr_vkn_shc_h_bad(h, ETR_SHC_B_ATLAS); return; }
    h->samp = 1; h->sr = *sr;
}
void etr_vkn_shc_h_wrect(etr_vkn_shc_h *h, const VkRect2D *wr) { if (wr) { h->has_wr = 1; h->wr = *wr; } }
void etr_vkn_shc_h_vtx(etr_vkn_shc_h *h, uint64_t foot, uint64_t full) { h->vfoot += foot; h->vfull += full; }
void etr_vkn_shc_h_tex(etr_vkn_shc_h *h, vkn_img *im) {
    if (!im) { etr_vkn_shc_h_u64(h, 0x7e40); return; }
    const uint32_t s = __atomic_load_n(&im->wseq, __ATOMIC_ACQUIRE);
    etr_vkn_shc_h_u64(h, (uint64_t)(uintptr_t)im); etr_vkn_shc_h_u64(h, s);
    if (h->nt < ETR_SHC_NT) { h->tex[h->nt] = im; h->tseq[h->nt] = s; h->nt++; } else etr_vkn_shc_h_bad(h, ETR_SHC_B_BUDGET);
}

// ---------------------------------------------------------------- the atlas
vkn_img *etr_vkn_shc_atlas(int ctx, etr_vkn_rec *r) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || !r || !etr_vkn_rec_rp || !vkn_rp_target0 || !vkn_rp_is_target) return NULL;
    const vkn_rp_rec *rp = etr_vkn_rec_rp(r); if (!rp) return NULL;
    vkn_img *t = vkn_rp_target0(rp);
    if (!t || vkn_rp_is_target(rp, t) != 2) return NULL;   // (target0 is a colour target when there is one)
    if (t->d.levels != 1 || t->d.layers != 1 || t->d.w < 1024 || t->d.h < 1024 || t->d.samples != VK_SAMPLE_COUNT_1_BIT) return NULL;
    return t;
}
static uint32_t depth_bytes(VkFormat f) {
    switch (f) { case VK_FORMAT_D16_UNORM: case VK_FORMAT_D16_UNORM_S8_UINT: return 2;
                 case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return 4;
                 default: return 0; }
}

// ---------------------------------------------------------------- verify (=2): the page before and after its draws, compared later
static void img_barrier(VkCommandBuffer cb, vkn_img *im, VkImageLayout from, VkImageLayout to, int to_transfer) {
    VkImageMemoryBarrier b; memset(&b, 0, sizeof b); b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = to_transfer ? VK_ACCESS_MEMORY_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    b.dstAccessMask = to_transfer ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = im->img;
    b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, to_transfer ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, to_transfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}
static void page_copy(shx *x, const vjob *j, uint64_t at) {
    const VkImageLayout rest = vkn_rp_rest(x->atlas);
    img_barrier(x->cb, x->atlas, rest, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1);
    const VkBufferImageCopy c = {j->blk.off + at, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {j->rc.offset.x, j->rc.offset.y, 0}, {j->rc.extent.width, j->rc.extent.height, 1}};
    vkCmdCopyImageToBuffer(x->cb, x->atlas->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, j->blk.buf, 1, &c);
    img_barrier(x->cb, x->atlas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rest, 0);
    if (at) {   // the second copy: visible to the host when the slot's fence is done
        VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(x->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, NULL, 0, NULL);
    }
}
static int verify_begin(shx *x, const VkRect2D *rc) {   // 1 = the "before" copy is recorded (the pass is closed now)
    vjob *j = &x->vj[x->slot & 1];
    if (j->on || !vkn_device || !vkn_device() || !vkn_block_alloc || !vkn_rp_rest || !etr_vkn_rec_outside_pass_why) { SADD(S_V_SKIP, 1); return 0; }
    const uint32_t bpp = depth_bytes(x->atlas->d.format);
    VkRect2D r = *rc;
    if ((uint64_t)r.offset.x + r.extent.width > x->atlas->d.w || (uint64_t)r.offset.y + r.extent.height > x->atlas->d.h || r.offset.x < 0 || r.offset.y < 0) { SADD(S_V_SKIP, 1); return 0; }
    j->bytes = (uint64_t)r.extent.width * r.extent.height * bpp;
    if (!bpp || !j->bytes || vkn_block_alloc(VKN_ARENA_STAGING, 2 * j->bytes, 16, &j->blk)) { SADD(S_V_SKIP, 1); return 0; }
    j->rc = r; j->on = 1;
    etr_vkn_rec_outside_pass_why(x->r, VKN_RP_WHY_OTHER);
    page_copy(x, j, 0);
    return 1;
}
static void verify_end(shx *x) {
    etr_vkn_rec_outside_pass_why(x->r, VKN_RP_WHY_OTHER);
    page_copy(x, &x->vj[x->slot & 1], x->vj[x->slot & 1].bytes);
}
static void verify_done(shx *x, uint32_t slot) {   // the slot's last recording finished on the GPU
    vjob *j = &x->vj[slot & 1];
    if (!j->on) return;
    const uint8_t *p = j->blk.cpu;
    const int bad = p && memcmp(p, p + j->bytes, j->bytes) != 0;
    SADD(S_V_CHECK, 1);
    if (bad) {
        const uint64_t n = atomic_fetch_add_explicit(&g_s[S_V_BAD], 1, RLX);
        if (n < 8) LOG(RED "[vkn] shadow cache [4.6] verify: a page that would be kept differs from its redraw (atlas %ux%u, page %d,%d %ux%u) - the reuse is NOT exact here",
                       x->atlas ? x->atlas->d.w : 0, x->atlas ? x->atlas->d.h : 0, j->rc.offset.x, j->rc.offset.y, j->rc.extent.width, j->rc.extent.height);
    }
    if (vkn_retire_block) vkn_retire_block(&j->blk);
    j->on = 0;
}

// ---------------------------------------------------------------- the decision
static void invalidate_refs(shx *x) { for (int k = 0; k < NSEQ; k++) x->ref[k].valid = 0; }
static void late_add(shx *x, const lin *l) {
    for (uint32_t k = 0; k < l->nr; k++) { if (x->lnr < LATE_R) { x->llo[x->lnr] = l->lo[k]; x->lhi[x->lnr] = l->hi[k]; x->lnr++; } else x->lover = 1; }
    for (uint32_t k = 0; k < l->nt; k++) { if (x->lnt < LATE_T) { x->ltex[x->lnt] = l->tex[k]; x->ltseq[x->lnt] = l->tseq[k]; x->lnt++; } else x->lover = 1; }
}
static void late_check(shx *x) {   // the kept pages of the last recording against what was recorded after their decision
    if (!x->lon) return;
    int late = 0;
    for (int d = 0; d < 2 && !late; d++) {
        const uint64_t f = x->lfr >= (uint64_t)d ? x->lfr - (uint64_t)d : 0;
        const rbucket *b = &g_rb[f % RB_N];
        for (uint32_t k = 0; k < x->lnr && !late; k++) if (bucket_hit(b, x->lsnap[d], x->llo[k], x->lhi[k], NULL, NULL) == 1) late = 1;
    }
    for (uint32_t k = 0; k < x->lnt && !late; k++) if (__atomic_load_n(&x->ltex[k]->wseq, __ATOMIC_ACQUIRE) != x->ltseq[k]) late = 2;
    if (x->lover) SADD(S_LATE_UNCHECKED, 1);
    if (late) {
        const uint64_t n = atomic_fetch_add_explicit(&g_s[S_LATE], 1, RLX);
        if (n < 4) LOG(RED "[vkn] shadow cache [4.6]: a kept page's input was written after its decision (%s, recorded by another thread) - that frame may show a stale shadow; its pages are drawn again",
                       late == 1 ? "game memory by the GPU" : "a sampled image");
        invalidate_refs(x);
    }
    x->lon = 0; x->lnr = x->lnt = 0; x->lover = 0;
}
// [Р10 3.12] after an emitted atlas copy a barrier was held over (the engine ordered the copy's read before what follows it): the order is
// made again here - the pass ends and the read finishes before any later write (an execution dependency; the copy wrote nothing it reads)
static void samp_barrier(shx *x) {
    SADD(S_SAMP_BAR, 1);
    if (!vkn_device || !vkn_device() || !etr_vkn_rec_outside_pass_why) return;   // (the host test: counted only)
    etr_vkn_rec_outside_pass_why(x->r, VKN_RP_WHY_BARRIER);
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    vkCmdPipelineBarrier(x->cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
// [shad 3.12] =2: is each held draw's whole input - the GPU-written bytes trusted as the CPU sees them now - the same as a draw's of the
// previous recording's same sequence (any of them: order changes do not count)? The question R10 left open: the reference rule never got
// that far (every reference dirty: the page restores went outside the cache), so "would be kept 0" said nothing about the bytes.
static void pd_census(const shx *x, const sref *rf, const uint16_t *gof, uint32_t ng) {
    const int prev = rf && rf->recno + 1 == x->recno && rf->n;   // (rf->it holds the last recording's items whether or not it is valid)
    uint8_t gall[NGRP]; memset(gall, 1, sizeof gall);
    for (uint32_t i = 0; i < x->n; i++) {
        const item *it = &x->it[i];
        if (it->clr) continue;
        int eqd = 0;
        if (prev && it->lok) for (uint32_t k = 0; k < rf->n && !eqd; k++) eqd = rf->it[k].lok && !rf->it[k].clr && rf->it[k].la == it->la && rf->it[k].lb == it->lb;
        SADD(S_PD_DRAWS, 1); if (eqd) SADD(S_PD_EQ, 1);
        if (it->gw) { SADD(S_PD_GW, 1); if (eqd) SADD(S_PD_GW_EQ, 1); }
        if (!eqd) gall[gof[i] < NGRP ? gof[i] : NGRP - 1] = 0;
    }
    for (uint32_t g = 0; g < ng; g++) { SADD(S_PD_PAGES, 1); if (gall[g]) SADD(S_PD_PAGES_EQ, 1); }
}
static void decide(shx *x, int why) {
    const uint32_t n = x->n;
    if (!n) return;
    t_in = 1;
    SADD(S_SEQ, 1); SADD(S_EV0 + why, 1);
    const uint32_t ord = x->ord++;
    vkn_img *const atlas = x->atlas;
    // the groups (pages): equal rectangles; two different rectangles that overlap -> nothing is kept
    uint16_t gof[MAXD]; VkRect2D grc[NGRP]; uint32_t ng = 0; int ok_groups = 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t g = 0; while (g < ng && !rect_eq(&grc[g], &x->it[i].rc)) g++;
        if (g == ng) { if (ng == NGRP) { ok_groups = 0; g = NGRP - 1; SADD(S_GROUPS_MANY, 1); } else grc[ng++] = x->it[i].rc; }
        gof[i] = (uint16_t)g;
    }
    for (uint32_t a = 0; a < ng && ok_groups; a++) for (uint32_t b = a + 1; b < ng; b++) if (rect_overlap(&grc[a], &grc[b])) { ok_groups = 0; SADD(S_OVERLAP, 1); break; }
    // the reference: the previous recording's sequence of this number
    sref *rf = ord < NSEQ ? &x->ref[ord] : NULL;
    int refok = ok_groups && rf && rf->valid && rf->atlas == atlas;
    if (!refok && ok_groups) SADD(S_REF_NONE, 1);
    if (refok && rf->recno + 1 != x->recno) { refok = 0; SADD(S_REF_OLD, 1); }
    if (g_mode == ETR_SHC_VERIFY) pd_census(x, rf, gof, ng);   // [shad 3.12] (before the reference rules: lost / dirty references do not hide it)
    if (refok && __atomic_load_n(&atlas->wseq, __ATOMIC_ACQUIRE) != rf->wseq) { refok = 0; SADD(S_REF_WSEQ, 1); }   // another context / a copy / a clear wrote it
    if (refok && x->epoch - rf->epoch > NEV) { refok = 0; SADD(S_REF_OURS, 1); }
    for (uint64_t e = rf ? rf->epoch + 1 : 1; refok && e <= x->epoch; e++) if (x->ev[e % NEV].dirty) { refok = 0; SADD(S_REF_DIRTY, 1); }
    for (uint32_t k = 0; refok && k < rf->n; k++) {   // the reference's rectangles must not overlap ours unless equal
        for (uint32_t g = 0; g < ng; g++) if (!rect_eq(&grc[g], &rf->it[k].rc) && rect_overlap(&grc[g], &rf->it[k].rc)) { refok = 0; SADD(S_OVERLAP, 1); break; }
    }
    const int verify = g_mode == ETR_SHC_VERIFY;
    uint8_t keep[NGRP], gsamp[NGRP]; memset(keep, 0, sizeof keep); memset(gsamp, 0, sizeof gsamp);
    uint32_t nkeep = 0; int samp_kept = 0;
    for (uint32_t g = 0; g < ng; g++) {
        SADD(S_PAGES, 1);
        int good = 1, lgood = 1; uint32_t cn = 0;
        for (uint32_t i = 0; i < n; i++) if (gof[i] == g) { cn++; if (!x->it[i].ok) good = 0; if (!x->it[i].lok) lgood = 0; if (x->it[i].samp) gsamp[g] = 1; }
        if (gsamp[g]) SADD(S_SAMP_PAGES, 1);
        // [Р10 3.12] a page with an atlas copy: the reference had the same items (all of them: the same sequence), and none of our
        // emissions since it wrote what a copy of this page reads (the copy's source is outside every page of the sequence - held-time
        // rules - so the source is what it was when the reference read it; another context's write = wseq above)
        int base = refok && (!gsamp[g] || rf->n == n);
        // the reference's draws of the same page, in order (same: the checked lanes; lsame: =2 with GPU-written bytes trusted)
        uint32_t rn = 0; int same = 1, lsame = 1;
        if (base) {
            uint32_t i = 0;
            for (uint32_t k = 0; k < rf->n; k++) {
                if (!rect_eq(&rf->it[k].rc, &grc[g])) continue;
                while (i < n && gof[i] != g) i++;
                if (i >= n || rf->it[k].a != x->it[i].a || rf->it[k].b != x->it[i].b || !rf->it[k].ok) same = 0;
                if (i >= n || rf->it[k].la != x->it[i].la || rf->it[k].lb != x->it[i].lb || !rf->it[k].lok) lsame = 0;
                rn++; i++;
            }
        }
        int ours = 0, sev = 0;   // our own writes since the reference that reach this page / a source of its copies
        for (uint64_t e = base ? rf->epoch + 1 : x->epoch + 1; e <= x->epoch && !ours; e++) {
            const emev *ev = &x->ev[e % NEV];
            if (ev->full) ours = 1;
            for (uint32_t k = 0; k < ev->nr && !ours; k++) if (rect_overlap(&ev->rc[k], &grc[g])) ours = 1;
            for (uint32_t i = 0; i < n && gsamp[g] && !sev; i++) {
                if (gof[i] != g || !x->it[i].samp) continue;
                for (uint32_t k = 0; k < ev->nr; k++) if (rect_overlap(&ev->rc[k], &x->it[i].sr)) { sev = 1; break; }
            }
        }
        if (verify && base && rn && rn == cn && lgood && lsame && !ours && !sev) SADD(S_LAG_KEPT, 1);
        if (verify) SADD(S_LAG_PAGES, 1);
        if (!good) { SADD(S_UNCHECKED_PAGES, 1); SADD(S_REDRAWN_PAGES, 1); continue; }
        if (!base) { SADD(S_REDRAWN_PAGES, 1); continue; }
        if (!rn) { SADD(S_NEW_PAGES, 1); SADD(S_REDRAWN_PAGES, 1); continue; }
        if (!same || rn != cn) { SADD(S_DIFF_PAGES, 1); SADD(S_REDRAWN_PAGES, 1); continue; }
        if (ours) { SADD(S_REF_OURS, 1); SADD(S_REDRAWN_PAGES, 1); continue; }
        if (sev) { SADD(S_SAMP_EV, 1); SADD(S_REDRAWN_PAGES, 1); continue; }
        keep[g] = 1; nkeep++;
        if (gsamp[g]) { samp_kept = 1; SADD(S_SAMP_KEPT, 1); }
    }
    // record what is not kept (=2: everything; one would-be-kept page of one decision in g_vn is checked)
    int vg = -1;
    if (verify && nkeep && (x->vcount++ % (g_vn ? g_vn : 1)) == 0) for (uint32_t g = 0; g < ng && vg < 0; g++) if (keep[g]) vg = (int)g;
    if (vg >= 0 && !verify_begin(x, &grc[vg])) vg = -1;
    if (etr_vkn_sort_flush) etr_vkn_sort_flush(ETR_SHC_CTX);   // (draws the sort holds in an open pass of this context came before ours)
    int first = 1; uint32_t emitted = 0; VkRect2D erc[EVR]; uint32_t ner = 0; int efull = 0, sbar = 0;
    // [4.1 29.11] the pass plan's atlas area knows what comes: the union of the pages drawn now (kept pages stay out of it - their depth stays)
    vkn_rp_rec *const hrp = vkn_rp_area_hint && etr_vkn_rec_rp ? etr_vkn_rec_rp(x->r) : NULL;
    if (hrp) {
        VkRect2D hu = {{0, 0}, {0, 0}}; int hany = 0;
        for (uint32_t i = 0; i < n; i++) {
            const VkRect2D *q = &x->it[i].rc;
            if ((keep[gof[i]] && !verify) || !q->extent.width || !q->extent.height) continue;
            if (!hany) { hu = *q; hany = 1; continue; }
            const int64_t x0 = hu.offset.x < q->offset.x ? hu.offset.x : q->offset.x, y0 = hu.offset.y < q->offset.y ? hu.offset.y : q->offset.y;
            const int64_t x1a = (int64_t)hu.offset.x + hu.extent.width, x1b = (int64_t)q->offset.x + q->extent.width;
            const int64_t y1a = (int64_t)hu.offset.y + hu.extent.height, y1b = (int64_t)q->offset.y + q->extent.height;
            hu.offset.x = (int32_t)x0; hu.offset.y = (int32_t)y0;
            hu.extent.width = (uint32_t)((x1a > x1b ? x1a : x1b) - x0); hu.extent.height = (uint32_t)((y1a > y1b ? y1a : y1b) - y0);
        }
        vkn_rp_area_hint(hrp, hany ? &hu : NULL);
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t g = gof[i];
        if (keep[g] && !verify) { SADD(x->it[i].clr ? S_CLR_KEPT : S_KEPT_DRAWS, 1); continue; }
        if (!x->it[i].rc.extent.width || !x->it[i].rc.extent.height) { SADD(S_KEPT_DRAWS, 1); continue; }   // (an empty scissor draws nothing: exact to leave out)
        if (x->it[i].clr) {   // [Р10] a held page clear, in its place; the draws before it end their emission (a clear may make the driver forget binds)
            if (!first && etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ETR_SHC_CTX);
            if (!vkn_rp_clear_ds_rect || !etr_vkn_rec_rp) { SADD(S_EMIT_FAIL, 1); continue; }
            vkn_rp_clear_ds_rect(etr_vkn_rec_rp(x->r), 1, x->it[i].depth, 0, 0, &x->it[i].rc);
            first = 1; emitted++;
            int seen = 0; for (uint32_t k = 0; k < ner; k++) if (rect_eq(&erc[k], &x->it[i].rc)) seen = 1;
            if (!seen) { if (ner < EVR) erc[ner++] = x->it[i].rc; else efull = 1; }
            continue;
        }
        if (x->it[i].samp) {   // [Р10 3.12] an atlas copy: the pass hears the read as the draw path's fb_break says it (it may end the pass first)
            if (x->it[i].seg < x->seg) sbar = 1;
            if (vkn_rp_feedback_asp && etr_vkn_rec_rp && vkn_rp_feedback_asp(etr_vkn_rec_rp(x->r), atlas, 1)) {
                SADD(S_SAMP_FB, 1);
                if (!first && etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ETR_SHC_CTX);
                first = 1;
            }
        }
        if (!etr_vkn_rec_inside_pass_rect || etr_vkn_rec_inside_pass_rect(x->r, &x->it[i].rc)) { SADD(S_EMIT_FAIL, 1); continue; }
        if (etr_vkn_draw_emit) etr_vkn_draw_emit(ETR_SHC_CTX, x->cb, &x->pk[i], first, 0);
        first = 0; emitted++;
        int seen = 0; for (uint32_t k = 0; k < ner; k++) if (rect_eq(&erc[k], &x->it[i].rc)) seen = 1;
        if (!seen) { if (ner < EVR) erc[ner++] = x->it[i].rc; else efull = 1; }
    }
    if (emitted && !first && etr_vkn_draw_emit_end) etr_vkn_draw_emit_end(ETR_SHC_CTX);   // [Р10] (first: nothing drawn since the last clear)
    if (hrp) vkn_rp_area_hint(hrp, NULL);   // [4.1]
    if (vg >= 0) verify_end(x);
    if (sbar) samp_barrier(x);   // [Р10 3.12]
    if (emitted) ev_push(x, efull ? NULL : erc, efull ? EVR + 1 : ner, 0);
    else SADD(S_NOPASS, 1);
    SADD(S_KEPT_PAGES, nkeep);   // (=2: the pages that would be kept)
    if (!verify) {
        const uint32_t bpp = depth_bytes(atlas->d.format);
        for (uint32_t g = 0; g < ng; g++) if (keep[g]) SADD(S_SAVED_KB, ((uint64_t)grc[g].extent.width * grc[g].extent.height * bpp * 2) >> 10);
        if (nkeep) {   // the late check of these pages at the next recording
            for (uint32_t i = 0; i < n; i++) if (keep[gof[i]]) late_add(x, &x->li[i]);
            if (samp_kept) {   // [Р10 3.12] a kept copy read the atlas: another context writing it after the decision is a late writer
                if (x->lnt < LATE_T) { x->ltex[x->lnt] = atlas; x->ltseq[x->lnt] = __atomic_load_n(&atlas->wseq, __ATOMIC_ACQUIRE); x->lnt++; } else x->lover = 1;
            }
            x->lon = 1; x->lfr = atomic_load_explicit(&g_frame, RLX);
            for (int d = 0; d < 2; d++) { const uint64_t f = x->lfr >= (uint64_t)d ? x->lfr - (uint64_t)d : 0; uint32_t m = atomic_load_explicit(&g_rb[f % RB_N].n, memory_order_acquire); x->lsnap[d] = m > RB_CAP ? RB_CAP : m; }
        }
    }
    // the reference of the next recording
    if (rf) {
        memcpy(rf->it, x->it, sizeof *x->it * n); rf->n = n; rf->recno = x->recno; rf->atlas = atlas; rf->valid = 1;
        rf->wseq = __atomic_load_n(&atlas->wseq, __ATOMIC_ACQUIRE); rf->epoch = x->epoch;
    }
    x->n = 0; x->seg = 0;
    t_in = 0;
}

// ---------------------------------------------------------------- the draw path's doors
static void begin_held(shx *x, etr_vkn_rec *r, VkCommandBuffer cb, vkn_img *atlas) {
    x->r = r; x->cb = cb; x->atlas = atlas; x->last_atlas = atlas; x->seg = 0;
    if (__atomic_load_n(&atlas->wkeep1, __ATOMIC_RELAXED) != ETR_SHC_CTX + 1) __atomic_store_n(&atlas->wkeep1, (uint8_t)(ETR_SHC_CTX + 1), __ATOMIC_RELAXED);
}
// [Р10 3.12] a write over wr: a held copy that read there is decided first (it keeps its place before this write; the barrier after it,
// if one was held over, is made again)
static void war_check(shx *x, const VkRect2D *wr) {
    for (uint32_t k = 0; k < x->n; k++) if (x->it[k].samp && rect_overlap(wr, &x->it[k].sr)) { SADD(S_SAMP_WAR, 1); decide(x, ETR_SHC_EV_DRAW); return; }
}
int etr_vkn_shc_hold(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, vkn_img *atlas, const etr_vkn_pkt *p, const etr_vkn_shc_h *h_in, const VkRect2D *rect) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || !r || !cb || !atlas || !p || !h_in || !rect || t_in) return 0;
    shx *x = &g_x;
    etr_vkn_shc_h hh; const etr_vkn_shc_h *h = h_in;
    if (!h_in->fin) { hh = *h_in; etr_vkn_shc_h_end(&hh); h = &hh; }   // [Р10 3.12] (callers that did not end it: the ranges are checked and hashed now)
    if (x->n && (x->cb != cb || x->r != r)) { SADD(S_LOST, 1); x->n = 0; invalidate_refs(x); }   // (never: the close event decides)
    if (x->n && x->atlas != atlas) { SADD(S_LOST, 1); x->n = 0; invalidate_refs(x); }   // (never: a target change decides before the set changes)
    if (x->n >= MAXD) { decide(x, ETR_SHC_EV_DRAW); SADD(S_FULL, 1); mark_dirty(x); return 0; }
    const VkRect2D wr = h->has_wr ? h->wr : *rect;
    // [Р10 3.12] an atlas copy reading texels a held draw writes: not held (the engine's barrier between them is behind us) - decided
    // and recorded as before (the pass logic ends the pass before the read)
    if (h->samp) for (uint32_t k = 0; k < x->n; k++) if (rect_overlap(&x->it[k].wr, &h->sr)) { SADD(S_SAMP_RAW, 1); decide(x, ETR_SHC_EV_DRAW); mark_dirty(x); return 0; }
    war_check(x, &wr);
    if (!x->n) begin_held(x, r, cb, atlas);
    const int self = h->samp && rect_overlap(&wr, &h->sr);   // (a copy over its own source: no fixed point to rely on - drawn always)
    if (self) SADD(S_SAMP_SELF, 1);
    const uint32_t i = x->n++;
    x->pk[i] = *p;
    item *it = &x->it[i];
    it->a = h->a; it->b = h->b; it->la = h->la; it->lb = h->lb; it->rc = *rect; it->wr = wr; it->sr = h->samp ? h->sr : (VkRect2D){{0, 0}, {0, 0}};
    it->ok = h->bad == ETR_SHC_B_OK && !self; it->lok = h->lbad == ETR_SHC_B_OK && !self; it->samp = h->samp; it->seg = x->seg; it->clr = 0; it->depth = 0.0f;
    it->gw = h->bad == ETR_SHC_B_GPUW;
    lin *l = &x->li[i]; l->nr = h->nr; l->nt = h->nt;
    memcpy(l->lo, h->lo, sizeof *l->lo * h->nr); memcpy(l->hi, h->hi, sizeof *l->hi * h->nr);
    memcpy(l->tex, h->tex, sizeof *l->tex * h->nt); memcpy(l->tseq, h->tseq, sizeof *l->tseq * h->nt);
    SADD(S_HELD, 1); SADD(S_B0 + (h->bad < ETR_SHC_B_N ? h->bad : 0), 1);
    if (h->samp) SADD(S_SAMP_HELD, 1);
    if (h->bad == ETR_SHC_B_GPUW) {   // [Р10 3.12] who wrote what this draw read
        SADD(S_GW_R0 + (h->gw_read < ETR_SHC_R_N ? h->gw_read : 0), 1);
        for (int w = 0; w < ETR_SHC_W_N; w++) if (h->gw_wmask >> w & 1) SADD(S_GW_W0 + w, 1);
        SADD(S_GW_SZ0 + (h->gw_wsize < (64u << 10) ? 0 : h->gw_wsize < (1u << 20) ? 1 : 2), 1);
        SADD(S_GR_SZ0 + (h->gw_rsize < (4u << 10) ? 0 : h->gw_rsize < (64u << 10) ? 1 : h->gw_rsize < (1u << 20) ? 2 : 3), 1);   // [shad 3.12]
    }
    if (h->vfull) { SADD(S_VFOOT, h->vfoot); SADD(S_VFULL, h->vfull); }
    return 1;
}
int etr_vkn_shc_held(int ctx) { return ctx == ETR_SHC_CTX ? (int)g_x.n : 0; }
void etr_vkn_shc_dirty(int ctx, int why) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || t_in) return;
    shx *x = &g_x;
    if (x->n) decide(x, ETR_SHC_EV_DRAW);
    mark_dirty(x); SADD(S_B0 + (why > 0 && why < ETR_SHC_B_N ? why : 0), 1);
}
void etr_vkn_shc_event(int ctx, int ev) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || t_in || ev < 0 || ev >= ETR_SHC_EV_N) return;
    shx *x = &g_x;
    if (ev == ETR_SHC_EV_CLEAR) { if (x->n) decide(x, ev); mark_dirty(x); return; }   // (a clear whose target is unknown here: see etr_vkn_shc_clear)
    if (!x->n) return;
    if (ev == ETR_SHC_EV_BARRIER) { SADD(S_BARRIER_HELD, 1); if (x->seg < 0xffff) x->seg++; return; }   // [Р10 3.12] seg: an atlas copy before it needs it made again
    decide(x, ev);
}
void etr_vkn_shc_clear(int ctx, etr_vkn_rec *r, int depth) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || t_in) return;
    shx *x = &g_x;
    if (x->n) decide(x, ETR_SHC_EV_CLEAR);
    const vkn_img *t = etr_vkn_rec_rp && vkn_rp_target0 && r ? vkn_rp_target0(etr_vkn_rec_rp(r)) : NULL;
    if (depth && (!t || t == x->last_atlas || etr_vkn_shc_atlas(ctx, r))) mark_dirty(x);   // (a colour clear never reaches the depth atlas)
}
static int fmt_stencil(VkFormat f) { return f == VK_FORMAT_D16_UNORM_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_S8_UINT; }
int etr_vkn_shc_clear_ds(int ctx, etr_vkn_rec *r, int depth_on, float depth, int stencil_on) {   // [Р10 2.12] hle_etr_vkn_shcache.h
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || t_in) return 0;
    shx *x = &g_x;
    vkn_img *const atlas = g_clr && depth_on && r && vkn_rp_clear_area && vkn_rp_clear_ds_rect && etr_vkn_rec_cb && etr_vkn_rec_rp ? etr_vkn_shc_atlas(ctx, r) : NULL;
    VkCommandBuffer cb = VK_NULL_HANDLE; VkRect2D rc = {{0, 0}, {0, 0}}; int full = 1;
    if (atlas) { cb = etr_vkn_rec_cb(r); rc = vkn_rp_clear_area(etr_vkn_rec_rp(r), &full); }
    const int ok = atlas && cb && !full && rc.extent.width && rc.extent.height && !(stencil_on && fmt_stencil(atlas->d.format)) &&
                   (!x->n || (x->cb == cb && x->r == r && x->atlas == atlas)) && x->n < MAXD;
    if (!ok) { if (atlas) SADD(S_CLR_OUT, 1); etr_vkn_shc_clear(ctx, r, 1); return 0; }   // (as the clear always went)
    war_check(x, &rc);   // [Р10 3.12]
    if (!x->n) begin_held(x, r, cb, atlas);
    const uint32_t i = x->n++;
    memset(&x->pk[i], 0, sizeof x->pk[i]);
    uint32_t db; memcpy(&db, &depth, 4);
    x->it[i].a = round1(0xc1ea4ull, db) ^ P5; x->it[i].b = rotl(round1(P3, db), 17) ^ 0xc1ea4ull;   // (the value; the page is its rectangle)
    x->it[i].rc = rc; x->it[i].ok = 1; x->it[i].clr = 1; x->it[i].depth = depth;
    x->it[i].la = x->it[i].a; x->it[i].lb = x->it[i].b; x->it[i].lok = 1; x->it[i].wr = rc; x->it[i].samp = 0; x->it[i].seg = x->seg; x->it[i].gw = 0;   // [Р10 3.12]
    memset(&x->it[i].sr, 0, sizeof x->it[i].sr);
    x->li[i].nr = x->li[i].nt = 0;
    SADD(S_CLR_HELD, 1);
    return 1;
}
void etr_vkn_shc_targets(int ctx, uint32_t ncolor_bound, const vkn_img *depth) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX || t_in || !g_x.n) return;
    if (ncolor_bound || depth != g_x.atlas) decide(&g_x, ETR_SHC_EV_TARGETS);
}
void etr_vkn_shc_rec_begin(int ctx, uint32_t slot) {
    if (g_mode <= 0 || ctx != ETR_SHC_CTX) return;
    shx *x = &g_x;
    if (x->n) { SADD(S_LOST, 1); x->n = 0; invalidate_refs(x); }   // (never: a recording closes through the close event)
    verify_done(x, slot);
    late_check(x);
    x->recno++; x->ord = 0; x->slot = slot; x->hashed = 0;
}

// ---------------------------------------------------------------- install, census, tests
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_shc_install(void) {
    g_mode = etr_vkn_pol_int(VKN_RB_SHCACHE, "DM_VK_NATIVE_SHCACHE", ETR_SHC_OFF); if (g_mode < 0 || g_mode > 2) g_mode = ETR_SHC_OFF;   // [4.1] the table's default (off since 2.12, s65)
    const int kb = env_int("DM_VK_NATIVE_SHCACHE_KB", 4096); g_budget = (uint64_t)(kb > 0 ? kb : 0) << 10;
    const int vn = env_int("DM_VK_NATIVE_SHCACHE_VN", 32); g_vn = vn > 0 ? (uint32_t)vn : 1;
    g_clr = env_int("DM_VK_NATIVE_SHCACHE_CLEAR", 1) != 0;   // [Р10 2.12]
    g_samp = env_int("DM_VK_NATIVE_SHCACHE_SAMPLE", 1) != 0;   // [Р10 3.12]
    LOG("[vkn] shadow cache [4.6]: DM_VK_NATIVE_SHCACHE=%d (%s), _KB=%d, _VN=%u, [Р10] _CLEAR=%d (page clears held as items), _SAMPLE=%d (the engine's page restores - "
        "depth copies inside the atlas, rendertexcopy2ddepth - held as items when their source is known and no held draw writes it); CLUSTER_SETUP_SHADOWS draws into a depth-only atlas held while only atlas draws / "
        "barriers follow, a page kept when its draws hash the same as last frame and nothing else wrote it (exact: depth ops are idempotent); vertex streams checked over the index range only; "
        "far cascade halving not done (NX far slices have no dynamic models)",
        g_mode, g_mode == 0 ? "off" : g_mode == 1 ? "keep" : "verify: drawn, compared", kb, g_vn, g_clr, g_samp);
}
#define D(k) (atomic_load_explicit(&g_s[k], RLX) - atomic_load_explicit(&g_s_last[k], RLX))
void etr_vkn_shc_census(void) {
    if (g_mode <= 0) return;
    if (!D(S_HELD) && !D(S_DIRTY)) return;
    char bad[512]; int o = 0; bad[0] = 0;
    for (int k = 1; k < ETR_SHC_B_N; k++) if (D(S_B0 + k)) o += snprintf(bad + o, sizeof bad - (size_t)(o < (int)sizeof bad ? o : (int)sizeof bad), "%s%s %llu", o ? ", " : "", k_b_name[k], (unsigned long long)D(S_B0 + k));
    char evs[256]; int oe = 0; evs[0] = 0;
    for (int k = 0; k < ETR_SHC_EV_N; k++) if (D(S_EV0 + k)) oe += snprintf(evs + oe, sizeof evs - (size_t)(oe < (int)sizeof evs ? oe : (int)sizeof evs), "%s%s %llu", oe ? ", " : "", k_ev_name[k], (unsigned long long)D(S_EV0 + k));
    const double hms = (double)D(S_HASH_NS) / 1e6;
    LOG("%s[vkn] shadow cache/10s [4.6] (DM_VK_NATIVE_SHCACHE=%d): draws held %llu in %llu sequences (decided by: %s); pages %llu: kept %llu (draws skipped %llu, "
        "~%.1f MB load+store saved, sequences with no pass %llu), drawn %llu (new %llu, changed %llu, with an unchecked draw %llu); references lost: none %llu, old %llu, "
        "atlas written elsewhere %llu, by our other pages %llu, dirty %llu, overlapping pages %llu; unchecked draws: %s; draws written outside the cache %llu; "
        "barriers held over %llu; hashed %.1f MB in %.2f ms; late writers %llu%s; verify: checked %llu, MISMATCH %llu, skipped %llu; full %llu, lost %llu, emit fails %llu, registry full %llu; "
        "[Р10] page clears held %llu (kept %llu), atlas clears not held %llu; heaps = programs reading the bindless heaps by index",
        D(S_LATE) || D(S_V_BAD) || D(S_LOST) ? RED : "", g_mode, (unsigned long long)D(S_HELD), (unsigned long long)D(S_SEQ), oe ? evs : "-",
        (unsigned long long)D(S_PAGES), (unsigned long long)D(S_KEPT_PAGES), (unsigned long long)D(S_KEPT_DRAWS), (double)D(S_SAVED_KB) / 1024.0, (unsigned long long)D(S_NOPASS),
        (unsigned long long)D(S_REDRAWN_PAGES), (unsigned long long)D(S_NEW_PAGES), (unsigned long long)D(S_DIFF_PAGES), (unsigned long long)D(S_UNCHECKED_PAGES),
        (unsigned long long)D(S_REF_NONE), (unsigned long long)D(S_REF_OLD), (unsigned long long)D(S_REF_WSEQ), (unsigned long long)D(S_REF_OURS), (unsigned long long)D(S_REF_DIRTY),
        (unsigned long long)D(S_OVERLAP), o ? bad : "none", (unsigned long long)D(S_DIRTY), (unsigned long long)D(S_BARRIER_HELD),
        (double)D(S_HASH_B) / (1024.0 * 1024.0), hms, (unsigned long long)D(S_LATE), D(S_LATE_UNCHECKED) ? " (+ unchecked)" : "",
        (unsigned long long)D(S_V_CHECK), (unsigned long long)D(S_V_BAD), (unsigned long long)D(S_V_SKIP), (unsigned long long)D(S_FULL), (unsigned long long)D(S_LOST),
        (unsigned long long)D(S_EMIT_FAIL), (unsigned long long)D(S_REG_FULL), (unsigned long long)D(S_CLR_HELD), (unsigned long long)D(S_CLR_KEPT), (unsigned long long)D(S_CLR_OUT));
    {   // [Р10 3.12] the second line: who wrote what the unchecked draws read, the vertex bytes, the atlas copies, =2 with GPU bytes trusted
        char gr[160], gw[256]; int a = 0, b = 0; gr[0] = gw[0] = 0;
        for (int k = 0; k < ETR_SHC_R_N; k++) if (D(S_GW_R0 + k)) a += snprintf(gr + a, sizeof gr - (size_t)(a < (int)sizeof gr ? a : (int)sizeof gr), "%s%s %llu", a ? ", " : "", k_r_name[k], (unsigned long long)D(S_GW_R0 + k));
        for (int k = 0; k < ETR_SHC_W_N; k++) if (D(S_GW_W0 + k)) b += snprintf(gw + b, sizeof gw - (size_t)(b < (int)sizeof gw ? b : (int)sizeof gw), "%s%s %llu", b ? ", " : "", k_w_name[k], (unsigned long long)D(S_GW_W0 + k));
        LOG("[vkn] shadow cache/10s [Р10 3.12]: gpu-written draws by what read the range: %s; by its writer: %s; written range <64 KB %llu, <1 MB %llu, >=1 MB %llu; "
            "vertex streams read %.1f MB (index range) of %.1f MB bound; atlas copies (DM_VK_NATIVE_SHCACHE_SAMPLE=%d): held %llu in %llu pages (kept %llu; source written by our pages since %llu), "
            "not held - a held draw writes the source %llu; decided before a write over a held source %llu; source over its own page %llu; barriers made again %llu; "
            "pass ends for the read %llu; =2 with GPU-written bytes trusted (as the CPU sees them, a frame late): pages would be kept %llu of %llu",
            a ? gr : "-", b ? gw : "-", (unsigned long long)D(S_GW_SZ0), (unsigned long long)D(S_GW_SZ0 + 1), (unsigned long long)D(S_GW_SZ0 + 2),
            (double)D(S_VFOOT) / (1024.0 * 1024.0), (double)D(S_VFULL) / (1024.0 * 1024.0), g_samp, (unsigned long long)D(S_SAMP_HELD), (unsigned long long)D(S_SAMP_PAGES),
            (unsigned long long)D(S_SAMP_KEPT), (unsigned long long)D(S_SAMP_EV), (unsigned long long)D(S_SAMP_RAW), (unsigned long long)D(S_SAMP_WAR), (unsigned long long)D(S_SAMP_SELF),
            (unsigned long long)D(S_SAMP_BAR), (unsigned long long)D(S_SAMP_FB), (unsigned long long)D(S_LAG_KEPT), (unsigned long long)D(S_LAG_PAGES));
    }
    if (g_mode == ETR_SHC_VERIFY || D(S_GR_SZ0) || D(S_GR_SZ0 + 1) || D(S_GR_SZ0 + 2) || D(S_GR_SZ3) || D(S_B0 + ETR_SHC_B_COPYSRC))   // [shad 3.12]
        LOG("[vkn] shadow cache/10s [shad 3.12]: =2 each draw alone, its whole input with GPU-written bytes trusted (as the CPU sees them now): "
            "draws %llu, equal to a draw of the previous recording's same sequence %llu (of them reading GPU-written bytes %llu, equal %llu); pages %llu, "
            "all draws equal %llu; GPU-written range a draw reads <4 KB %llu, <64 KB %llu, <1 MB %llu, >=1 MB %llu; atlas copies with the source not found %llu",
            (unsigned long long)D(S_PD_DRAWS), (unsigned long long)D(S_PD_EQ), (unsigned long long)D(S_PD_GW), (unsigned long long)D(S_PD_GW_EQ),
            (unsigned long long)D(S_PD_PAGES), (unsigned long long)D(S_PD_PAGES_EQ), (unsigned long long)D(S_GR_SZ0), (unsigned long long)D(S_GR_SZ0 + 1),
            (unsigned long long)D(S_GR_SZ0 + 2), (unsigned long long)D(S_GR_SZ3), (unsigned long long)D(S_B0 + ETR_SHC_B_COPYSRC));
    for (int k = 0; k < S_N; k++) atomic_store_explicit(&g_s_last[k], atomic_load_explicit(&g_s[k], RLX), RLX);
}
uint64_t etr_vkn_shc_stat(const char *name) {
    static const struct { const char *n; int k; } t[] = {
        {"held", S_HELD}, {"seq", S_SEQ}, {"pages", S_PAGES}, {"kept_pages", S_KEPT_PAGES}, {"kept_draws", S_KEPT_DRAWS}, {"redrawn", S_REDRAWN_PAGES},
        {"new", S_NEW_PAGES}, {"diff", S_DIFF_PAGES}, {"nopass", S_NOPASS}, {"unchecked", S_UNCHECKED_PAGES}, {"ref_none", S_REF_NONE}, {"ref_wseq", S_REF_WSEQ},
        {"ref_ours", S_REF_OURS}, {"ref_dirty", S_REF_DIRTY}, {"ref_old", S_REF_OLD}, {"overlap", S_OVERLAP}, {"barrier", S_BARRIER_HELD}, {"full", S_FULL},
        {"lost", S_LOST}, {"late", S_LATE}, {"v_check", S_V_CHECK}, {"v_bad", S_V_BAD}, {"v_skip", S_V_SKIP}, {"emit_fail", S_EMIT_FAIL}, {"dirty", S_DIRTY},
        {"clr_held", S_CLR_HELD}, {"clr_kept", S_CLR_KEPT}, {"clr_out", S_CLR_OUT}, {"b_heap", S_B0 + ETR_SHC_B_HEAP},
        {"b_gpuw", S_B0 + ETR_SHC_B_GPUW}, {"b_budget", S_B0 + ETR_SHC_B_BUDGET}, {"b_indirect", S_B0 + ETR_SHC_B_INDIRECT}, {"hash_b", S_HASH_B},
        {"b_atlas", S_B0 + ETR_SHC_B_ATLAS}, {"gw_r_uniform", S_GW_R0 + ETR_SHC_R_UNIFORM}, {"gw_r_vertex", S_GW_R0 + ETR_SHC_R_VERTEX}, {"gw_r_index", S_GW_R0 + ETR_SHC_R_INDEX},
        {"gw_w_dispatch", S_GW_W0 + ETR_SHC_W_DISPATCH}, {"gw_w_copy", S_GW_W0 + ETR_SHC_W_COPY}, {"gw_w_other", S_GW_W0 + ETR_SHC_W_OTHER}, {"gw_big", S_GW_SZ0 + 2},
        {"gw_small", S_GW_SZ0}, {"vfoot", S_VFOOT}, {"vfull", S_VFULL}, {"samp_held", S_SAMP_HELD}, {"samp_raw", S_SAMP_RAW}, {"samp_war", S_SAMP_WAR},
        {"samp_self", S_SAMP_SELF}, {"samp_pages", S_SAMP_PAGES}, {"samp_kept", S_SAMP_KEPT}, {"samp_ev", S_SAMP_EV}, {"samp_bar", S_SAMP_BAR}, {"samp_fb", S_SAMP_FB},
        {"lag_pages", S_LAG_PAGES}, {"lag_kept", S_LAG_KEPT}, {"pd_draws", S_PD_DRAWS}, {"pd_eq", S_PD_EQ}, {"pd_gw", S_PD_GW}, {"pd_gw_eq", S_PD_GW_EQ},
        {"pd_pages", S_PD_PAGES}, {"pd_pages_eq", S_PD_PAGES_EQ}, {"gr_small", S_GR_SZ0}, {"gr_64k", S_GR_SZ0 + 1}, {"gr_1m", S_GR_SZ0 + 2}, {"gr_big", S_GR_SZ3},
        {"b_copysrc", S_B0 + ETR_SHC_B_COPYSRC}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, name)) return atomic_load_explicit(&g_s[t[i].k], RLX);
    return ~0ull;
}
void etr_vkn_shc_test_reset(int mode, uint32_t budget_kb) {
    g_mode = mode; g_budget = (uint64_t)budget_kb << 10; g_vn = 1; g_clr = 1; g_samp = 1;
    memset(&g_x, 0, sizeof g_x);
    for (int k = 0; k < S_N; k++) { atomic_store(&g_s[k], 0); atomic_store(&g_s_last[k], 0); }
    for (int b = 0; b < RB_N; b++) atomic_store(&g_rb[b].n, 0);
    pthread_mutex_lock(&g_mg_mu); g_mgn = 0; pthread_mutex_unlock(&g_mg_mu);
    atomic_store(&g_frame, 0);
}
