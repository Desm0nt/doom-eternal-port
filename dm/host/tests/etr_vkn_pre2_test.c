// [ETERNAL route B] Host test of roadmap 5.4's first half (dm/host/hle_etr_vkn_pre2.c with hle_etr_vkn_merge.c), x86 Linux (WSL gcc), no
// Vulkan device. The neighbours are stubs; the visibility counter's region has vkn_vis.h's real layout, and the test plays the GPU's apply
// (instanceCount = 0 where this frame's pred says hidden) and the slot's next begin (the feedback).
//   sig      signature / prediction: N verdicts "hidden" in a row before a hold, a visible one resets, N = 0 holds everything, KEY = 1 adds the
//            slot; an entry of another surface in the same table place is not taken for it;
//   order    the grouping order: a stable permutation, groups in the order of their first draws, arrival order inside a group;
//   frames   two-phase "surface out from behind a corner": 8 surfaces of one program over 10 frames, 6 hidden then one of them visible
//            again - nothing held until the predictor has seen 2 verdicts, then the hidden ones go as ONE multi-draw; in the frame the
//            surface comes out its command in the multi-draw has instanceCount 1 after the apply (drawn that very frame), the next
//            frame it is drawn alone again; every frame the set of drawn surfaces = the visible ones (no surface lost, none extra);
//   groups   two programs interleaved: two multi-draws, each one's commands in arrival order;
//   verify   mode 2: the runs' records checked (0 mismatches), the draws one by one in the grouped order;
//   threads  two contexts recording on two threads while a third feeds verdicts into the shared table (TSan).
//   oom      [5.5f.7 2.12] (review 10) every malloc / realloc of a frame failed in turn (the failing allocator, ../../gfx/vkn/tests/
//            vkn_fail_alloc.h): a MIN frame of 12 draws without their full sets, a single such draw, an EQUAL frame of 10 held surfaces -
//            every draw recorded exactly once (its count among the commands), none lost, none "not drawn", the GPU's set exact.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_vis.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_merge.h"
#include "../hle_etr_vkn_pre2.h"
#include "../../gfx/vkn/tests/vkn_fail_alloc.h"   // [5.5f.7] (linked with -Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc)
void etr_vkn_merge_test_series_free(void);   // [5.5f.7] hle_etr_vkn_merge.c: the series scratch back to "never allocated"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the neighbours
int etr_vkn_mode(void) { return VKN_NATIVE; }
const vkn_dev *vkn_device(void) { return NULL; }
uint64_t etr_vkn_frame_presents(void) { return 0; }
void vkn_vis_c_host(int on) { (void)on; }
VkPipeline vkn_pso_get(const vkn_pso_key *k, const vkn_pso_src *s, int *built, uint64_t *ns) { (void)k; (void)s; (void)built; (void)ns; return VK_NULL_HANDLE; }
uint64_t vkn_pso_key_hash(const vkn_pso_key *k) { return 1 + k->word; }
VkShaderModule vkn_module_create(const uint32_t *w, size_t n) { (void)w; (void)n; return (VkShaderModule)(uintptr_t)0x77; }
enum { JMAX = 4096, CAP = 256 };
// what was recorded: kind 0 a plain draw, 1 a multi-draw (n commands from the region at rec), 2 a draw from one region record
typedef struct { int ctx, kind; uint32_t count, n, rec; uint64_t ibo; } jent;
static __thread jent t_j[JMAX]; static __thread int t_nj;
static __thread uint32_t t_cnt[JMAX]; static __thread int t_ncnt;   // [5.5f.7] the count of every draw command recorded (plain, a record, a run's)
static void cnt_add(uint32_t c) { if (t_ncnt < JMAX) t_cnt[t_ncnt++] = c; }
static __thread uint8_t t_ring[1 << 18]; static __thread size_t t_rused;
// the region of this thread's recording (vkn_vis.h layout: header, entries 4, records 5, shadows 1)
#define FOLD_BUF ((VkBuffer)(uintptr_t)0x98)
static __thread uint32_t t_reg[VKN_VIS_C_HDR + 10 * CAP]; static __thread uint32_t t_fn; static __thread int t_fmode = 1;
static uint32_t *ent(uint32_t i) { return t_reg + VKN_VIS_C_HDR + 4 * i; }
static uint32_t *rcd(uint32_t i) { return t_reg + VKN_VIS_C_HDR + 4 * CAP + 5 * i; }
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) {
    (void)cb; (void)first; (void)first_index; if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 0, p->count, 1, 0, p->ibo}; cnt_add(p->count); return 0;
}
void etr_vkn_draw_emit_end(int ctx) { (void)ctx; }
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu) {
    (void)ctx; if (t_rused + bytes > sizeof t_ring) t_rused = 0;
    *buf = (VkBuffer)(uintptr_t)0x99; *off = t_rused; *cpu = t_ring + t_rused; t_rused += (bytes + 15) & ~15ull; return 0;
}
int etr_vkn_vis_fold_mode(int ctx) { (void)ctx; return t_fmode; }
int etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    (void)ctx; if (!t_fmode || t_fn + n > CAP) return -1;
    *first = t_fn; *buf = FOLD_BUF; *off = 4ull * (VKN_VIS_C_HDR + 4 * CAP + 5 * t_fn); *cmd = rcd(t_fn); memset(ent(t_fn), 0, 16ull * n); t_fn += n; return 0;
}
void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src) { (void)ctx; uint32_t *e = ent(rec); e[0] = cw; e[1] = (uint32_t)src; e[2] = (uint32_t)(src >> 32); e[3] = 0; }
void etr_vkn_vis_fold_tag(int ctx, uint32_t rec, uint32_t tag) { (void)ctx; ent(rec)[3] = tag; }
void etr_vkn_vis_fold_note(int kind, uint32_t n) { (void)kind; (void)n; }
static uint32_t rec_of(VkDeviceSize ro) { return (uint32_t)((ro / 4 - VKN_VIS_C_HDR - 4 * CAP) / 5); }
int etr_vkn_draw_emit_rec(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, VkBuffer rb, VkDeviceSize ro, uint32_t *rw) {
    (void)cb; (void)first; CHECK(rb == FOLD_BUF);
    rw[0] = p->count; rw[1] = 1; rw[2] = 0; rw[3] = 0; rw[4] = 0;
    if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 2, p->count, 1, rec_of(ro), p->ibo};
    cnt_add(p->count);
    return 0;
}
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff) {
    (void)cb; (void)fx; (void)rbuf; (void)roff;
    CHECK(cbuf == FOLD_BUF || (cbuf == (VkBuffer)(uintptr_t)0x99 && !first->cls));   // ([5.4в] a MIN run without "в" conditions: its commands in the ring)
    if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 1, first->count, n, cbuf == FOLD_BUF ? rec_of(coff) : UINT32_MAX, first->ibo};
    for (uint32_t c = 0; c < n; c++) cnt_add(cbuf == FOLD_BUF ? rcd(rec_of(coff) + c)[0] : ((const uint32_t *)(const void *)(t_ring + coff))[5 * c]);   // [5.5f.7]
    return 0;
}

// ---- packets (the merge test's mergeable draw)
static etr_vkn_mprog g_mp;
static void mp_init(void) {
    memset(&g_mp, 0, sizeof g_mp); g_mp.ok = 1; g_mp.nvec = 4; g_mp.nf = 1; for (int k = 0; k < ETR_SORT_NDYN; k++) { g_mp.dword[k] = -1; g_mp.foot[k] = ETR_MRG_FOOT_ANY; }
    g_mp.dword[0] = 8; g_mp.dword[1] = 9; g_mp.vid_word = 10; g_mp.cond_word = -1; for (int k = 0; k < ETR_MRG_TEXN; k++) g_mp.tword[k] = -1;
}
static void mk(etr_vkn_pkt *p, etr_vkn_mx *x, int prog, int k) {   // surface k of program prog: its own stream offset, block, indices
    memset(p, 0, sizeof *p); memset(x, 0, sizeof *x);
    p->pipe = (VkPipeline)(uintptr_t)(0x10 + prog); p->pl = (VkPipelineLayout)(uintptr_t)0x20; p->set = (VkDescriptorSet)(uintptr_t)0x30; p->si = 2; p->ndyn = 3;
    p->dyn[0] = 0x1000 + 256u * (uint32_t)k; p->dyn[1] = 0x8000; p->dyn[2] = 0x400; p->nvb = 2; p->vb[0] = p->vb[1] = (VkBuffer)(uintptr_t)0x40;
    p->vbo[0] = 0x10000 + 16ull * (uint64_t)k; p->vbo[1] = 0x20000 + 12ull * (uint64_t)k;
    p->ib = (VkBuffer)(uintptr_t)(0x50 + prog); p->ibo = 0x600 + 6ull * (uint64_t)k; p->itype = VK_INDEX_TYPE_UINT16; p->count = 3 + (uint32_t)k; p->has_pc = 1;
    for (int b = 0; b < 32; b++) p->pc[b] = (uint8_t)(b + k);
    p->cls = ETR_SORT_C_EQUAL;
    x->mp = &g_mp; x->mpipe = (VkPipeline)(uintptr_t)(0x11 + prog); x->wset = (VkDescriptorSet)(uintptr_t)0x31; x->used = 3; x->stride[0] = 16; x->stride[1] = 12;
    x->rows[0] = 16; x->rows[1] = 32; x->rows[2] = 0; x->win[0] = 4096; x->win[1] = 4096; x->win[2] = 0;
}

// ---- sig
static void run_sig(void) {
    etr_vkn_pre2_test_reset(1, 2, 0);
    const uint32_t t = etr_vkn_pre2_sig((void *)0x1234, 0x5000, 30, 7);
    CHECK(t != 0); CHECK_EQ(t & 1, 0);
    CHECK_EQ(etr_vkn_pre2_sig((void *)0x1234, 0x5000, 30, 8), t);   // KEY = 0: the slot is not in it
    CHECK(etr_vkn_pre2_sig((void *)0x1234, 0x5000, 31, 7) != t); CHECK(etr_vkn_pre2_sig((void *)0x1238, 0x5000, 30, 7) != t);
    CHECK_EQ(etr_vkn_pre2_want(t), 0);
    // verdicts through a region: the record's word 1 after the apply
    for (int v = 0; v < 4; v++) {
        memset(t_reg, 0, sizeof t_reg); t_reg[3] = 1;
        ent(0)[0] = 8; ent(0)[3] = t; rcd(0)[1] = v == 3 ? 1 : 0;   // hidden, hidden, hidden, visible
        etr_vkn_pre2_feedback(7, t_reg, CAP, 1);
        CHECK_EQ(t_reg[VKN_VIS_C_READ], VKN_VIS_C_READ_MARK); CHECK_EQ(ent(0)[3], t);   // (read once: [5.15з] the header's mark, the entry as it was)
        CHECK_EQ(etr_vkn_pre2_want(t), v == 1 || v == 2);
        etr_vkn_pre2_feedback(7, t_reg, CAP, 1);   // (a second read changes nothing)
        CHECK_EQ(etr_vkn_pre2_want(t), v == 1 || v == 2);
    }
    CHECK_EQ(etr_vkn_pre2_stat("free_hidden"), 3); CHECK_EQ(etr_vkn_pre2_stat("free_visible"), 1); CHECK_EQ(etr_vkn_pre2_stat("slot_same"), 3);
    // mode 2 of the counter: the shadow word is the verdict
    memset(t_reg, 0, sizeof t_reg); t_reg[3] = 1; ent(0)[0] = 8; ent(0)[3] = t | 1; rcd(0)[1] = 1; t_reg[VKN_VIS_C_HDR + 9 * CAP] = 0;
    etr_vkn_pre2_feedback(7, t_reg, CAP, 2);
    memset(t_reg, 0, sizeof t_reg); t_reg[3] = 1; ent(0)[0] = 8; ent(0)[3] = t | 1;
    etr_vkn_pre2_feedback(7, t_reg, CAP, 2);
    CHECK_EQ(etr_vkn_pre2_want(t), 1); CHECK_EQ(etr_vkn_pre2_stat("held_hidden"), 2);
    // N = 0: everything; KEY = 1: the slot matters
    etr_vkn_pre2_test_reset(1, 0, 0); CHECK_EQ(etr_vkn_pre2_want(t), 1);
    etr_vkn_pre2_test_reset(1, 2, 1);
    CHECK(etr_vkn_pre2_sig((void *)0x1234, 0x5000, 30, 7) != etr_vkn_pre2_sig((void *)0x1234, 0x5000, 30, 8));
    // a different surface that lands on the same table place is not taken for this one
    etr_vkn_pre2_test_reset(1, 1, 0);
    uint32_t u = 0;
    for (uint32_t k = 1; k < 2000000 && !u; k++) { const uint32_t c = etr_vkn_pre2_sig((void *)0x1234, 0x5000 + 2ull * k, 30, 0); if (c != t && (((c | 1u) * 0x9e3779b1u) >> (32 - ETR_PRE2_TBITS)) == (((t | 1u) * 0x9e3779b1u) >> (32 - ETR_PRE2_TBITS))) u = c; }
    CHECK(u != 0);
    memset(t_reg, 0, sizeof t_reg); t_reg[3] = 1; ent(0)[0] = 8; ent(0)[3] = u; rcd(0)[1] = 0;
    etr_vkn_pre2_feedback(7, t_reg, CAP, 1);
    CHECK_EQ(etr_vkn_pre2_want(u), 1); CHECK_EQ(etr_vkn_pre2_want(t), 0);
}

// ---- order
static void run_order(void) {
    mp_init();
    enum { N = 9 };
    etr_vkn_pkt p[N]; etr_vkn_mx x[N]; const etr_vkn_pkt *pp[N]; const etr_vkn_mx *xp[N]; uint32_t ord[N];
    const int prog[N] = {0, 1, 0, 2, 1, 0, 2, 0, 1};
    for (int k = 0; k < N; k++) { mk(&p[k], &x[k], prog[k], k); pp[k] = &p[k]; xp[k] = &x[k]; }
    CHECK(etr_vkn_pre2_group(&p[0], &x[0]) == etr_vkn_pre2_group(&p[2], &x[2]));   // (a delta block and the offsets differ: one group)
    CHECK(etr_vkn_pre2_group(&p[0], &x[0]) != etr_vkn_pre2_group(&p[1], &x[1]));
    { etr_vkn_pkt q = p[0]; q.dyn[2] += 16; CHECK(etr_vkn_pre2_group(&q, &x[0]) != etr_vkn_pre2_group(&p[0], &x[0])); }   // (a non-delta offset)
    etr_vkn_pre2_order(pp, xp, N, ord);
    const uint32_t want[N] = {0, 2, 5, 7, 1, 4, 8, 3, 6};
    for (int k = 0; k < N; k++) CHECK_EQ(ord[k], want[k]);
}

// ---- frames: the surfaces of one program, the GPU's apply, the feedback
static uint32_t g_pred[64];
static void gpu_apply_and_feedback(int ctx) {
    t_reg[3] = t_fn;   // (vkn_vis c_end)
    for (uint32_t i = 0; i < t_fn; i++) { const uint32_t cw = ent(i)[0]; if (cw && !g_pred[(cw & 0x7fffffffu) - 1]) rcd(i)[1] = 0; }
    (void)ctx;
}
// one frame of n surfaces under slots 0..n-1 (pred = visibility THIS frame); the draw path's decision per draw as in draw_body:
// predicted -> held (etr_vkn_pre2_take), else drawn alone from its own record (tagged). Returns the surfaces drawn (GPU: instanceCount != 0).
static uint64_t frame(int ctx, int n, int prog0, int split, uint32_t *held_out) {
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)(0x1000 + ctx);
    t_fn = 0; t_nj = 0; memset(t_reg, 0, sizeof t_reg);
    uint32_t held = 0;
    for (int k = 0; k < n; k++) {
        const int prog = split && (k & 1) ? 1 : prog0;
        etr_vkn_pkt p; etr_vkn_mx x; mk(&p, &x, prog, k);
        const uint32_t tag = etr_vkn_pre2_sig((void *)(uintptr_t)(0x100 + prog), (uint64_t)k * 64, p.count, (uint32_t)k);
        x.cw = (uint32_t)k + 1; x.fold = 1; x.tag = tag;
        if (etr_vkn_pre2_want(tag) && etr_vkn_pre2_take(ctx, cb, &p, &x)) { held++; continue; }
        VkBuffer rb; VkDeviceSize ro; uint32_t *w, fi;   // drawn alone (the draw path's fold_rec)
        CHECK_EQ(etr_vkn_vis_fold_take(ctx, 1, &rb, &ro, &w, &fi), 0);
        etr_vkn_vis_fold_cond(ctx, fi, x.cw, 0); etr_vkn_vis_fold_tag(ctx, fi, tag);
        etr_vkn_draw_emit_rec(ctx, cb, &p, 0, rb, ro, w);
    }
    CHECK_EQ(etr_vkn_pre2_held(ctx), held);
    etr_vkn_pre2_flush(ctx, ETR_PRE2_W_PASS);   // the pass end
    CHECK_EQ(etr_vkn_pre2_held(ctx), 0);
    gpu_apply_and_feedback(ctx);
    // what the GPU draws: every command (plain records and multi-draw commands) with instanceCount != 0, by its surface (the slot)
    uint64_t drawn = 0; int recs = 0;
    for (int j = 0; j < t_nj; j++) {
        if (t_j[j].kind == 0) { drawn |= 1ull << 63; continue; }   // (a plain draw: must not happen here)
        for (uint32_t c = 0; c < t_j[j].n; c++) {
            const uint32_t r = t_j[j].rec + c, slot = (ent(r)[0] & 0x7fffffffu) - 1;
            recs++;
            if (rcd(r)[1]) drawn |= 1ull << slot;
        }
    }
    CHECK_EQ(recs, n);   // every surface has exactly one command
    etr_vkn_pre2_feedback(ctx, t_reg, CAP, 1);   // the slot's next begin
    if (held_out) *held_out = held;
    return drawn;
}
static int count_kind(int kind) { int c = 0; for (int i = 0; i < t_nj; i++) c += t_j[i].kind == kind; return c; }
static void run_frames(void) {
    mp_init(); etr_vkn_pre2_test_reset(1, 2, 0); t_fmode = 1;
    enum { NS = 8 };
    for (int f = 0; f < 10; f++) {
        uint64_t vis = 0;
        for (int s = 0; s < NS; s++) { g_pred[s] = s >= 6 || (s == 3 && f >= 6); if (g_pred[s]) vis |= 1ull << s; }
        uint32_t held = 0;
        const uint64_t drawn = frame(7, NS, 0, 0, &held);
        CHECK_EQ(drawn, vis);   // exact every frame: the visible ones drawn, the hidden ones not
        if (f < 2) { CHECK_EQ(held, 0); CHECK_EQ(count_kind(1), 0); }                                 // the predictor learns first
        else if (f <= 6) { CHECK_EQ(held, 6); CHECK_EQ(count_kind(1), 1); CHECK_EQ(count_kind(2), 2); }   // the 6 hidden ones in one multi-draw
        else { CHECK_EQ(held, 5); CHECK_EQ(count_kind(1), 1); CHECK_EQ(count_kind(2), 3); }           // surface 3 is out: alone from the next frame
        if (f == 6) {   // the frame it comes out: it was held (predicted hidden) and its command in the series has instanceCount 1
            int found = 0;
            for (int j = 0; j < t_nj; j++) if (t_j[j].kind == 1) for (uint32_t c = 0; c < t_j[j].n; c++) { const uint32_t r = t_j[j].rec + c; if (ent(r)[0] == 4) { found = 1; CHECK_EQ(rcd(r)[1], 1); CHECK_EQ(rcd(r)[0], 3 + 3); } }
            CHECK(found);
        }
    }
    CHECK_EQ(etr_vkn_pre2_stat("held_visible"), 1);   // surface 3 in frame 6
    CHECK_EQ(etr_vkn_pre2_stat("held_hidden"), 5 * 6 - 1 + 5 * 3 - 5 * 3 + 5 * 3);   // frames 2..6: 6 held (one visible in 6), 7..9: 5 held
    CHECK_EQ(etr_vkn_pre2_stat("runs"), 8); CHECK_EQ(etr_vkn_pre2_stat("lost"), 0);
    etr_vkn_pre2_census();
}
static void run_groups(void) {
    mp_init(); etr_vkn_pre2_test_reset(1, 0, 0); t_fmode = 1;   // (N = 0: every draw held)
    for (int s = 0; s < 10; s++) g_pred[s] = s % 3 == 0;
    frame(5, 10, 0, 1, NULL);
    CHECK_EQ(count_kind(1), 2); CHECK_EQ(count_kind(2), 0); CHECK_EQ(count_kind(0), 0);
    CHECK_EQ(t_j[0].n, 5); CHECK_EQ(t_j[1].n, 5);
    for (uint32_t c = 0; c < 5; c++) { CHECK_EQ(ent(t_j[0].rec + c)[0], 2 * c + 1); CHECK_EQ(ent(t_j[1].rec + c)[0], 2 * c + 2); }   // arrival order inside each
    // the commands: count, firstIndex, vertexOffset of each draw (relative to its run's first)
    for (uint32_t c = 0; c < 5; c++) { const uint32_t *r = rcd(t_j[1].rec + c); CHECK_EQ(r[0], 3 + 2 * c + 1); CHECK_EQ((int32_t)r[3], (int32_t)(2 * c)); CHECK_EQ(r[4], c); }
}
static void run_verify(void) {
    mp_init(); etr_vkn_pre2_test_reset(2, 0, 0); t_fmode = 1;
    for (int s = 0; s < 10; s++) g_pred[s] = 0;
    const uint64_t d = frame(5, 10, 0, 1, NULL);
    CHECK_EQ(d, 0);
    CHECK_EQ(count_kind(1), 0); CHECK_EQ(count_kind(2), 10);   // one by one, each from its record
    CHECK_EQ(etr_vkn_pre2_stat("checks"), 2); CHECK_EQ(etr_vkn_pre2_stat("bad"), 0);
    CHECK_EQ(ent(t_j[0].rec)[0], 1); CHECK_EQ(ent(t_j[5].rec)[0], 2);   // grouped order: program 0's then program 1's
}
static void *thr_rec(void *u) {
    const int ctx = (int)(intptr_t)u;
    for (int f = 0; f < 200; f++) frame(ctx, 12, ctx, 0, NULL);
    return NULL;
}
static void *thr_fb(void *u) {
    (void)u;
    static uint32_t w[VKN_VIS_C_HDR + 10 * CAP];
    for (int f = 0; f < 2000; f++) {
        memset(w, 0, sizeof w); w[3] = 16;
        for (uint32_t i = 0; i < 16; i++) { w[VKN_VIS_C_HDR + 4 * i] = i + 1; w[VKN_VIS_C_HDR + 4 * i + 3] = etr_vkn_pre2_sig((void *)(uintptr_t)0x900, i * 64ull, 3 + i, i); }
        etr_vkn_pre2_feedback(3, w, CAP, 1);
    }
    return NULL;
}
static void run_threads(void) {
    mp_init(); etr_vkn_pre2_test_reset(1, 2, 0);
    for (int s = 0; s < 64; s++) g_pred[s] = s & 1;
    pthread_t a, b, c;
    pthread_create(&a, NULL, thr_rec, (void *)(intptr_t)7); pthread_create(&b, NULL, thr_rec, (void *)(intptr_t)13); pthread_create(&c, NULL, thr_fb, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL); pthread_join(c, NULL);
    CHECK(etr_vkn_pre2_stat("held") > 0); CHECK_EQ(etr_vkn_pre2_stat("held_visible"), 0); CHECK_EQ(etr_vkn_pre2_stat("lost"), 0);
}
// ---- [5.4в 1.12] DM_VK_NATIVE_PRE2_MIN: the pre-pass's MIN draws (no condition, a writer), grouped by the streams' base class
static void mkmin(etr_vkn_pkt *p, etr_vkn_mx *x, int prog, int k, int cls_off) {   // surface k; cls_off: stream 1 of another base class
    mk(p, x, prog, k);
    p->cls = 0; p->wpl = (VkPipelineLayout)(uintptr_t)0x21; p->wset = (VkDescriptorSet)(uintptr_t)0x32; p->wdyn = 0;
    if (cls_off) p->vbo[1] += 12ull * 1000 + 4;   // (not a multiple of its stride apart: never one vertexOffset with the others)
}
static void run_group2(void) {
    mp_init();
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx;
    mkmin(&a, &ax, 0, 1, 0); mkmin(&b, &bx, 0, 7, 0);
    CHECK(etr_vkn_pre2_group2(&a, &ax, 1, 1) == etr_vkn_pre2_group2(&b, &bx, 1, 1));   // (offsets k x stride apart: one class)
    mkmin(&b, &bx, 0, 7, 1);
    CHECK(etr_vkn_pre2_group(&a, &ax) == etr_vkn_pre2_group(&b, &bx));                 // (as before 5.4в: one group)
    CHECK(etr_vkn_pre2_group2(&a, &ax, 1, 1) != etr_vkn_pre2_group2(&b, &bx, 1, 1));
    CHECK(etr_vkn_pre2_group2(&a, &ax, 1, 0) == etr_vkn_pre2_group2(&b, &bx, 1, 0));
    mkmin(&b, &bx, 0, 7, 0); b.wdyn = 256;
    CHECK(etr_vkn_pre2_group2(&a, &ax, 0, 1) == etr_vkn_pre2_group2(&b, &bx, 0, 1));
    CHECK(etr_vkn_pre2_group2(&a, &ax, 1, 1) != etr_vkn_pre2_group2(&b, &bx, 1, 1));   // (the writer's offset: a MIN list)
    // stream 0 lower in its buffer than stream 1's class: m is the smallest vbo / stride of the two
    mkmin(&a, &ax, 0, 2, 0); a.vbo[1] = 12ull * 3;   mkmin(&b, &bx, 0, 9, 0); b.vbo[1] = 12ull * 10;
    a.vbo[0] = 16ull * 100 + 16ull * 2; b.vbo[0] = 16ull * 100 + 16ull * 9;   // (both streams 7 x their stride apart)
    CHECK(etr_vkn_pre2_group2(&a, &ax, 1, 1) == etr_vkn_pre2_group2(&b, &bx, 1, 1));
}
static void min_frame(int ctx, int n, int set) {   // n MIN draws of programs 0 / 1 alternating, every third of another stream class
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)(0x700 + ctx);
    t_nj = 0;
    for (int k = 0; k < n; k++) {
        etr_vkn_pkt p; etr_vkn_mx x; mkmin(&p, &x, k & 1, k, k % 3 == 2);
        if (!set) p.set = VK_NULL_HANDLE;
        CHECK_EQ(etr_vkn_pre2_take_min(ctx, cb, &p, &x, ETR_SORT_C_MIN), 1);
        CHECK_EQ(etr_vkn_pre2_held_class(ctx), ETR_SORT_C_MIN);
    }
    etr_vkn_pre2_flush(ctx, ETR_PRE2_W_PASS);
}
static void run_min(void) {
    mp_init(); etr_vkn_pre2_test_reset(1, 2, 0); etr_vkn_pre2_test_min(1, 1); t_fmode = 1;
    CHECK_EQ(etr_vkn_pre2_held_class(4), ETR_SORT_C_KEEP);
    { etr_vkn_pkt p; etr_vkn_mx x; mkmin(&p, &x, 0, 0, 0); CHECK_EQ(etr_vkn_pre2_take_min(4, (VkCommandBuffer)(uintptr_t)0x704, &p, &x, ETR_SORT_C_EQUAL), 0); }
    // 12 draws: program 0 / 1 alternating; draws 2, 5, 8, 11 of another stream class
    min_frame(4, 12, 1);
    int draws = 0, runs = 0, singles = 0;
    for (int j = 0; j < t_nj; j++) { draws += (int)t_j[j].n; if (t_j[j].kind == 1) runs++; else singles++; CHECK(t_j[j].kind != 2); }
    CHECK_EQ(draws, 12); CHECK_EQ(runs + singles, 4);   // p0 A {0,4,6,10}, p1 A {1,3,7,9}, p0 B {2,8}, p1 B {5,11}: 4 runs, nothing alone
    CHECK_EQ(runs, 4);
    CHECK_EQ(etr_vkn_pre2_stat("min:held"), 12); CHECK_EQ(etr_vkn_pre2_stat("min:runs"), 4); CHECK_EQ(etr_vkn_pre2_stat("held"), 0);
    // VB=0 (as before 5.4в): the class B draws end their program's runs
    etr_vkn_pre2_test_min(1, 0);
    min_frame(4, 12, 1);
    CHECK(t_nj > 4);
    // a single draw without its full set: a run of one (never one by one); with its set: one by one
    etr_vkn_pre2_test_min(1, 1);
    min_frame(4, 1, 0); CHECK_EQ(t_nj, 1); CHECK_EQ(t_j[0].kind, 1); CHECK_EQ(t_j[0].n, 1);
    min_frame(4, 1, 1); CHECK_EQ(t_nj, 1); CHECK_EQ(t_j[0].kind, 0);
    // another class: the MIN list recorded first (an EQUAL draw taken after it)
    { VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x704; etr_vkn_pkt p; etr_vkn_mx x; t_nj = 0;
      mkmin(&p, &x, 0, 0, 0); CHECK_EQ(etr_vkn_pre2_take_min(4, cb, &p, &x, ETR_SORT_C_MIN), 1);
      mk(&p, &x, 0, 1); x.cw = 1; x.fold = 1; x.tag = 2; CHECK_EQ(etr_vkn_pre2_take(4, cb, &p, &x), 1);
      CHECK_EQ(t_nj, 1); CHECK_EQ(etr_vkn_pre2_held_class(4), ETR_SORT_C_EQUAL); CHECK_EQ(etr_vkn_pre2_held(4), 1);
      etr_vkn_pre2_flush(4, ETR_PRE2_W_PASS); CHECK_EQ(t_nj, 2); CHECK_EQ(etr_vkn_pre2_held_class(4), ETR_SORT_C_KEEP); }
    // =2: grouped, checked, one by one (the full sets)
    etr_vkn_pre2_test_reset(1, 2, 0); etr_vkn_pre2_test_min(2, 1);
    min_frame(4, 12, 1);
    CHECK_EQ(t_nj, 12); for (int j = 0; j < t_nj; j++) CHECK_EQ(t_j[j].kind, 0);
    CHECK_EQ(t_j[0].count, 3 + 0); CHECK_EQ(t_j[1].count, 3 + 4); CHECK_EQ(t_j[2].count, 3 + 6); CHECK_EQ(t_j[3].count, 3 + 10);   // p0 class A first, arrival order
    CHECK_EQ(etr_vkn_pre2_stat("min:checks"), 4); CHECK_EQ(etr_vkn_pre2_stat("min:bad"), 0);
    etr_vkn_pre2_test_min(0, 1);
    CHECK_EQ(etr_vkn_pre2_take_min(4, (VkCommandBuffer)(uintptr_t)0x704, &(etr_vkn_pkt){0}, &(etr_vkn_mx){0}, ETR_SORT_C_MIN), 0);   // (off)
    printf("min: ok\n");
}
// ---- [5.5f.7 2.12] review 10: no held draw lost when memory runs out
static int cnt_once(uint32_t c0, int n) {   // the counts c0 .. c0 + n - 1 each exactly once, nothing else
    int ok = t_ncnt == n;
    for (int k = 0; k < n && ok; k++) { int m = 0; for (int i = 0; i < t_ncnt; i++) m += t_cnt[i] == c0 + (uint32_t)k; ok = m == 1; }
    return ok;
}
static void oom_reset(int min_mode) {
    etr_vkn_pre2_test_reset(1, 0, 0); etr_vkn_pre2_test_min(min_mode, 1); etr_vkn_merge_test_series_free(); t_fmode = 1;   // (every list's memory freed: the frame allocates again)
}
static void oom_min(int ctx, int n) {   // n MIN draws without their full sets (the phone's 5.15б); a draw the list did not take goes its own way (the draw path's record)
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)(0x700 + ctx);
    t_nj = 0; t_ncnt = 0;
    for (int k = 0; k < n; k++) {
        etr_vkn_pkt p; etr_vkn_mx x; mkmin(&p, &x, k & 1, k, k % 3 == 2); p.set = VK_NULL_HANDLE;
        if (!etr_vkn_pre2_take_min(ctx, cb, &p, &x, ETR_SORT_C_MIN)) cnt_add(p.count);   // (not taken: drawn alone by the draw path)
    }
    etr_vkn_pre2_flush(ctx, ETR_PRE2_W_PASS);
}
static void run_oom(void) {
    mp_init();
    static const int kn[2] = {12, 1};
    int tried = 0, failed_any = 0;
    for (int q = 0; q < 2; q++) {
        const int n = kn[q];
        oom_reset(1); fa_count(); oom_min(9, n); const uint64_t calls = fa_calls(); fa_disarm();
        CHECK(calls >= 2); CHECK(cnt_once(3, n));
        for (uint64_t k = 1; k <= calls + 1; k++) {
            oom_reset(1);
            const uint64_t ns0 = etr_vkn_merge_stat("noset");
            fa_arm(k, 1); oom_min(9, n); const uint64_t nf = fa_failed(); fa_disarm();
            tried++; failed_any += nf > 0;
            const int ok = cnt_once(3, n);
            CHECK(ok); CHECK_EQ(etr_vkn_pre2_stat("min:lost"), 0); CHECK_EQ(etr_vkn_merge_stat("noset") - ns0, 0); CHECK_EQ(etr_vkn_pre2_held(9), 0);
            if (!ok) printf("oom: MIN frame of %d, allocation %llu of %llu failed: %d commands recorded\n", n, (unsigned long long)k, (unsigned long long)calls, t_ncnt);
        }
        // every allocation fails from the k-th on
        for (uint64_t k = 1; k <= calls; k++) {
            oom_reset(1); fa_arm(k, 0); oom_min(9, n); fa_disarm();
            CHECK(cnt_once(3, n)); CHECK_EQ(etr_vkn_pre2_stat("min:lost"), 0);
        }
    }
    // EQUAL: 10 held surfaces (N = 0), two programs; the GPU's apply and the records as frame() checks them (each surface one command)
    for (int s = 0; s < 10; s++) g_pred[s] = s % 3 == 0;
    oom_reset(0); fa_count(); frame(5, 10, 0, 1, NULL); const uint64_t calls = fa_calls(); fa_disarm();
    for (uint64_t k = 1; k <= calls + 1; k++) {
        for (int all = 0; all < 2; all++) {
            oom_reset(0);
            fa_arm(k, all ? 0 : 1); const uint64_t d = frame(5, 10, 0, 1, NULL); fa_disarm();
            CHECK_EQ(d, 0x249); CHECK_EQ(etr_vkn_pre2_stat("lost"), 0);
        }
    }
    printf("oom: %d frames with one allocation failed (%d of them hit), MIN 12 / 1 and EQUAL 10: every draw recorded once\n", tried, failed_any);
}
int main(void) {
    run_sig();
    run_group2();
    run_min();
    run_order();
    run_frames();
    run_groups();
    run_verify();
    run_threads();
    run_oom();   // [5.5f.7]
    printf("etr_vkn_pre2_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
