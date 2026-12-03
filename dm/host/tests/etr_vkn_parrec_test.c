// [ETERNAL route B, P3 27.11] Host test of dm/host/hle_etr_vkn_parrec.c (the pre-pass and the shading recorded in chunks) on the whole
// frame stack of etr_vkn_frame_test.c (included: its fake main, fake HLE, the mock Vulkan with its validator and held fences). The engine's
// two loops are C stand-ins with the image's structure: chunk i records into context [[arg] + 8 i] (its +0x6c8 command buffer); chunk 0
// sets the targets, clears the depth (pre-pass), draws a "setup" marker, asks the range, draws its surfaces, draws a "tail" marker;
// chunks >= 1 set the targets and draw their range. A surface = one push-constant word (inside the pass) that names it.
//   journal  6 frames serial (DM_VK_NATIVE_PARREC=0), 6 split (=1, K = 3), 6 with K = 4, 6 at =2: the draws the GPU runs, in the order of
//            the submitted buffers, are the same list every frame (setup, surfaces 0..n-1, tail; both loops, in context order); the split
//            frames carry part A + the chunks + the tail where DEPTH_OCCLUSION / OPAQUE stand; the validator stays clean (passes paired,
//            layouts at rest after every buffer, the depth clear before the chunks' loads); the two loops split at once on two threads (TSan);
//   short    a list below DM_VK_NATIVE_PARREC_MIN: not split (counted), the journal the same.
//   [5.11 30.11] the phase timeline line "parrec/10s phases" (both passes, their pairs) is written;
//   [5.18 30.11] bal  DM_VK_NATIVE_PARREC_BAL: the first 200 surfaces of the pre-pass are slow (100 us each): at BAL=0 the boundaries are the
//            equal thirds; at BAL=1 chunk 0 (the slow part) gets fewer surfaces after a few frames; the journal stays the same every frame.
//   [5.20 V0b 2.12] fsprog  DM_VK_NATIVE_FSPROG on split frames: every surface of both loops is a "draw" of the census (its size class by
//            its place, one of two pipelines); the parent, its 3 chunks and its tail are armed: the draws seen = the surfaces of the frame
//            (arrived = in spans = N_PRE / N_OP a frame read), no bind in another buffer, 36 chunk recordings and 12 tails armed, the
//            validator clean (queries begin and end inside each buffer's passes, pools reset outside them).
//   [jobs2 3.12] steal  DM_VK_NATIVE_PARREC_STEAL=1: 3 chunks + 2 pieces a pass (5 recorders + the tail), the slow head of the pre-pass
//            keeps the engine's thread busy, so the workers take the pieces; the journal stays the serial one every frame; then ONJOBS=1:
//            5 equal pieces, two threads of the test call the help as the game's idle workers would (some pieces recorded by them), the
//            journal the same; TSan sees the claims, the helpers and the split's wait.
// Build + run: dm/host/tests/etr_vkn_test.sh (plain, ASan, TSan).
#define main etr_vkn_frame_test_main
#include "etr_vkn_frame_test.c"
#undef main
#include "../hle_etr_vkn_parrec.h"
#include "../hle_etr_vkn_ctx.h"
#include "../../gfx/vkn/vkn_mprof.h"   // [fps 29.11] the split recordings in the profiler
#include "../hle_etr_vkn_fsprog.h"      // [5.20 V0b] run_fsprog
#include "../../gfx/vkn/vkn_rpass.h"

enum { N_PRE = 1000, N_OP = 700, L_PRE = 0x300028, L_OP = 0x100008, M_SETUP = 900000, M_TAIL = 910000 };
typedef struct { uint64_t blk_ptr, cnt_ptr; int32_t i, limit; uint32_t z18, z1c; } fjob;
static uint8_t *g_list[2]; static uint8_t g_arg[2][0x200] __attribute__((aligned(16))); static uint64_t g_ctxarr[2][2]; static uint8_t g_zero[64];
static int32_t g_n[2] = {N_PRE, N_OP}; static _Atomic int g_rt_skipped; static VkPipelineLayout g_pl;
#ifndef CHECK_EQ   // [5.18] (the frame test has CHECK only)
#define CHECK_EQ(a, b) CHECK((long long)(a) == (long long)(b))
#endif
static int g_slow;   // [5.18] run_bal: the pre-pass surfaces 0..199 take 100 us each
static int g_fsp;    // [5.20 V0b] run_fsprog: every surface is a draw of the census
static VkPipeline fsp_pipe(int w, uint32_t s) { return (VkPipeline)(uintptr_t)(0x5000u + (uint32_t)w * 16u + (s / 30u % 2u)); }   // (a class change at a multiple of 100 inside a pipeline stretch: a cut by size)
static int fsp_count(uint32_t s) { return (int)(100u + (s / 100u % 3u) * 500u); }   // 100 / 600 / 1100 indices: size classes 0 / 1 / 2
static void marker(void *cb, uint32_t v) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); CHECK(r != NULL); if (!r) return;
    CHECK(etr_vkn_rec_inside_pass(r) == 0);
    vkCmdPushConstants(etr_vkn_rec_cb(r), g_pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &v);   // (the surface's "draw": the validator wants no pipeline for it)
}
static void fake_rb(void *jv, void *av, int w) {
    const fjob *j = jv; uint8_t *arg = av; const int i = j->i;
    uint8_t *ctx = (uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)*(const uint64_t *)arg)[i];
    void *cb = (void *)(uintptr_t)*(const uint64_t *)(ctx + 0x6c8);
    const uint8_t *list = *(uint8_t *const *)(arg + (w ? 0xc8 : 0x68));
    const tex_t *col[1] = {&g_tex[w ? 7 : 5]};
    // the engine's SetRenderTargets wrapper (0x3288d9c) calls NVN only when the context's cache (here +0x980) names other targets: chunk 0
    // sets them, the chunks run on a copy of that context and skip it (fast36: the chunks had no targets, the world was dropped)
    const uint64_t tid = 0x5254000000ull + (uint64_t)w;
    if (i == 0 || *(uint64_t *)(ctx + 0x980) != tid) { setrt(cb, 1, col, &g_tex[CTX_N]); *(uint64_t *)(ctx + 0x980) = tid; } else g_rt_skipped++;
    if (i == 0) { if (!w) cleards(cb); marker(cb, M_SETUP + (uint32_t)w); }   // chunk 0's setup
    const uint64_t rg = etr_vkn_parrec_range(jv, arg, list, (uint32_t)i, (uint32_t)w);
    for (uint32_t s = (uint32_t)rg; s < (uint32_t)(rg >> 32); s++) {
        if (g_slow && !w && s < 200) { const uint64_t t = vkn_now_ns(); while (vkn_now_ns() - t < 100000) {} }
        marker(cb, (uint32_t)w * 10000u + s);
        if (g_fsp) {   // [5.20 V0b] the census's view of a draw: it arrives, its pipeline is bound (the pass is open: the marker opened it)
            etr_vkn_rec *r = etr_vkn_rec_cur(cb);
            if (r) { const int ci = etr_vkn_rec_ctx_index(r); etr_vkn_fsprog_draw(ci, fsp_count(s), 0); etr_vkn_fsprog_bind(ci, etr_vkn_rec_cb(r), fsp_pipe(w, s)); }
        }
    }
    if (i == 0) marker(cb, M_TAIL + (uint32_t)w);            // chunk 0's tail
}
static void fake_pre(void *j, void *a) { fake_rb(j, a, 0); }
static void fake_op(void *j, void *a) { fake_rb(j, a, 1); }
static void record_pr(int c, int f) {
    if (c != 5 && c != 7) { record(c, f); return; }
    const int w = c == 7;
    *(uint64_t *)(g_ctx[c] + 0x6c8) = (uint64_t)(uintptr_t)cbuf(c, f & 1);   // the context's current command buffer (the engine's +0x6c8)
    fjob j; memset(&j, 0, sizeof j); j.i = 0; j.limit = 1;
    fake_rb(&j, g_arg[w], w);
}
static void *worker_pr(void *a) { const job *j = a; for (int c = j->t; c < CTX_N; c += 3) record_pr(c, j->f); return NULL; }
// the draws the GPU runs this frame: every submit since `from` in order, each buffer's draws since its begin
static int journal(uint64_t from, uint32_t *out, int cap) {
    int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = from > mk_ev_base ? from : mk_ev_base; s < mk_seq; s++) {
        const mk_ev *e = &mk_evs[s - mk_ev_base];
        if (e->op != MK_E_SUBMIT) continue;
        uint64_t b = s; while (b > mk_ev_base && !(mk_evs[b - mk_ev_base].op == MK_E_BEGIN_CB && mk_evs[b - mk_ev_base].cb == e->cb)) b--;
        for (uint64_t q = b; q < s; q++) { const mk_ev *d = &mk_evs[q - mk_ev_base]; if (d->cb == e->cb && d->op == MK_E_PUSH && n < cap) out[n++] = d->u[0]; }
    }
    pthread_mutex_unlock(&mk_mu);
    return n;
}
static uint32_t g_want[N_PRE + N_OP + 8]; static int g_nwant;
static int pr_frame(int f, int nbuf_expect) {
    const int slot = f & 1;
    uint64_t from; pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; from = mk_seq; pthread_mutex_unlock(&mk_mu);   // (nothing records between frames: the log starts again)
    for (int c = 0; c < CTX_N; c++) { CHECK(swait(&g_slot_sync[c][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); begin(cbuf(c, slot)); }
    pthread_t t[3]; job jb[3];
    for (int i = 0; i < 3; i++) { jb[i] = (job){i, f}; pthread_create(&t[i], NULL, worker_pr, &jb[i]); }
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    VkCommandBuffer last[64]; const uint32_t nl = vkn_mtf_last_submit(last, 64);
    const int pro = (int)nl == nbuf_expect + 1;   // (a prologue first: images entering their resting layout)
    if (nbuf_expect && (int)nl != nbuf_expect && !pro) printf("FAIL frame %d: %u buffers in the flush, want %d\n", f, nl, nbuf_expect);
    if (nbuf_expect) CHECK((int)nl == nbuf_expect || pro);
    const int idx = acquire(&g_win, &g_acq_sync); present(&g_win, idx);
    if (f >= 1) CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    static uint32_t got[N_PRE + N_OP + 64];
    const int n = journal(from, got, (int)(sizeof got / sizeof *got));
    int same = n == g_nwant;
    for (int k = 0; same && k < n; k++) same = got[k] == g_want[k];
    if (!same) { printf("FAIL frame %d: journal of %d draws, want %d", f, n, g_nwant); for (int k = 0; k < n && k < 12; k++) printf(" %u", got[k]); printf("\n"); }
    CHECK(same);
    return (int)nl - pro;
}
static void pr_setup(void) {
    // the switches of fast36 on (their defaults): the present without CPU waits, the wrapper twins, one vertex-buffer bind, the folded visibility
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "1", 1); setenv("DM_VK_NATIVE_WRAP", "1", 1); setenv("DM_VK_NATIVE_VB1", "1", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1);
    setup(NULL);
    { const VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
      const VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
      CHECK(vkn_device() && vkCreatePipelineLayout(vkn_device()->dev, &li, NULL, &g_pl) == VK_SUCCESS); }
    for (int w = 0; w < 2; w++) {
        g_list[w] = calloc(1, (size_t)(w ? L_OP : L_PRE) + 64);
        *(int32_t *)(g_list[w] + (w ? L_OP : L_PRE)) = g_n[w];
        g_ctxarr[w][0] = (uint64_t)(uintptr_t)g_ctx[w ? 7 : 5];
        *(uint64_t *)g_arg[w] = (uint64_t)(uintptr_t)g_ctxarr[w];
        *(uint64_t *)(g_arg[w] + 8) = (uint64_t)(uintptr_t)g_zero;               // the drawing-mode flags (byte 8 = 0)
        *(uint64_t *)(g_arg[w] + (w ? 0xc8 : 0x68)) = (uint64_t)(uintptr_t)g_list[w];
    }
    // the journal every frame must show: DEPTH_OCCLUSION's then OPAQUE's (array order)
    g_nwant = 0;
    for (int w = 0; w < 2; w++) { g_want[g_nwant++] = M_SETUP + (uint32_t)w; for (int s = 0; s < g_n[w]; s++) g_want[g_nwant++] = (uint32_t)w * 10000u + (uint32_t)s; g_want[g_nwant++] = M_TAIL + (uint32_t)w; }
}
static void run_parrec(void) {
    pr_setup();
    etr_vkn_parrec_test_steal(0, 2, 20, 0);   // [jobs2] (the P3 counts below: no pieces)
    uint64_t st0[4], st1[4];
    int f = 0;
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 0, 3, 256);
    for (int k = 0; k < 6; k++) CHECK(pr_frame(f++, CTX_N) == CTX_N);                 // serial: 13 buffers
    etr_vkn_parrec_stats(st0); CHECK(st0[0] == 0 && st0[1] == 0);
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 3, 256);
    for (int k = 0; k < 6; k++) CHECK(pr_frame(f++, CTX_N + 2 * 4) == CTX_N + 8);     // split: + (3 chunks + a tail) x 2
    etr_vkn_parrec_stats(st1); CHECK(st1[0] - st0[0] == 6); CHECK(st1[1] - st0[1] == 6); CHECK(st1[2] - st0[2] == 36); CHECK(st1[3] == 0);
    {   // [fps 29.11] the split recordings reach the profiler (their bottom stamp in the tail): 13 recordings a frame, 2 switches a split frame
        vkn_mprof_stats ps; vkn_mprof_stats_get(&ps);
        fprintf(stderr, "mprof: recs %llu switches %llu ts %llu unready %llu frames_gpu %llu\n", (unsigned long long)ps.recs, (unsigned long long)ps.switches,
                (unsigned long long)ps.ts_recs, (unsigned long long)ps.ts_unready, (unsigned long long)ps.frames_gpu);
        CHECK(vkn_mprof_on); CHECK(ps.switches == 12); CHECK(ps.ts_unready == 0);
        CHECK(ps.recs == 12ull * CTX_N + (vkn_mprof_level() >= 1 ? 36 : 0));   // (level >= 1: the 36 chunk recordings are profiled too)
    }
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 4, 256);
    for (int k = 0; k < 6; k++) CHECK(pr_frame(f++, CTX_N + 2 * 5) == CTX_N + 10);    // K = 4
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 2, 3, 256);
    int split_frames = 0;
    for (int k = 0; k < 6; k++) split_frames += pr_frame(f++, 0) == CTX_N + 8;        // =2: every other frame
    CHECK(split_frames == 3);
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 3, 2000);
    for (int k = 0; k < 2; k++) CHECK(pr_frame(f++, CTX_N) == CTX_N);                  // the lists are shorter than _MIN: serial
    CHECK(g_rt_skipped > 0);   // (the chunks did skip SetRenderTargets: the inherited targets carried them)
    etr_vkn_parrec_census();
    vkn_mtf_stats ms; vkn_mtf_stats_get(&ms);
    fprintf(stderr, "parrec: splits %llu, chained %llu, refused %llu, lost %llu\n", (unsigned long long)ms.splits, (unsigned long long)ms.chained, (unsigned long long)ms.split_fail, (unsigned long long)st1[3]);
    CHECK(ms.split_fail == 0); CHECK(ms.chain_lost == 0);
    etr_vkn_parrec_test_stop();
    CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [5.18 30.11] the boundaries by cost: equal at BAL=0, chunk 0 (the slow surfaces) shorter at BAL=1; the journal the same every frame
static void run_bal(void) {
    pr_setup();
    etr_vkn_parrec_test_steal(0, 2, 20, 0);
    int f = 0; g_slow = 1;
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 3, 256); etr_vkn_parrec_test_bal(0);
    for (int k = 0; k < 4; k++) CHECK(pr_frame(f++, CTX_N + 2 * 4) == CTX_N + 8);
    int32_t b[8];
    CHECK_EQ(etr_vkn_parrec_bounds(0, b, 8), 3); CHECK_EQ(b[0], 0); CHECK_EQ(b[1], N_PRE / 3); CHECK_EQ(b[2], 2 * N_PRE / 3); CHECK_EQ(b[3], N_PRE);
    etr_vkn_parrec_census();
    etr_vkn_parrec_test_bal(1);
    for (int k = 0; k < 14; k++) CHECK(pr_frame(f++, CTX_N + 2 * 4) == CTX_N + 8);
    CHECK_EQ(etr_vkn_parrec_bounds(0, b, 8), 3);
    fprintf(stderr, "BAL pre-pass bounds %d %d %d %d\n", b[0], b[1], b[2], b[3]);
    CHECK_EQ(b[0], 0); CHECK_EQ(b[3], N_PRE); CHECK(b[1] < N_PRE / 3 - 30); CHECK(b[1] > 0); CHECK(b[2] > b[1]); CHECK(b[2] < N_PRE);
    int32_t c[8]; CHECK_EQ(etr_vkn_parrec_bounds(1, c, 8), 3); CHECK_EQ(c[0], 0); CHECK_EQ(c[3], N_OP); CHECK(c[1] > 0 && c[2] > c[1] && c[2] < N_OP);
    fprintf(stderr, "BAL shading bounds %d %d %d %d\n", c[0], c[1], c[2], c[3]);
    etr_vkn_parrec_census();
    uint64_t st[4]; etr_vkn_parrec_stats(st); CHECK_EQ(st[3], 0);
    etr_vkn_parrec_test_stop();
    CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    g_slow = 0;
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [jobs2 3.12] the pieces: taken by whoever finished first (STEAL), by the game's idle workers (ONJOBS); the journal the serial one
static _Atomic int g_help_stop; static _Atomic uint64_t g_help_did;
static void *helper(void *a) { (void)a; while (!g_help_stop) { if (etr_vkn_parrec_help()) g_help_did++; sched_yield(); } return NULL; }
static void run_steal(void) {
    pr_setup();
    int f = 0; g_slow = 1;
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 3, 256); etr_vkn_parrec_test_steal(1, 2, 20, 0);
    int stolen = 0, by[8];
    for (int k = 0; k < 8; k++) {
        CHECK(pr_frame(f++, CTX_N + 2 * 6) == CTX_N + 12);   // 5 recorders + the tail a pass
        CHECK_EQ(etr_vkn_parrec_test_by(0, by, 8), 5);
        for (int j = 3; j < 5; j++) { CHECK(by[j] >= 0 && by[j] < 3); stolen += by[j] != 0; }
        CHECK(by[0] == 0 && by[1] == 1 && by[2] == 2);
    }
    int32_t b[8]; CHECK_EQ(etr_vkn_parrec_bounds(0, b, 8), 5);
    fprintf(stderr, "STEAL pre-pass bounds %d %d %d %d %d %d, pieces by the workers %d of 16
", b[0], b[1], b[2], b[3], b[4], b[5], stolen);
    CHECK_EQ(b[0], 0); CHECK_EQ(b[5], N_PRE); CHECK_EQ(b[3], N_PRE - N_PRE * 20 / 100); CHECK(b[4] > b[3] && b[4] < b[5]); CHECK(b[4] - b[3] > b[5] - b[4]);   // (sizes falling)
    CHECK(stolen > 0);   // (the slow head keeps the engine's thread: the workers take the pieces)
    etr_vkn_parrec_census();
    g_slow = 0;
    // ONJOBS: no worker of ours signalled; two "game workers" help
    etr_vkn_parrec_test_steal(1, 2, 20, 1);
    g_help_stop = 0; pthread_t h[2]; for (int i = 0; i < 2; i++) pthread_create(&h[i], NULL, helper, NULL);
    int helped = 0;
    for (int k = 0; k < 8; k++) {
        CHECK(pr_frame(f++, CTX_N + 2 * 6) == CTX_N + 12);
        CHECK_EQ(etr_vkn_parrec_test_by(1, by, 8), 5);
        for (int j = 0; j < 5; j++) { CHECK(by[j] == 0 || by[j] == -1); helped += by[j] == -1; }
    }
    g_help_stop = 1; for (int i = 0; i < 2; i++) pthread_join(h[i], NULL);
    CHECK_EQ(etr_vkn_parrec_bounds(1, b, 8), 5); CHECK_EQ(b[1], N_OP / 5); CHECK_EQ(b[5], N_OP);
    fprintf(stderr, "ONJOBS: shading pieces by the helpers %d of 40, help calls that did work %llu
", helped, (unsigned long long)g_help_did);
    CHECK(helped > 0);
    etr_vkn_parrec_census();
    uint64_t st[4]; etr_vkn_parrec_stats(st); CHECK_EQ(st[3], 0);
    etr_vkn_parrec_test_steal(0, 2, 20, 0);
    etr_vkn_parrec_test_stop();
    CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    fprintf(stderr, "VAL %d MK %d
", mk_val_errors, mk_errors);
}
// [5.20 V0b 2.12] the census on split frames: the chunks and the tail are armed with their parent; every surface seen
static void fsp_end_hook(uint32_t ctx) { etr_vkn_fsprog_pass_end((int)ctx); }   // (the visibility layer's pass end hook calls it in the game)
static void run_fsprog(void) {
    mk_feat_vis = 1; mk_feat_v0 = 1;
    pr_setup();
    etr_vkn_parrec_test_steal(0, 2, 20, 0);
    vkn_rp_set_end_hook(fsp_end_hook);
    etr_vkn_fsprog_test_set(1);   // (every frame armed)
    for (int w = 0; w < 2; w++) for (uint32_t k = 0; k < 2; k++) etr_vkn_fsprog_pipe(fsp_pipe(w, k * 30), 0x100 + (uint64_t)w, 0x200 + k, 1ull << 33 | 100, 1ull << 33 | 0x1dull << 40, 1);
    g_fsp = 1;
    int f = 0;
    etr_vkn_parrec_test_set(fake_pre, fake_op, B, 1, 3, 256);
    for (int k = 0; k < 6; k++) CHECK(pr_frame(f++, CTX_N + 2 * 4) == CTX_N + 8);
    uint64_t a[2], s[2], fr[2];
    for (int p = 0; p < 2; p++) etr_vkn_fsprog_seen(p, &a[p], &s[p], &fr[p]);
    fprintf(stderr, "FSPSEEN pre-pass arrived %llu in spans %llu frames %llu; OPAQUE arrived %llu in spans %llu frames %llu; chunks %llu tails %llu other cb %llu outside %llu no room %llu unready %llu\n",
            (unsigned long long)a[0], (unsigned long long)s[0], (unsigned long long)fr[0], (unsigned long long)a[1], (unsigned long long)s[1], (unsigned long long)fr[1],
            (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_CHUNKS), (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_SWITCH), (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_OTHER_CB),
            (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_OUTSIDE), (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_NOROOM), (unsigned long long)etr_vkn_fsprog_stat(ETR_FSPROG_S_UNREADY));
    CHECK_EQ(fr[0], 4); CHECK_EQ(fr[1], 4);   // (frames 0..3 read: a slot's results at its next begin)
    CHECK_EQ(a[0], 4 * N_PRE); CHECK_EQ(s[0], a[0]); CHECK_EQ(a[1], 4 * N_OP); CHECK_EQ(s[1], a[1]);
    CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_OTHER_CB), 0); CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_OUTSIDE), 0); CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_NOROOM), 0);
    CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_UNREADY), 0); CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_CHUNKS), 36); CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_SWITCH), 12);
    CHECK(etr_vkn_fsprog_stat(ETR_FSPROG_S_CLS_CUT) > 0);
    for (int p = 0; p < 2; p++) {   // the rows: two programs a pass, the draws by size class as the surfaces were given
        etr_fsprog_row r[8]; const uint32_t n = etr_vkn_fsprog_rows(p, r, 8);
        CHECK_EQ(n, 2);
        uint64_t dc[ETR_FSPROG_CLS_N] = {0}, d = 0, want[ETR_FSPROG_CLS_N] = {0};
        for (uint32_t i = 0; i < n; i++) { d += r[i].draws; for (int k = 0; k < ETR_FSPROG_CLS_N; k++) dc[k] += r[i].draws_cls[k]; CHECK(r[i].fit); CHECK(r[i].fit_mv); }
        for (uint32_t q = 0; q < (uint32_t)g_n[p]; q++) want[etr_vkn_fsprog_cls(fsp_count(q), 0)] += 4;
        fprintf(stderr, "FSPROW %d: draws %llu by class %llu %llu %llu %llu\n", p, (unsigned long long)d, (unsigned long long)dc[0], (unsigned long long)dc[1], (unsigned long long)dc[2], (unsigned long long)dc[3]);
        CHECK_EQ(d, a[p]); for (int k = 0; k < ETR_FSPROG_CLS_N; k++) CHECK_EQ(dc[k], want[k]);
    }
    etr_vkn_fsprog_census();
    g_fsp = 0;
    etr_vkn_parrec_test_stop();
    CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 22];
    setenv("DM_VK_NATIVE_PARREC", "0", 1);   // (the install sees the fake main; the test drives the module through its test door)
    CHECK(run(run_parrec, "run_parrec", out, sizeof out) == 0);
    {   // [fps 29.11] the same at DM_VK_NATIVE_PROF=1: the chunks stamped on their own, the split parents as part A + tail, no unready stamp
        static char out1[1 << 22]; setenv("DM_VK_NATIVE_PROF", "1", 1);
        CHECK(run(run_parrec, "run_parrec_prof1", out1, sizeof out1) == 0); unsetenv("DM_VK_NATIVE_PROF");
        CHECK(strstr(out1, "VAL 0 MK 0") != NULL); CHECK(strstr(out1, "OPAQUE#0") == NULL || strstr(out1, "by context/10s") != NULL);
    }
    HAS("[vkn] parrec/10s [P3]: pre-pass: calls"); HAS("short list 2"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    {   // [5.11 30.11] the phase timeline: both passes split, their pairs counted
        HAS("[vkn] parrec/10s phases [5.11 D7]"); HAS("pre-pass: 15 splits"); HAS("shading: 15 splits");
        const char *l = strstr(out, "[vkn] parrec/10s phases"); const char *pp = l ? strstr(l, " pairs ") : NULL;
        CHECK(pp && atoi(pp + 7) >= 10);   // (the two loops of a frame run at once on two threads: paired)
        // [fast55 30.11] each chunk's CPU time and the class of its core: present, on CPU no longer than it ran (a 1 ms clock slack), the classes summing to 100 %
        HAS(" (on CPU "); HAS(", cores small/mid/big ");
        for (const char *c = l; c && (c = strstr(c, "runs ")); c++) {
            const double run_ms = atof(c + 5); const char *o = strstr(c, "(on CPU "); CHECK(o != NULL); if (!o) break;
            CHECK(atof(o + 8) <= run_ms + 1.0);
            const char *cl = strstr(o, "small/mid/big "); CHECK(cl != NULL); if (!cl) break;
            double a = 0, b = 0, d = 0; CHECK(sscanf(cl + 14, "%lf/%lf/%lf", &a, &b, &d) == 3); CHECK(a + b + d > 99.0 && a + b + d < 101.0);
        }
        if (l) printf("%.*s\n", (int)strcspn(l, "\n"), l);
    }
    {   // [5.18 30.11]
        static char out2[1 << 22];
        CHECK(run(run_bal, "run_bal", out2, sizeof out2) == 0); CHECK(strstr(out2, "VAL 0 MK 0") != NULL);
        CHECK(strstr(out2, "DM_VK_NATIVE_PARREC_BAL=0") != NULL); CHECK(strstr(out2, "DM_VK_NATIVE_PARREC_BAL=1") != NULL);
        for (const char *l = out2; (l = strstr(l, "BAL ")); l++) printf("%.*s\n", (int)strcspn(l, "\n"), l);
    }
    { const char *p_ = strstr(out, "parrec: splits"); if (p_) printf("%.80s\n", p_); }
    {   // [jobs2 3.12] the pieces (STEAL, ONJOBS): the journal the serial one every frame
        static char out4[1 << 22];
        CHECK(run(run_steal, "run_steal", out4, sizeof out4) == 0); CHECK(strstr(out4, "VAL 0 MK 0") != NULL);
        CHECK(strstr(out4, "[vkn] parrec/10s steal [jobs2]") != NULL);
        static const char *const keys[] = {"STEAL pre-pass", "ONJOBS:", "[vkn] parrec/10s steal [jobs2]"};
        for (int i = 0; i < 3; i++) { const char *l = strstr(out4, keys[i]); if (l) printf("%.*s
", (int)strcspn(l, "
"), l); }
    }
    {   // [5.20 V0b 2.12] the census on split frames (the chunks and the tail armed with their parent)
        static char out3[1 << 22];
        CHECK(run(run_fsprog, "run_fsprog", out3, sizeof out3) == 0); CHECK(strstr(out3, "VAL 0 MK 0") != NULL);
        CHECK(strstr(out3, "[vkn] fsprog [5.20]/10s OPAQUE") != NULL); CHECK(strstr(out3, "in another buffer 0,") != NULL);
        for (const char *l = out3; (l = strstr(l, "FSP")); l++) printf("%.*s\n", (int)strcspn(l, "\n"), l);
        for (const char *l = out3; (l = strstr(l, "[vkn] fsprog")); l++) printf("  %.*s\n", (int)strcspn(l, "\n"), l);
    }
    if (g_fails) { printf("etr_vkn_parrec_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_parrec_test: %d checks passed\n", g_checks);
    return 0;
}
