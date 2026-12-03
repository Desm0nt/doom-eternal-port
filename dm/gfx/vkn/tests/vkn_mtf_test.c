// [ETERNAL route B] Host test of dm/gfx/vkn/vkn_mtf.c (package 2.1) and vkn_rpass.c (package 2.4) against the mock Vulkan of
// tests/vkn_mock_vk.h with its validator on (every submitted buffer replayed in queue order: image layouts, pass begin / end pairing,
// commands legal inside / outside a pass, render area) and fences held until somebody waits (mk_fence_hold: the GPU finishes in queue
// order when waited for).
//   one       DM_VK_NATIVE_SUBMIT=1: 13 contexts begun in array order, recorded on 5 threads, ended and queued in array order, slot /
//             frame serials, ONE vkQueueSubmit per frame with the 13 buffers in array order; the engine's ring wait (a wait on the slot
//             serial before the begin two frames later) leaves the frame core nothing to wait for (ring waits 0);
//   each      DM_VK_NATIVE_SUBMIT=0: 13 submits a frame, each with its fence;
//   early     a wait on a queued, not yet flushed serial flushes first (no hang), counted;
//   ring      a begin on a slot whose last submit still runs waits for it (counted) - the engine forgot its ring wait;
//   gate      the event wait of END_FRAME: the flush submits 0..11, the poke with the word unchanged nothing, the word set + poke the
//             rest; a gate nobody opens is forced after gate_ms by a wait / by the present (red, counted);
//   gpugate   [pres 27.11] cfg.gpu_gate (DM_VK_NATIVE_PRESENT_NOWAIT=1): the flush submits the head and right after it the tail with its
//             vkCmdWaitEvents buffer first; the mock GPU holds the tail and everything after it until the host sets the event; the present
//             returns at once (no CPU wait), its submit queues behind; the poke with the word unchanged sets nothing, with the word set the
//             event; a waiter on another thread is released by a signal from the main thread (TSan; [Р15 3.12] signalled once it is
//             inside its wait, opened by the poke or by the waiter's own poll of the word - never forced); a gate nobody opens is forced by a
//             wait after gate_ms; the next begin of the buffer resets the event; the same buffers in the same order as the CPU gate;
//   suspend   [Р27 3.12] the pause between END_FRAME's flush (its tail waits on the GPU) and the job's signal: vkn_mtf_suspend waits for the
//             signal from another thread (opened by it, not forced), drains (the tail done, GPU idle); held: a present waits at its start, the
//             next frame's flush submits the head and keeps the gated tail on the CPU (no GPU wait); a second suspend finds nothing; the
//             release submits the tail with its GPU wait, the present behind it, the signal opens it; a signal that never comes: the gate set
//             by the host after gate_wait_ms (counted), the GPU drained;
//   prologue  recorded from 5 threads at once while frames are submitted: always first in a submit;
//   present   the image is TRANSFER_SRC when the presenter sees it, back in its resting layout after the next submit;
//   passes    resting layouts (every image back in rest after every submit), zero-fill at the first use (in the prologue), lazy begin,
//             clears folded into loadOp CLEAR, a clear inside an open pass = vkCmdClearAttachments, a clear no pass takes = an image
//             clear, a partial (scissored) one = a clear-only pass, reopen of the same set counted, the pass log, framebuffers freed
//             with their ring slot; passes on 13 contexts from 5 threads at once (TSan).
//   fbcache   [5.5f.9 2.12] (review 28, 29) 150 passes in one recording of one context over 6 targets, 4 frames on both ring slots: every
//             begin opens (the 128 limit gone: the last draws and clears recorded), =1 makes one framebuffer a key (6) and finds it again in
//             later recordings and slots, =0 one a begin (as before); an image released and another made (the same address may come back):
//             a new framebuffer (the key holds the image's serial), the validator sees no dead view; a framebuffer unused for a few
//             recordings goes, never one a pending submit uses (the mock fails a destroy while a submission uses it).
//   [5.5f.1 2.12] the completion model (review 01, 02; an outside review's mock, which fails on the old code):
//   failkeep  submit N-1 in flight, submit N fails (out of memory): neither counts as done, the next begin of N-1's buffer waits for its fence
//             (no reset of a buffer in flight);
//   stuck     a fence that never signals: a wait without a limit keeps waiting past the cap (reported once: fence_timeouts 1), a wait with a
//             limit returns 0, nothing counts as done; once the fence signals the waiter returns 1 and the begin resets nothing in flight;
//   ringwait  every fence slot in flight (4 in this test) and a thread waiting inside the driver on the oldest: the next submit waits for the
//             oldest one nobody waits on and goes through (it used to be dropped: "no free fence ... buffers lost");
//   lost      VK_ERROR_DEVICE_LOST from a fence wait: a latch, every submit in flight and later counts as finished.
//   [5.5f.2 2.12] cycle: a presenter that holds the queue lock (render_mutex) and drains the queue (vkn_qwait.h) while END_FRAME's tail waits
//             on the GPU for the host event, a submitter that holds the frame list's mutex and needs the queue lock, the signal (vkn_mtf_poke)
//             that needs that mutex: all finish (a watchdog fails the test after 5 s; -DMTF_TEST_OLD_PRESENT_WAIT = the old presenter, which
//             waited holding the lock: hangs); without a signal the presenter's tick forces the gate after gate_ms.
//   [Р13 2.12] minimise: ten minimise / restore rounds in the middle of a frame (even rounds: the window gone before the present starts; odd:
//             gone while the present waits for its previous present's fence, which sits behind END_FRAME's closed tail): the presenter waits
//             for the fence and for the window without the queue lock (vulkan_present.cpp present(): fence_wait, wait_window, queue_idle);
//             while it waits in the background a submitter (another thread, holding the frame list's mutex) goes through and the signal
//             (vkn_mtf_poke) too; restored, the presenter drains the queue and finishes. TSan; -DMTF_TEST_OLD_WINDOW_WAIT = the window wait
//             under the queue lock (before 5.5f.2): the submitter stands until the restore (FAIL), with the watchdog's 5 s for a hang.
// Ends with "vkn_mtf_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mt.h"
#include "../vkn_mtf.h"
#include "../vkn_rpass.h"
#include "../vkn_heap.h"
#include "../vkn_qwait.h"   // [5.5f.2]

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

enum { NCTX = 13, NTHR = 5, NX = 3, NALL = NCTX + NX };   // [P3] NX extra contexts: two chunks + a tail (the split test)
static const char *const k_ctx[NALL] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME", "chunk1", "chunk2", "tail"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};

// ---- the presenter (android/vulkan_present.cpp in the game) ----
static _Atomic int g_presents; static VkImageLayout g_pres_layout; static VkImage g_pres_img;
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)format; (void)width; (void)height; (void)crop; (void)interval;
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)image);
    pthread_mutex_lock(&mk_mu); g_pres_layout = o ? o->gpu_layout : VK_IMAGE_LAYOUT_UNDEFINED; pthread_mutex_unlock(&mk_mu);
    g_pres_img = image; atomic_fetch_add(&g_presents, 1);
    return 0;
}
static VkImageLayout layout_of(VkImage img) { mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)img); pthread_mutex_lock(&mk_mu); const VkImageLayout l = o ? o->gpu_layout : VK_IMAGE_LAYOUT_MAX_ENUM; pthread_mutex_unlock(&mk_mu); return l; }
// [apres 3.12] the presenter from the resting layout (one call) and in two phases (android/vulkan_present.cpp's contract): phase A = the present's work
// submitted (counted; its vkQueueSubmit is the presenter's own, not modelled), phase B = vkQueuePresentKHR: the queue lock held for g_ap_b_us (the
// driver's time). Checks of the rules: a phase A while the previous phase B has not run (an acquire before the previous present: g_ap_early), a
// vkQueueSubmit of ours between a phase A and its phase B (the next frame's work before the present: g_ap_bad), phase B on the caller's thread.
static _Atomic int g_rest_calls, g_ap_a, g_ap_b, g_ap_bad, g_ap_early, g_ap_on_main, g_ap_res, g_ap_b_us; static int g_ap_sub_at_a; static pthread_t g_main_th;
int dm_vk_present_image_rest(VkImage image, VkFormat format, uint32_t width, uint32_t height, VkImageLayout rest, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)rest; (void)crop; (void)interval; atomic_fetch_add(&g_rest_calls, 1); return 0;
}
int dm_vk_present_submit_rest(VkImage image, VkFormat format, uint32_t width, uint32_t height, VkImageLayout rest, const int32_t crop[4], int32_t interval, int *pending) {
    (void)image; (void)format; (void)width; (void)height; (void)rest; (void)crop; (void)interval;
    if (atomic_load(&g_ap_b) != atomic_load(&g_ap_a)) atomic_fetch_add(&g_ap_early, 1);
    pthread_mutex_lock(&mk_mu); g_ap_sub_at_a = mk_submits; pthread_mutex_unlock(&mk_mu);
    atomic_fetch_add(&g_ap_a, 1); *pending = 1; return 0;
}
int dm_vk_present_finish(void) {
    if (pthread_equal(pthread_self(), g_main_th)) atomic_fetch_add(&g_ap_on_main, 1);
    dm_present_queue_lock();
    const int us = atomic_load(&g_ap_b_us); if (us) usleep((useconds_t)us);
    pthread_mutex_lock(&mk_mu); const int bad = mk_submits != g_ap_sub_at_a; pthread_mutex_unlock(&mk_mu);
    dm_present_queue_unlock();
    if (bad) atomic_fetch_add(&g_ap_bad, 1);
    atomic_fetch_add(&g_ap_b, 1);
    return atomic_exchange(&g_ap_res, 0);
}

static vkn_img *mkimg(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags u) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = 2; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = u;
    vkn_img *im = vkn_img_create(&d, (uint64_t)w * 7 + h, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
enum { RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
       DS = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };

// ---- a frame of the engine ----
static vkn_rp_rec *g_rec[NCTX];
static vkn_img *g_col[NCTX], *g_dep, *g_win;
static uint64_t g_slot_serial[NCTX][2];
typedef struct { int frame, t; } job;
static void record_ctx(int c, int frame) {
    vkn_rp_rec *r = g_rec[c];
    // each context: set its targets, clear, two "draws" (inside), a compute in between (outside), a second set
    vkn_rp_att col = {g_col[c], 0, 0, 0}, dep = {g_dep, 0, 0, 0};
    vkn_rp_targets(r, 1, &col, c % 2 ? &dep : NULL);
    const VkClearColorValue cv = {{0.25f, 0.5f, 0.75f, 1.0f}};
    vkn_rp_clear_color(r, 0, &cv, 0xf);
    if (c % 2) vkn_rp_clear_ds(r, 1, 1.0f, 1, 0);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0);
    vkn_rp_outside(r);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0);   // the same set again (reopen counted)
    if (c == NCTX - 2) { vkn_rp_att w = {g_win, 0, 0, 0}; vkn_rp_targets(r, 1, &w, NULL); CHECK_EQ(vkn_rp_inside(r, NULL), 0); }   // POST_PROCESS_GUI draws the window
    (void)frame;
}
static void *worker(void *a) {
    const job *j = a;
    for (int c = j->t; c < NCTX; c += NTHR) record_ctx(c, j->frame);
    return NULL;
}
static void frame(int f, int threaded, uint64_t *frame_serial) {
    const uint32_t slot = (uint32_t)f & 1;
    for (int c = 0; c < NCTX; c++) {
        // the engine's W_RingWait: the slot's sync before it begins the buffer again
        if (g_slot_serial[c][slot]) CHECK(vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX));
        VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot);
        CHECK(cb != VK_NULL_HANDLE);
        vkn_rp_rec_begin(g_rec[c], cb, slot);
    }
    if (threaded) {
        pthread_t t[NTHR]; job j[NTHR];
        for (int i = 0; i < NTHR; i++) { j[i] = (job){f, i}; pthread_create(&t[i], NULL, worker, &j[i]); }
        for (int i = 0; i < NTHR; i++) pthread_join(t[i], NULL);
    } else for (int c = 0; c < NCTX; c++) record_ctx(c, f);
    for (int c = 0; c < NCTX; c++) {   // W_EndSubmit in array order
        vkn_rp_rec_close(g_rec[c]);
        CHECK_EQ(vkn_mtf_end((uint32_t)c), 0);
        const uint64_t s = vkn_mtf_queue((uint32_t)c);
        CHECK(s > 0);
        g_slot_serial[c][slot] = vkn_mtf_queued();   // QueueFenceSync(slot)
        CHECK_EQ(g_slot_serial[c][slot], s);
    }
    *frame_serial = vkn_mtf_queued();   // QueueFenceSync(frame)
    CHECK_EQ(vkn_mtf_flush(), 0);       // QueueFlush
}
static int in_order(void) {   // the newest submit carries the 13 context buffers in array order (after a prologue, if any)
    VkCommandBuffer b[64]; const uint32_t n = vkn_mtf_last_submit(b, 64);
    uint32_t k = n > NCTX ? n - NCTX : 0;
    if (n < NCTX) return 0;
    for (int c = 0; c < NCTX; c++) if (b[k + c] != vkn_mt_vk_cb_slot((uint32_t)c, vkn_mt_slot((uint32_t)c))) return 0;
    return 1;
}

static void all_rest(const char *when) {
    for (int c = 0; c < NCTX; c++) if (layout_of(g_col[c]->img) != vkn_rp_rest(g_col[c])) { printf("FAIL rest of colour %d after %s: %d\n", c, when, (int)layout_of(g_col[c]->img)); g_fails++; }
    if (layout_of(g_dep->img) != vkn_rp_rest(g_dep)) { printf("FAIL rest of depth after %s: %d\n", when, (int)layout_of(g_dep->img)); g_fails++; }
    g_checks++;
}

static void test_one(void) {
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int sub0 = mk_submits;
    uint64_t fs[8];
    for (int f = 0; f < 8; f++) {
        frame(f, f >= 2, &fs[f]);
        CHECK(in_order());
        if (f >= 2) CHECK(vkn_mtf_wait(fs[f - 2], UINT64_MAX));   // 0x3299054: the frame two back
    }
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(mk_submits - sub0, 8);            // one vkQueueSubmit a frame
    CHECK_EQ(s1.flushes - s0.flushes, 8);
    CHECK_EQ(s1.queued - s0.queued, 8 * NCTX);
    CHECK_EQ(s1.ring_waits - s0.ring_waits, 0);   // the engine's ring wait covered every begin
    CHECK_EQ(s1.early_flushes - s0.early_flushes, 0);
    CHECK(vkn_mtf_wait(fs[7], UINT64_MAX));
    all_rest("8 frames");
    vkn_rp_stats rs; vkn_rp_stats_get(&rs);
    CHECK(rs.begins >= 8 * (NCTX * 2 + 1)); CHECK(rs.reopen_same >= 8 * NCTX); CHECK(rs.clears_folded >= 8 * NCTX);
    CHECK_EQ(rs.no_targets, 0); CHECK_EQ(rs.no_view, 0);
    CHECK(rs.zero_fills >= NCTX + 1);
    vkn_mt_snap sn; vkn_mt_census(&sn, 0); CHECK_EQ(sn.order_errors, 0);
}
static void test_each(void) {
    // a second core instance is not possible (one process, one queue): emulate submit 0 by the queue path itself
    // (vkn_mtf_init is once; the mode is a run-time field for the test)
    extern void vkn_mtf_test_set_submit(int);
    vkn_mtf_test_set_submit(VKN_MTF_SUBMIT_EACH);
    const int sub0 = mk_submits; uint64_t fs;
    frame(8, 0, &fs);
    CHECK_EQ(mk_submits - sub0, NCTX);
    CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    vkn_mtf_test_set_submit(VKN_MTF_SUBMIT_ONE);
    all_rest("submit 0");
}
static void test_early_ring(void) {
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    // early: queued, not flushed, waited on -> flushed first
    const uint32_t slot = 1;   // (frame 9)
    for (int c = 0; c < NCTX; c++) { if (g_slot_serial[c][slot]) vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX); vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, slot), slot); }
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
    const int sub0 = mk_submits;
    CHECK(vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX));
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.early_flushes - s0.early_flushes, 1); CHECK_EQ(mk_submits - sub0, 1);
    CHECK_EQ(vkn_mtf_flush(), 0); CHECK_EQ(mk_submits - sub0, 1);   // nothing left to flush
    CHECK(vkn_mtf_wait(g_slot_serial[12][slot], 0) || vkn_mtf_wait(g_slot_serial[12][slot], UINT64_MAX));
    // ring: begin slot 0 of context 0 without the engine's wait while its last submit is in flight
    vkn_mtf_stats_get(&s0);
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, 0), 0); }
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][0] = vkn_mtf_queue((uint32_t)c); }
    vkn_mtf_flush();
    vkn_mtf_stats_get(&s1);
    CHECK(s1.ring_waits - s0.ring_waits <= NCTX);   // waited where the slot was still in flight (never hangs)
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, 0), 0); }   // the same slot again, no wait by the engine
    vkn_mtf_stats_get(&s0);
    CHECK(s0.ring_waits - s1.ring_waits >= 1);
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][0] = vkn_mtf_queue((uint32_t)c); }
    vkn_mtf_flush(); CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    all_rest("early / ring");
}
static void test_gate(void) {
    static volatile uint32_t word = 5;
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const uint32_t slot = 1;
    for (int c = 0; c < NCTX; c++) { vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX); vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, slot), slot); }
    vkn_mtf_gate(NCTX - 1, &word, VKN_MTF_GATE_EQUAL, 6);   // END_FRAME: WaitEvent(event, EQUAL, ++n)
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
    const int sub0 = mk_submits;
    vkn_mtf_flush();
    CHECK_EQ(mk_submits - sub0, 1);
    VkCommandBuffer b[64]; uint32_t n = vkn_mtf_last_submit(b, 64);
    CHECK(n >= NCTX - 1 && b[n - 1] == vkn_mt_vk_cb_slot(NCTX - 2, slot));   // 0..11
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 2][slot], UINT64_MAX));
    CHECK(!vkn_mtf_wait(g_slot_serial[NCTX - 1][slot], 0));                   // END_FRAME not submitted
    vkn_mtf_poke(); CHECK_EQ(mk_submits - sub0, 1);
    word = 6; vkn_mtf_poke(); CHECK_EQ(mk_submits - sub0, 2);
    n = vkn_mtf_last_submit(b, 64); CHECK(b[n - 1] == vkn_mt_vk_cb_slot(NCTX - 1, slot));
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.gate_opens_poke - s0.gate_opens_poke, 1); CHECK_EQ(s1.gate_forced - s0.gate_forced, 0);
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 1][slot], UINT64_MAX));
    // never opened: a wait forces it after gate_ms
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, 0), 0); }
    vkn_mtf_gate(NCTX - 1, &word, VKN_MTF_GATE_GEQUAL_WRAP, 100);
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][0] = vkn_mtf_queue((uint32_t)c); }
    vkn_mtf_flush();
    const uint64_t t0 = vkn_now_ns();
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 1][0], UINT64_MAX));
    CHECK(vkn_now_ns() - t0 >= 9000000ull);   // gate_ms = 10 in this test
    vkn_mtf_stats_get(&s0); CHECK_EQ(s0.gate_forced - s1.gate_forced, 1);
    // the present also forces a gated tail before it shows the frame
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, 1), 1); }
    vkn_mtf_gate(NCTX - 1, &word, VKN_MTF_GATE_EQUAL, 77);
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][1] = vkn_mtf_queue((uint32_t)c); }
    vkn_mtf_flush();
    const uint64_t ps = vkn_mtf_present(g_win->img, g_win->d.format, 64, 32, g_win->d.levels, g_win->d.layers, vkn_rp_rest(g_win), NULL, 1);
    CHECK(ps > g_slot_serial[NCTX - 1][1]);
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.gate_forced - s0.gate_forced, 1);
    CHECK(vkn_mtf_wait(ps, UINT64_MAX));
}
// [pres 27.11]
typedef struct { uint64_t serial; int ok; } gg_wait_arg;
static void *gg_waiter(void *a) { gg_wait_arg *w = a; w->ok = vkn_mtf_wait(w->serial, UINT64_MAX); return NULL; }
static void gg_frame(uint32_t slot, volatile uint32_t *word, uint32_t want) {
    for (int c = 0; c < NCTX; c++) { CHECK(vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX)); vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, slot), slot); }
    vkn_mtf_gate(NCTX - 1, word, VKN_MTF_GATE_EQUAL, want);   // END_FRAME: WaitEvent(event, EQUAL, ++n)
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); vkn_mtf_end((uint32_t)c); g_slot_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
}
static void test_gpu_gate(void) {
    extern void vkn_mtf_test_set_gpu_gate(int);
    static volatile uint32_t word = 40;
    vkn_mtf_test_set_gpu_gate(1);
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    for (int round = 0; round < 4; round++) {
        const uint32_t slot = (uint32_t)round & 1;
        gg_frame(slot, &word, word + 1);
        const int sub0 = mk_submits;
        vkn_mtf_flush();
        CHECK_EQ(mk_submits - sub0, 2);   // the head, then the tail (its own fence: the head's syncs are not held by the gate)
        VkCommandBuffer b[64]; const uint32_t n = vkn_mtf_last_submit(b, 64);
        CHECK_EQ(n, 2); CHECK(b[1] == vkn_mt_vk_cb_slot(NCTX - 1, slot)); CHECK(b[0] != b[1]);   // [the wait buffer][END_FRAME]
        CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 2][slot], UINT64_MAX));                            // the head finishes on its own
        CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][slot]));                                      // the GPU waits at the gate
        const uint64_t t0 = vkn_now_ns();
        const uint64_t ps = vkn_mtf_present(g_win->img, g_win->d.format, 64, 32, g_win->d.levels, g_win->d.layers, vkn_rp_rest(g_win), NULL, 1);
        CHECK(vkn_now_ns() - t0 < 5000000ull);                                                    // no wait for the signal (gate_ms = 10)
        CHECK(ps > g_slot_serial[NCTX - 1][slot]); CHECK(!vkn_mtf_done(ps));                      // queued behind the tail
        vkn_mtf_poke(); CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][slot]));                      // the word unchanged: still closed
        vkn_mtf_stats sr0, sr1; vkn_mtf_stats_get(&sr0);
        if (round == 2) {   // a waiter on another thread, the signal from this one
            gg_wait_arg w = {ps, 0}; pthread_t t; pthread_create(&t, NULL, gg_waiter, &w);
            // [Р15 3.12] the signal goes once the waiter is inside its wait (the waits counter), not after a fixed 2 ms (under TSan the
            // thread may not have started by then: the round tested nothing)
            const uint64_t tw = vkn_now_ns(); vkn_mtf_stats sw;
            for (;;) { vkn_mtf_stats_get(&sw); if (sw.waits > sr0.waits || vkn_now_ns() - tw > 5000000000ull) break; struct timespec d = {0, 100000}; nanosleep(&d, NULL); }
            CHECK(sw.waits > sr0.waits);
            __atomic_store_n(&word, word + 1, __ATOMIC_RELEASE); vkn_mtf_poke();
            pthread_join(t, NULL); CHECK(w.ok);
        } else { __atomic_store_n(&word, word + 1, __ATOMIC_RELEASE); vkn_mtf_poke(); }
        CHECK(vkn_mtf_wait(ps, UINT64_MAX));
        vkn_mtf_stats_get(&sr1);
        CHECK_EQ(sr1.gg_forced - sr0.gg_forced, 0);
        if (round == 2) {
            // [Р15 3.12] the waiter polls the word between its 0.5 ms fence slices (gg_check_locked from its reap): when it sees the new
            // word between this thread's store and its poke it opens the gate itself (gg_open_poll). Both are the signal opening it (the
            // waiter released by the word, not forced): one of the two, exactly once. Before: "gg_open_poke == 4" failed 1 run in ~30 (TSan).
            CHECK_EQ((sr1.gg_open_poke + sr1.gg_open_poll) - (sr0.gg_open_poke + sr0.gg_open_poll), 1);
        } else { CHECK_EQ(sr1.gg_open_poke - sr0.gg_open_poke, 1); CHECK_EQ(sr1.gg_open_poll - sr0.gg_open_poll, 0); }   // nobody else waits: the poke
    }
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.gg_gates - s0.gg_gates, 4); CHECK_EQ((s1.gg_open_poke + s1.gg_open_poll) - (s0.gg_open_poke + s0.gg_open_poll), 4); CHECK(s1.gg_open_poke - s0.gg_open_poke >= 3);
    CHECK_EQ(s1.gg_forced - s0.gg_forced, 0);
    CHECK_EQ(s1.presents_waited - s0.presents_waited, 0); CHECK_EQ(s1.gate_forced - s0.gate_forced, 0); CHECK_EQ(s1.gg_fallback - s0.gg_fallback, 0);
    CHECK_EQ(s1.submits_by[VKN_MTF_C_POKE] - s0.submits_by[VKN_MTF_C_POKE], 0);              // no submit at the signal any more
    // opened before the flush: no GPU wait at all (as the CPU gate: submitted at once)
    gg_frame(0, &word, word); { const int sub0 = mk_submits; vkn_mtf_flush(); CHECK_EQ(mk_submits - sub0, 1); CHECK(in_order()); }
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 1][0], UINT64_MAX));
    // never opened: a wait forces it after gate_ms (red, counted) - the GPU would wait for ever
    vkn_mtf_stats_get(&s0);
    gg_frame(1, &word, word + 1000); vkn_mtf_flush();
    const uint64_t t0 = vkn_now_ns();
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 1][1], UINT64_MAX));
    CHECK(vkn_now_ns() - t0 >= 9000000ull);
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.gg_forced - s0.gg_forced, 1); CHECK_EQ(s1.fence_timeouts - s0.fence_timeouts, 0);
    printf("gpugate: GPU-waited gates %llu, closed %.2f ms avg after their submit, max %.2f ms; mock waits behind the gate %llu\n", (unsigned long long)s1.gg_gates,
           s1.gg_gates ? s1.gg_closed_ns / 1e6 / (double)s1.gg_gates : 0.0, s1.gg_closed_max_ns / 1e6, (unsigned long long)mk_blocked_waits);
    vkn_mtf_test_set_gpu_gate(0);
}
// [Р27 3.12] the pause menu in the middle of a frame: vkn_mtf_suspend between END_FRAME's QueueFlush (its tail waits on the GPU for the host
// event) and the job's EventSignal. Before: nothing opened the gate during the pause (the game's threads stopped on the frozen clock), the GPU
// sat in vkCmdWaitEvents until the kernel driver reset it (VK_ERROR_DEVICE_LOST, 3.12).
typedef struct { volatile uint32_t *word; uint32_t v; int delay_us; } susp_job;
static void *susp_signal(void *a) { const susp_job *j = a; usleep((useconds_t)j->delay_us); __atomic_store_n(j->word, j->v, __ATOMIC_RELEASE); vkn_mtf_poke(); return NULL; }
static _Atomic int g_sp_done; static _Atomic uint64_t g_sp_serial;
static void *susp_present(void *a) {
    (void)a;
    atomic_store(&g_sp_serial, vkn_mtf_present(g_win->img, g_win->d.format, 64, 32, g_win->d.levels, g_win->d.layers, vkn_rp_rest(g_win), NULL, 1));
    atomic_store(&g_sp_done, 1); return NULL;
}
static void test_suspend(void) {
    extern void vkn_mtf_test_set_gpu_gate(int);
    static volatile uint32_t word = 900;
    vkn_mtf_test_set_gpu_gate(1);
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    vkn_mtf_susp_report r;
    // 1. the pause lands between the flush and the signal; the job still runs (the clock freezes after the suspend) and signals 3 ms later
    gg_frame(0, &word, word + 1); vkn_mtf_flush();
    const uint64_t tail0 = g_slot_serial[NCTX - 1][0];
    CHECK(!vkn_mtf_done(tail0));                                               // the GPU waits at the gate
    susp_job j = {&word, word + 1, 3000}; pthread_t tj; pthread_create(&tj, NULL, susp_signal, &j);
    const uint64_t t0 = vkn_now_ns();
    CHECK_EQ(vkn_mtf_suspend(1, 200, &r), 0);
    const uint64_t dt0 = vkn_now_ns() - t0;
    pthread_join(tj, NULL);
    CHECK(vkn_mtf_suspended());
    CHECK_EQ(r.gates_closed, 1); CHECK_EQ(r.gates_signal, 1); CHECK_EQ(r.gates_forced, 0); CHECK(r.idle); CHECK(r.subs_drained >= 1);
    CHECK(vkn_mtf_done(tail0));                                                 // nothing of ours left on the GPU
    CHECK(dt0 < 190000000ull);                                                  // the signal opened it, not the 200 ms cap
    // 2. held: a present waits at its start (the frame boundary); the next frame's flush submits its head, its gated tail stays on the CPU
    atomic_store(&g_sp_done, 0); pthread_t tp; pthread_create(&tp, NULL, susp_present, NULL);
    { const uint64_t tw = vkn_now_ns(); vkn_mtf_stats sw;   // (the present thread inside its wait: TSan may start it late)
      for (;;) { vkn_mtf_stats_get(&sw); if (sw.susp_pres_waits > s0.susp_pres_waits || vkn_now_ns() - tw > 5000000000ull) break; usleep(100); }
      CHECK_EQ(sw.susp_pres_waits - s0.susp_pres_waits, 1); }
    const int sub0 = mk_submits;
    gg_frame(1, &word, word + 1); vkn_mtf_flush();
    CHECK_EQ(mk_submits - sub0, 1);                                             // the head only
    CHECK(vkn_mtf_wait(g_slot_serial[NCTX - 2][1], UINT64_MAX));                // it finishes
    CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][1]));                           // the tail: listed, not on the GPU
    usleep(20000); CHECK(!atomic_load(&g_sp_done));                             // the present still waits for the release
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.gg_gates - s0.gg_gates, 1); CHECK_EQ(s1.susp_cpu_gates - s0.susp_cpu_gates, 1); CHECK_EQ(s1.gate_forced - s0.gate_forced, 0);
    // a second suspend (the exit from the held pause menu): no GPU-waited gate, nothing in flight
    CHECK_EQ(vkn_mtf_suspend(1, 200, &r), 0); CHECK_EQ(r.gates_closed, 0); CHECK_EQ(r.pres_waited, 0); CHECK(r.idle);
    // 3. the release: the tail goes to the GPU with its GPU wait (as before the pause), the present right after it; the signal opens it
    CHECK_EQ(vkn_mtf_suspend(0, 0, &r), 0); CHECK_EQ(r.released, 1); CHECK(!vkn_mtf_suspended());
    __atomic_store_n(&word, word + 1, __ATOMIC_RELEASE); vkn_mtf_poke();
    pthread_join(tp, NULL); CHECK(atomic_load(&g_sp_done));
    const uint64_t ps = atomic_load(&g_sp_serial);
    CHECK(ps > g_slot_serial[NCTX - 1][1]);                                     // queued behind the tail
    CHECK(vkn_mtf_wait(ps, UINT64_MAX)); CHECK(vkn_mtf_done(g_slot_serial[NCTX - 1][1]));
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.gg_gates - s0.gg_gates, 2); CHECK_EQ(s1.gg_forced - s0.gg_forced, 0); CHECK_EQ(s1.susp_gg_forced - s0.susp_gg_forced, 0);
    CHECK_EQ(s1.susp - s0.susp, 2); CHECK_EQ(s1.susp_released - s0.susp_released, 1); CHECK_EQ(s1.susp_not_idle - s0.susp_not_idle, 0);
    // 4. the job never signals (frozen before it could): the suspend sets the gate by the host after gate_wait_ms (red, counted), the GPU drains
    vkn_mtf_stats_get(&s0);
    gg_frame(0, &word, word + 1000); vkn_mtf_flush();
    CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][0]));
    const uint64_t t1 = vkn_now_ns();
    CHECK_EQ(vkn_mtf_suspend(1, 20, &r), 0);
    const uint64_t dt1 = vkn_now_ns() - t1;
    CHECK_EQ(r.gates_closed, 1); CHECK_EQ(r.gates_forced, 1); CHECK_EQ(r.gates_signal, 0); CHECK(r.idle);
    CHECK(dt1 >= 19000000ull && dt1 < 1000000000ull);
    const vkn_mtf_susp_report r4 = r;
    CHECK(vkn_mtf_done(g_slot_serial[NCTX - 1][0]));
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.susp_gg_forced - s0.susp_gg_forced, 1); CHECK_EQ(s1.fence_timeouts - s0.fence_timeouts, 0);
    CHECK_EQ(vkn_mtf_suspend(0, 0, &r), 0); CHECK_EQ(r.released, 0);
    printf("suspend: signal during the suspend %.2f ms; no signal: gate %.2f ms, drain %.2f ms, %.2f ms in all (cap 20 ms)\n", dt0 / 1e6, r4.gate_ms, r4.drain_ms, dt1 / 1e6);
    vkn_mtf_test_set_gpu_gate(0);
}
static void test_present(void) {
    const int p0 = atomic_load(&g_presents);
    uint64_t fs; frame(20, 1, &fs);
    const uint64_t ps = vkn_mtf_present(g_win->img, g_win->d.format, 64, 32, g_win->d.levels, g_win->d.layers, vkn_rp_rest(g_win), NULL, 1);
    CHECK(ps > fs); CHECK_EQ(atomic_load(&g_presents) - p0, 1);
    CHECK(g_pres_img == g_win->img); CHECK_EQ(g_pres_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    frame(21, 1, &fs);   // its prologue takes the window back to rest
    CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    CHECK_EQ(layout_of(g_win->img), vkn_rp_rest(g_win));
}
static vkn_img *g_extra[NTHR * 8];
static void *pro_thread(void *a) {
    const int t = (int)(intptr_t)a;
    for (int i = 0; i < 8; i++) { vkn_img *im = mkimg(VK_FORMAT_R16G16B16A16_SFLOAT, 16 + t, 8 + i, RT); g_extra[t * 8 + i] = im; CHECK_EQ(vkn_rp_use(im), 0); CHECK_EQ(vkn_rp_use(im), 0); usleep(200); }
    return NULL;
}
static void test_prologue(void) {
    pthread_t t[NTHR];
    for (int i = 0; i < NTHR; i++) pthread_create(&t[i], NULL, pro_thread, (void *)(intptr_t)i);
    uint64_t fs = 0;
    for (int f = 0; f < 6; f++) { frame(30 + f, 1, &fs); CHECK(in_order()); vkn_mtf_wait(fs, UINT64_MAX); }
    for (int i = 0; i < NTHR; i++) pthread_join(t[i], NULL);
    frame(36, 0, &fs); vkn_mtf_wait(fs, UINT64_MAX);
    for (int i = 0; i < NTHR * 8; i++) CHECK_EQ(layout_of(g_extra[i]->img), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
// the pass rules on one context, recorded and submitted alone
static void test_rules(void) {
    vkn_rp_fbcache_set(0);   // [5.5f.9] (the framebuffers of a slot as before: gone at its next begin; the cache: test_fbcache)
    vkn_rp_stats a, b; vkn_rp_stats_get(&a);
    vkn_img *x = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT), *y = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT), *z = mkimg(VK_FORMAT_D32_SFLOAT_S8_UINT, 32, 32, DS);
    const uint32_t slot = 0;
    vkn_mtf_wait(g_slot_serial[0][slot], UINT64_MAX);
    VkCommandBuffer cb = vkn_mtf_begin(0, slot); vkn_rp_rec *r = g_rec[0]; vkn_rp_rec_begin(r, cb, slot);
    vkn_rp_log_arm(16);
    const VkClearColorValue red = {{1, 0, 0, 1}};
    vkn_rp_att ax = {x, 0, 0, 0}, ay = {y, 0, 0, 0}, az = {z, 0, 0, 0}, ax1 = {x, 1, 0, 0};
    // (1) clear folded: SetRT(x, z), clears, draw -> CLEAR load ops
    vkn_rp_targets(r, 1, &ax, &az); vkn_rp_clear_color(r, 0, &red, 0xf); vkn_rp_clear_ds(r, 1, 0.0f, 1, 0x80);
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);
    CHECK(info.rp && info.ncolor == 1 && info.color[0] == VK_FORMAT_R8G8B8A8_UNORM && info.depth == VK_FORMAT_D32_SFLOAT_S8_UINT && info.w == 32 && info.h == 32);
    { mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)info.rp); CHECK(o && o->rp.natt == 2 && o->rp.att[0].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && o->rp.att[1].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
        o->rp.att[1].stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && o->rp.att[0].initialLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && o->rp.att[0].finalLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
        o->rp.ndep == 2); }
    // (2) a clear inside the open pass: vkCmdClearAttachments
    vkn_rp_clear_color(r, 0, &red, 0xf);
    // (3) a clear nobody draws after: an image clear
    vkn_rp_targets(r, 1, &ay, NULL); vkn_rp_clear_color(r, 0, &red, 0xf);
    vkn_rp_targets(r, 1, &ax1, NULL);   // level 1 of x
    CHECK_EQ(vkn_rp_inside(r, &info), 0); CHECK(info.w == 16 && info.h == 16);
    { mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)info.rp); CHECK(o && o->rp.att[0].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD); }
    // (4) a scissored clear nobody draws after: a clear-only pass
    vkn_rp_targets(r, 1, &ay, NULL); vkn_rp_scissor(r, 4, 4, 8, 8); vkn_rp_clear_color(r, 0, &red, 0xf);
    vkn_rp_outside(r);
    // (5) a scissored clear folded: LOAD + vkCmdClearAttachments in the pass
    vkn_rp_targets(r, 1, &ax, NULL); vkn_rp_clear_color(r, 0, &red, 0xf); CHECK_EQ(vkn_rp_inside(r, NULL), 0);
    vkn_rp_scissor_reset(r);
    // (6) no targets: refused
    vkn_rp_targets(r, 0, NULL, NULL); CHECK_EQ(vkn_rp_inside(r, NULL), -1);
    vkn_rp_log logs[16]; const uint32_t nl = vkn_rp_log_take(logs, 16);
    vkn_rp_rec_close(r); vkn_mtf_end(0); g_slot_serial[0][slot] = vkn_mtf_queue(0); vkn_mtf_flush();
    CHECK(vkn_mtf_wait(g_slot_serial[0][slot], UINT64_MAX));
    vkn_rp_stats_get(&b);
    CHECK_EQ(b.clears_folded - a.clears_folded, 3);   // colour + depth + stencil
    CHECK_EQ(b.clears_att - a.clears_att, 3);          // (2), the clear-only pass's, (5)
    CHECK_EQ(b.clears_img - a.clears_img, 1);          // (3)
    CHECK_EQ(b.clear_only_passes - a.clear_only_passes, 1);
    CHECK_EQ(b.no_targets - a.no_targets, 1);
    CHECK_EQ(b.begins - a.begins, 4);
    CHECK_EQ(nl, 4); CHECK(nl == 4 && logs[0].clears == 0x101 && logs[0].draws == 1 && logs[1].loads == 1 && logs[2].draws == UINT32_MAX && logs[3].draws == 1);
    CHECK_EQ(layout_of(x->img), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); CHECK_EQ(layout_of(y->img), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    CHECK_EQ(layout_of(z->img), vkn_rp_rest(z));
    // framebuffers live with the slot: gone when slot 0 begins again
    const uint64_t fb0 = mk_live(MK_FB);
    cb = vkn_mtf_begin(0, slot); vkn_rp_rec_begin(r, cb, slot);
    CHECK(mk_live(MK_FB) < fb0);
    vkn_rp_rec_close(r); vkn_mtf_end(0); g_slot_serial[0][slot] = vkn_mtf_queue(0); vkn_mtf_flush(); vkn_mtf_wait(g_slot_serial[0][slot], UINT64_MAX);
    // resting layouts by usage
    vkn_img *st = mkimg(VK_FORMAT_R32_UINT, 8, 8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);
    CHECK_EQ(vkn_rp_rest(st), VK_IMAGE_LAYOUT_GENERAL); CHECK_EQ(vkn_rp_rest(x), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkViewport v = vkn_rp_viewport(0, 0, 1280, 720, 0, 1); CHECK(v.y == 720 && v.height == -720);
    vkn_rp_fbcache_set(1);
}

// [ghost 27.11] two scissored clears of one target before its pass begins: the old path runs each at once, so both rectangles are cleared;
// with DM_VK_NATIVE_GHOST=0 the second replaced the first (its rectangle kept the old texels = the ghost). The D16 content model checks it.
static int g_ev_n[VKN_RP_EV_N];
static void ev_count(const vkn_rp_ev *e) { if (e->kind >= 0 && e->kind < VKN_RP_EV_N) g_ev_n[e->kind]++; }
static void test_ghost(void) {
    for (int on = 0; on < 2; on++) {
        mk_depth_on = 1; vkn_rp_ghost_set(on); memset(g_ev_n, 0, sizeof g_ev_n); vkn_rp_set_ev_hook(ev_count);
        vkn_rp_stats a, b; vkn_rp_stats_get(&a);
        vkn_img *z = mkimg(VK_FORMAT_D16_UNORM, 32, 32, DS), *x = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT); CHECK(z && x);
        const uint32_t slot = 1;
        vkn_mtf_wait(g_slot_serial[2][slot], UINT64_MAX);
        VkCommandBuffer cb = vkn_mtf_begin(2, slot); vkn_rp_rec *r = g_rec[2]; vkn_rp_rec_begin(r, cb, slot);
        vkn_rp_att az = {z, 0, 0, 0}, ax = {x, 0, 0, 0};
        vkn_rp_targets(r, 0, NULL, &az);
        vkn_rp_scissor(r, 0, 0, 8, 8); vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);
        vkn_rp_scissor(r, 16, 16, 8, 8); vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);   // does not cover the first: replaced (0) / the first runs (1)
        vkn_rp_scissor(r, 12, 12, 16, 16); vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);   // covers the remembered one: no loss, not counted
        vkn_rp_scissor_reset(r);
        vkn_rp_outside(r);
        const VkClearColorValue red = {{1, 0, 0, 1}};
        vkn_rp_targets(r, 1, &ax, NULL);
        vkn_rp_scissor(r, 0, 0, 8, 8); vkn_rp_clear_color(r, 0, &red, 0xf);
        vkn_rp_scissor_reset(r); vkn_rp_clear_color(r, 0, &red, 0xf);   // a full one covers the remembered one: not counted
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);
        vkn_rp_rec_close(r); vkn_mtf_end(2); g_slot_serial[2][slot] = vkn_mtf_queue(2); vkn_mtf_flush();
        CHECK(vkn_mtf_wait(g_slot_serial[2][slot], UINT64_MAX));
        vkn_rp_stats_get(&b);
        CHECK_EQ(b.clears_replaced - a.clears_replaced, 1); CHECK_EQ(b.clears_replaced_run - a.clears_replaced_run, (uint64_t)on);
        CHECK_EQ(g_ev_n[VKN_RP_EV_CLEAR_REPLACED], 1); CHECK_EQ(g_ev_n[VKN_RP_EV_CLEAR_PEND], 5);
        CHECK_EQ(g_ev_n[VKN_RP_EV_BEGIN], on ? 3 : 2); CHECK_EQ(g_ev_n[VKN_RP_EV_END], on ? 3 : 2);
        mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)z->img);
        CHECK(o && o->dpx);
        if (o && o->dpx) {
            CHECK_EQ(o->dpx[2 * 32 + 2], on ? 0xffff : 0);   // the first rectangle: cleared only when it runs first (else the zero fill of the first use)
            CHECK_EQ(o->dpx[20 * 32 + 20], 0xffff); CHECK_EQ(o->dpx[12 * 32 + 12], 0xffff); CHECK_EQ(o->dpx[10 * 32 + 10], 0); CHECK_EQ(o->dpx[30 * 32 + 30], 0);
        }
        vkn_rp_set_ev_hook(NULL);
    }
    mk_depth_on = 0; vkn_rp_ghost_set(1);
}

// [ovl 27.11] the timeline's stamps: every submit framed by a stamp pair (first and last buffer), the hook sees every submit with its newest
// serial, vkn_mtf_stamps_take hands each finished submit once with GPU end >= begin; off again: submits as before
static _Atomic int g_tl_sub; static _Atomic uint64_t g_tl_last;
static void tl_hook(int ev, uint64_t a, uint64_t b, uint64_t t) { (void)b; (void)t; if (ev == VKN_MTF_TL_SUBMIT) { atomic_fetch_add(&g_tl_sub, 1); atomic_store(&g_tl_last, a); } }
static void test_stamps(void) {
    extern void vkn_mtf_test_set_stamps(int);
    vkn_mtf_test_set_stamps(1); vkn_mtf_set_tl(tl_hook);
    const int sub0 = mk_submits, h0 = atomic_load(&g_tl_sub);
    uint64_t fs[4];
    for (int f = 0; f < 4; f++) {
        frame(f, 0, &fs[f]);
        VkCommandBuffer b[64]; const uint32_t n = vkn_mtf_last_submit(b, 64);
        CHECK(n >= NCTX + 2);
        int ctx_first = 0; for (uint32_t i = 0; i < n; i++) if (b[i] == vkn_mt_vk_cb_slot(0, vkn_mt_slot(0))) { ctx_first = (int)i; break; }
        CHECK(ctx_first >= 1);                                                       // the top stamp before the contexts (and the prologue)
        CHECK(b[n - 1] != vkn_mt_vk_cb_slot(NCTX - 1, vkn_mt_slot(NCTX - 1)));      // the bottom stamp after them
        CHECK(b[n - 2] == vkn_mt_vk_cb_slot(NCTX - 1, vkn_mt_slot(NCTX - 1)));
        CHECK_EQ(atomic_load(&g_tl_last), fs[f]);
        CHECK(vkn_mtf_wait(fs[f], UINT64_MAX));
    }
    CHECK_EQ(atomic_load(&g_tl_sub) - h0, mk_submits - sub0);
    vkn_mtf_stamp st[64]; const int n = vkn_mtf_stamps_take(st, 64);
    CHECK(n >= 4);
    int found = 0; for (int i = 0; i < n; i++) { CHECK(st[i].gpu_end_ns >= st[i].gpu_begin_ns); CHECK(st[i].cpu_ns > 0); for (int f = 0; f < 4; f++) found += st[i].last == fs[f];
                                                 CHECK(st[i].gpu_cp_ns && st[i].gpu_cp_ns <= st[i].gpu_begin_ns); }   // [gidle 3.12] the CP's stamp before the begin
    CHECK_EQ(found, 4);
    CHECK_EQ(vkn_mtf_stamps_take(st, 64), 0);   // each once
    vkn_mtf_test_set_stamps(0); vkn_mtf_set_tl(NULL);
    uint64_t s; frame(4, 0, &s); CHECK(in_order());
    VkCommandBuffer b[64]; CHECK_EQ(vkn_mtf_last_submit(b, 64) >= NCTX && b[vkn_mtf_last_submit(b, 64) - 1] == vkn_mt_vk_cb_slot(NCTX - 1, vkn_mt_slot(NCTX - 1)), 1);
    CHECK(vkn_mtf_wait(s, UINT64_MAX));
    vkn_mtf_stats ss; vkn_mtf_stats_get(&ss); CHECK_EQ(ss.stamps_lost, 0);
    printf("stamps: %d submits stamped, %d taken, skipped %llu\n", mk_submits - sub0, n, (unsigned long long)ss.stamps_skipped);
}
// [P3] the split of DEPTH_OCCLUSION's recording: part A, two chunk buffers recorded on two threads (own pools), the tail; the frame list
// carries part A, chunk 1, chunk 2, the tail right where the context stands; each buffer passes the validator (passes paired, layouts at
// rest); the ring reuses the chunk / tail buffers two frames later (their waits); refusals (twice, a chunk not ended) change nothing
static vkn_rp_rec *g_xrec[NX];
typedef struct { int k; uint32_t slot; } xjob;
static void *chunk_thread(void *a) {
    const xjob *j = a; const uint32_t c = NCTX + (uint32_t)j->k;
    const VkCommandBuffer cb = vkn_mtf_begin(c, j->slot); CHECK(cb != VK_NULL_HANDLE);
    vkn_rp_rec_begin(g_xrec[j->k], cb, j->slot);
    vkn_rp_att dep = {g_dep, 0, 0, 0}, col = {g_col[5], 0, 0, 0};
    vkn_rp_targets(g_xrec[j->k], 1, &col, &dep);
    for (int d = 0; d < 3; d++) CHECK_EQ(vkn_rp_inside(g_xrec[j->k], NULL), 0);
    vkn_rp_rec_close(g_xrec[j->k]);
    CHECK_EQ(vkn_mtf_end(c), 0);
    return NULL;
}
static void split_frame(int f, int split, uint64_t *fs) {
    const uint32_t slot = (uint32_t)f & 1;
    for (int c = 0; c < NCTX; c++) {
        if (g_slot_serial[c][slot]) CHECK(vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX));
        const VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot); CHECK(cb != VK_NULL_HANDLE);
        vkn_rp_rec_begin(g_rec[c], cb, slot);
    }
    for (int c = 0; c < NCTX; c++) if (c != 5) record_ctx(c, f);
    record_ctx(5, f);   // part A (the setup)
    VkCommandBuffer a = VK_NULL_HANDLE, ch[2] = {0}, tl = VK_NULL_HANDLE;
    if (split) {
        a = vkn_mtf_cb(5);
        vkn_rp_outside(g_rec[5]);
        pthread_t t[2]; xjob j[2];
        for (int k = 0; k < 2; k++) { j[k] = (xjob){k, slot}; pthread_create(&t[k], NULL, chunk_thread, &j[k]); }
        for (int k = 0; k < 2; k++) pthread_join(t[k], NULL);
        for (int k = 0; k < 2; k++) ch[k] = vkn_mt_vk_cb_slot(NCTX + (uint32_t)k, slot);
        const uint32_t ins[2] = {NCTX, NCTX + 1};
        vkn_mtf_stats s0; vkn_mtf_stats_get(&s0);
        CHECK(vkn_mtf_split(5, ins, 2, NCTX) == VK_NULL_HANDLE);            // the tail cannot be one of the chunks
        uint32_t bad = 4; CHECK(vkn_mtf_split(5, &bad, 1, NCTX + 2) == VK_NULL_HANDLE);   // a context that is recording (not ended)
        vkn_mtf_stats s1; vkn_mtf_stats_get(&s1); CHECK_EQ(s1.split_fail - s0.split_fail, 2);
        tl = vkn_mtf_split(5, ins, 2, NCTX + 2);
        CHECK(tl != VK_NULL_HANDLE); CHECK(tl != a);
        CHECK(vkn_mtf_cb(5) == tl);
        CHECK(vkn_mtf_split(5, ins, 2, NCTX + 2) == VK_NULL_HANDLE);   // once a recording
        vkn_rp_rec_switch(g_rec[5], tl);
        CHECK_EQ(vkn_rp_inside(g_rec[5], NULL), 0);   // the targets stayed: the tail's pass (load)
        uint64_t tok = 0;   // (the caller marks outside a pass; the mark is the tail's; last frame only: the mock flags a reset while later frames fly)
        if (f == 5) { vkn_rp_outside(g_rec[5]); CHECK_EQ(vkn_mtf_mark(5, &tok), 0); CHECK_EQ((tok >> 8) & 0xff, NCTX + 2); }
    }
    const uint64_t q0 = vkn_mtf_queued();
    for (int c = 0; c < NCTX; c++) {
        vkn_rp_rec_close(g_rec[c]);
        CHECK_EQ(vkn_mtf_end((uint32_t)c), 0);
        const uint64_t s = vkn_mtf_queue((uint32_t)c);
        CHECK(s > 0);
        g_slot_serial[c][slot] = vkn_mtf_queued();
    }
    CHECK_EQ(vkn_mtf_queued() - q0, NCTX + (split ? 3 : 0));
    *fs = vkn_mtf_queued();
    CHECK_EQ(vkn_mtf_flush(), 0);
    VkCommandBuffer b[64]; const uint32_t n = vkn_mtf_last_submit(b, 64);
    CHECK_EQ(n >= NCTX + (split ? 3u : 0u), 1);
    const uint32_t k0 = n - NCTX - (split ? 3 : 0);
    uint32_t i = k0;
    for (int c = 0; c < NCTX; c++) {
        CHECK(b[i] == vkn_mt_vk_cb_slot((uint32_t)c, slot)); i++;
        if (c == 5 && split) { CHECK(b[i - 1] == a); CHECK(b[i] == ch[0]); CHECK(b[i + 1] == ch[1]); CHECK(b[i + 2] == tl); i += 3; }
    }
}
static void test_split(void) {
    for (int k = 0; k < NX; k++) g_xrec[k] = vkn_rp_rec_new(NCTX + (uint32_t)k);
    memset(g_slot_serial, 0, sizeof g_slot_serial);
    vkn_mtf_stats s0; vkn_mtf_stats_get(&s0);
    uint64_t fs[6];
    for (int f = 0; f < 6; f++) { split_frame(f, f != 3, &fs[f]); if (f >= 2) CHECK(vkn_mtf_wait(fs[f - 2], UINT64_MAX)); }
    CHECK(vkn_mtf_wait(fs[5], UINT64_MAX));
    vkn_mtf_stats s1; vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.splits - s0.splits, 5); CHECK_EQ(s1.chained - s0.chained, 15); CHECK_EQ(s1.chain_lost - s0.chain_lost, 0); CHECK_EQ(s1.split_dropped - s0.split_dropped, 0);
    all_rest("the split frames");
    CHECK_EQ(mk_val_errors, 0);
    printf("split: %llu splits, %llu chained buffers, %llu refused\n", (unsigned long long)(s1.splits - s0.splits), (unsigned long long)(s1.chained - s0.chained), (unsigned long long)(s1.split_fail - s0.split_fail));
}
// [ghost2 27.11] DM_VK_NATIVE_FBBREAK: a draw reading a target of its own set. Not written by the open pass: read in place; written (a draw
// for colour, vkn_rp_note_depth_write / a clear for depth): the pass ends first and the next draw reopens it; not open + a remembered clear
// of it: the clear runs first; another image: nothing; FBBREAK=0: counted stale, nothing changes. The validator checks the passes.
static void test_fb(void) {
    vkn_rp_fbdepth_set(0);   // [ghost5] (the depth read in place below: test_fbdepth)
    vkn_rp_rodepth_set(0);   // [5.17] (the draws here say nothing about depth writes: the rules as they were; RODEPTH: vkn_rodepth_test)
    for (int on = 0; on < 2; on++) {
        vkn_rp_fbbreak_set(on);
        vkn_rp_stats a, b; vkn_rp_stats_get(&a);
        vkn_img *x = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT), *z = mkimg(VK_FORMAT_D32_SFLOAT_S8_UINT, 32, 32, DS), *o = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT);
        CHECK(x && z && o);
        const uint32_t slot = 0;
        vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX);
        VkCommandBuffer cb = vkn_mtf_begin(3, slot); vkn_rp_rec *r = g_rec[3]; vkn_rp_rec_begin(r, cb, slot);
        vkn_rp_att ax = {x, 0, 0, 0}, az = {z, 0, 0, 0};
        vkn_rp_targets(r, 1, &ax, &az);
        CHECK_EQ(vkn_rp_feedback(r, o), 0);                         // not a target
        CHECK_EQ(vkn_rp_feedback(r, z), 0);                         // not open, nothing remembered: the begin will LOAD it
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);                        // a draw: colour written, depth not
        CHECK_EQ(vkn_rp_feedback(r, z), 0); CHECK(vkn_rp_is_open(r));   // depth read in place
        CHECK_EQ(vkn_rp_feedback(r, x), on); CHECK(vkn_rp_is_open(r) == !on);   // colour written by the pass: ended (on)
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);                        // reopened with LOAD
        vkn_rp_note_depth_write(r);
        CHECK_EQ(vkn_rp_feedback(r, z), on); CHECK(vkn_rp_is_open(r) == !on);
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);
        vkn_rp_outside(r);
        const VkClearColorValue red = {{1, 0, 0, 1}};
        vkn_rp_clear_color(r, 0, &red, 0xf);                        // remembered (no pass open)
        CHECK_EQ(vkn_rp_feedback(r, x), on);                        // runs first (on): the read sees it
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);
        vkn_rp_rec_close(r); vkn_mtf_end(3); g_slot_serial[3][slot] = vkn_mtf_queue(3); vkn_mtf_flush();
        CHECK(vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX));
        vkn_rp_stats_get(&b);
        CHECK_EQ(b.fb_reads - a.fb_reads, 5); CHECK_EQ(b.fb_in_place - a.fb_in_place, 1);
        CHECK_EQ(b.fb_breaks - a.fb_breaks, on ? 3u : 0u); CHECK_EQ(b.fb_stale - a.fb_stale, on ? 0u : 2u);
        CHECK_EQ(b.begins - a.begins, on ? 4u : 2u);
    }
    vkn_rp_fbbreak_set(1); vkn_rp_fbdepth_set(1);
}
// [5.5f.9 2.12] the framebuffer cache (review 28, 29)
static void fbc_rec(vkn_rp_rec *r, int c, uint32_t slot, vkn_img **t, int nt, int npass) {
    vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX);
    VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot); vkn_rp_rec_begin(r, cb, slot);
    int bad = 0;
    for (int j = 0; j < npass; j++) {
        vkn_rp_att a = {t[j % nt], 0, 0, 0};
        vkn_rp_targets(r, 1, &a, NULL);
        if (vkn_rp_inside(r, NULL)) bad++;                                    // a draw: the pass begins
        if (j % 7 == 0) { const VkClearColorValue cv = {{0.1f * (float)(j % 10), 0, 0, 1}}; vkn_rp_clear_color(r, 0, &cv, 0xf); }   // a clear inside it
    }
    CHECK_EQ(bad, 0);
    vkn_rp_rec_close(r); vkn_mtf_end((uint32_t)c); g_slot_serial[c][slot] = vkn_mtf_queue((uint32_t)c); vkn_mtf_flush();
}
static void test_fbcache(void) {
    enum { NT = 6, NP = 150, C = 4 };
    vkn_rp_rec *r = g_rec[C];
    vkn_img *t[NT]; for (int i = 0; i < NT; i++) { t[i] = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT); CHECK(t[i] && t[i]->bound); }
    for (int fc = 0; fc < 2; fc++) {
        vkn_rp_fbcache_set(fc);
        vkn_rp_stats a, b; vkn_rp_stats_get(&a);
        const uint64_t e0 = mk_errors, v0 = mk_val_errors;
        for (int f = 0; f < 4; f++) fbc_rec(r, C, (uint32_t)f & 1, t, NT, NP);
        CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
        vkn_rp_stats_get(&b);
        CHECK_EQ(b.begins - a.begins, 4 * NP); CHECK_EQ(b.fb_fail - a.fb_fail, 0);
        if (fc) { CHECK_EQ(b.fb_made - a.fb_made, NT); CHECK_EQ(b.fb_hits - a.fb_hits, 4 * NP - NT); }
        else { CHECK_EQ(b.fb_made - a.fb_made, 4 * NP); CHECK_EQ(b.fb_hits - a.fb_hits, 0); }
        CHECK_EQ(mk_errors, e0); CHECK_EQ(mk_val_errors, v0);
        printf("fbcache: FBCACHE=%d: %d passes in one recording x 4, framebuffers made %llu, found again %llu, refused %llu\n", fc, NP,
               (unsigned long long)(b.fb_made - a.fb_made), (unsigned long long)(b.fb_hits - a.fb_hits), (unsigned long long)(b.fb_fail - a.fb_fail));
    }
    // =1: an image goes, another comes (its vkn_img may sit at the same address): a framebuffer of its own, no dead view
    vkn_rp_fbcache_set(1);
    vkn_rp_stats a, b; vkn_rp_stats_get(&a);
    const uint64_t e0 = mk_errors, v0 = mk_val_errors;
    vkn_img *old = t[0];
    CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    vkn_heap_set_grace_ms(0); vkn_img_release(old); vkn_heap_collect(0); vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
    t[0] = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT); CHECK(t[0] && t[0]->bound);
    for (int f = 0; f < 4; f++) fbc_rec(r, C, (uint32_t)f & 1, t, NT, 12);
    CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    vkn_rp_stats_get(&b);
    CHECK_EQ(b.fb_made - a.fb_made, 1);   // the new image's
    CHECK_EQ(mk_errors, e0); CHECK_EQ(mk_val_errors, v0);
    // one target for a while: the others' framebuffers (and the dead image's) go; the live count of the context's falls
    const uint64_t live0 = mk_live(MK_FB);
    for (int f = 0; f < 12; f++) fbc_rec(r, C, (uint32_t)f & 1, t, 1, 3);
    CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    vkn_rp_stats_get(&b);
    CHECK(mk_live(MK_FB) + (NT - 1) <= live0); CHECK(b.fb_evicted - a.fb_evicted >= NT);
    CHECK_EQ(mk_errors, e0); CHECK_EQ(mk_val_errors, v0);
    printf("fbcache: an image replaced -> 1 framebuffer made; one target for 12 recordings -> evicted %llu, live %llu -> %llu\n",
           (unsigned long long)(b.fb_evicted - a.fb_evicted), (unsigned long long)live0, (unsigned long long)mk_live(MK_FB));
    vkn_heap_set_grace_ms(0); for (int i = 0; i < NT; i++) vkn_img_release(t[i]); vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
}
// [ghost5 28.11] DM_VK_NATIVE_FBDEPTH: a draw sampling the depth of its own open pass that the pass has not written. =1: the pass ends
// first when it holds a draw that does not read that depth; the reader reopens with LOAD; the next reader of the run reads in place
// (nothing could have written the depth since the reopen); another draw in between: the next reader ends the pass again. =0: always in place.
static void test_fbdepth(void) {
    vkn_rp_rodepth_set(0);   // [5.17] (as test_fb)
    for (int fd = 0; fd < 2; fd++) {
        vkn_rp_fbbreak_set(1); vkn_rp_fbdepth_set(fd);
        vkn_rp_stats a, b; vkn_rp_stats_get(&a);
        vkn_img *x = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT), *z = mkimg(VK_FORMAT_D32_SFLOAT_S8_UINT, 32, 32, DS);
        CHECK(x && z);
        const uint32_t slot = 0;
        vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX);
        VkCommandBuffer cb = vkn_mtf_begin(3, slot); vkn_rp_rec *r = g_rec[3]; vkn_rp_rec_begin(r, cb, slot);
        vkn_rp_att ax = {x, 0, 0, 0}, az = {z, 0, 0, 0};
        vkn_rp_targets(r, 1, &ax, &az);
        CHECK_EQ(vkn_rp_feedback(r, z), 0);                         // not open: the begin LOADs it; this draw is a reader
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);                        // (the first draw of the pass: nothing to end)
        CHECK_EQ(vkn_rp_feedback(r, z), 0); CHECK_EQ(vkn_rp_inside(r, NULL), 0);   // a run of readers: in place
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);                        // another draw (not a reader, no depth write noted)
        CHECK_EQ(vkn_rp_feedback(r, z), fd); CHECK(vkn_rp_is_open(r) == !fd);   // ended first (fd)
        CHECK_EQ(vkn_rp_inside(r, NULL), 0);                        // reopened with LOAD
        CHECK_EQ(vkn_rp_feedback(r, z), 0); CHECK_EQ(vkn_rp_inside(r, NULL), 0);   // the next reader of the run: in place
        CHECK_EQ(vkn_rp_feedback(r, x), 1); CHECK_EQ(vkn_rp_inside(r, NULL), 0);   // colour written: FBBREAK ends it as before
        vkn_rp_rec_close(r); vkn_mtf_end(3); g_slot_serial[3][slot] = vkn_mtf_queue(3); vkn_mtf_flush();
        CHECK(vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX));
        vkn_rp_stats_get(&b);
        CHECK_EQ(b.fb_reads - a.fb_reads, 5); CHECK_EQ(b.fb_dep_breaks - a.fb_dep_breaks, fd ? 1u : 0u);
        CHECK_EQ(b.fb_in_place - a.fb_in_place, fd ? 2u : 3u); CHECK_EQ(b.fb_breaks - a.fb_breaks, 1u);
        CHECK_EQ(b.begins - a.begins, fd ? 3u : 2u);
    }
    vkn_rp_fbbreak_set(1); vkn_rp_fbdepth_set(1); vkn_rp_rodepth_set(1);
}
// [4.4 29.11] vkn_rp_hold: a dependency held across the open pass runs right after the pass ends (the validator: a barrier inside a pass
// is an error, so the callback's barrier proves where it lands), once; refused without an open pass / with one held; the work counter
// (+1 a pass begin, an outside call, an image clear), the draws of the open pass; a recording that ends with one held runs it at its close.
static int g_hold_runs; static vkn_rp_rec *g_hold_r;
static void hold_cb(VkCommandBuffer cb, void *u) {
    CHECK(u == (void *)&g_hold_runs); CHECK(!vkn_rp_is_open(g_hold_r)); g_hold_runs++;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 0, NULL);
}
static void test_hold(void) {
    vkn_rp_stats a, b; vkn_rp_stats_get(&a);
    const uint32_t slot = 0;
    vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX);
    VkCommandBuffer cb = vkn_mtf_begin(3, slot); vkn_rp_rec *r = g_rec[3]; vkn_rp_rec_begin(r, cb, slot); g_hold_r = r; g_hold_runs = 0;
    vkn_rp_att ac = {g_col[3], 0, 0, 0}, az = {g_dep, 0, 0, 0};
    vkn_rp_targets(r, 1, &ac, &az);
    CHECK_EQ(vkn_rp_hold(r, hold_cb, &g_hold_runs), 0);                // no pass open
    const uint64_t w0 = vkn_rp_work(r);
    CHECK_EQ(vkn_rp_pass_draws(r), 0);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0); CHECK_EQ(vkn_rp_work(r), w0 + 1); CHECK_EQ(vkn_rp_pass_draws(r), 1);
    CHECK_EQ(vkn_rp_hold(r, hold_cb, &g_hold_runs), 1); CHECK(vkn_rp_held(r));
    CHECK_EQ(vkn_rp_hold(r, hold_cb, &g_hold_runs), 0);                // one at a time
    CHECK_EQ(vkn_rp_inside(r, NULL), 0); CHECK_EQ(vkn_rp_pass_draws(r), 2); CHECK(vkn_rp_is_open(r));   // the next draw: the same pass
    CHECK_EQ(g_hold_runs, 0);
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);                         // the end: then the held one, outside the pass
    CHECK_EQ(g_hold_runs, 1); CHECK(!vkn_rp_held(r)); CHECK_EQ(vkn_rp_work(r), w0 + 2); CHECK_EQ(vkn_rp_pass_draws(r), 0);
    vkn_rp_outside(r); CHECK_EQ(g_hold_runs, 1); CHECK_EQ(vkn_rp_work(r), w0 + 3);   // (once)
    uint32_t n = 9; vkn_rp_att col[VKN_RP_COLORS], dep; int hd = 0;
    CHECK_EQ(vkn_rp_cur(r, &n, col, &dep, &hd), 0); CHECK_EQ(n, 1); CHECK(col[0].img == g_col[3]); CHECK(hd && dep.img == g_dep);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0); CHECK_EQ(vkn_rp_hold(r, hold_cb, &g_hold_runs), 1);
    vkn_rp_rec_close(r); CHECK_EQ(g_hold_runs, 2);                     // the close ends the pass: the held one runs before vkEndCommandBuffer
    vkn_mtf_end(3); g_slot_serial[3][slot] = vkn_mtf_queue(3); vkn_mtf_flush();
    CHECK(vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX));
    vkn_rp_stats_get(&b);
    CHECK_EQ(b.holds - a.holds, 2); CHECK_EQ(b.holds_refused - a.holds_refused, 2); CHECK_EQ(b.holds_run - a.holds_run, 2);
}
// [ghostfix] DM_VK_NATIVE_DEPTH_GENERAL: 1 (default) = depth rests in GENERAL, depth attachment initial/final/subpass layout GENERAL,
// dep[0] includes FRAGMENT_SHADER/SHADER_READ; 0 = legacy SHADER_READ_ONLY_OPTIMAL / DEPTH_STENCIL_ATTACHMENT_OPTIMAL.
static void test_depth_general(void) {
    CHECK_EQ(vkn_rp_depth_general(), 1);
    for (int on = 1; on >= 0; on--) {
        vkn_rp_depth_general_set(on);
        vkn_img *c = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, RT);
        vkn_img *z = mkimg(VK_FORMAT_D32_SFLOAT_S8_UINT, 32, 32, DS);
        CHECK(c && z);
        CHECK_EQ(vkn_rp_rest(c), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        CHECK_EQ(vkn_rp_rest(z), on ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        const uint32_t slot = 0;
        vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX);
        VkCommandBuffer cb = vkn_mtf_begin(3, slot); vkn_rp_rec *r = g_rec[3]; vkn_rp_rec_begin(r, cb, slot);
        vkn_rp_att ac = {c, 0, 0, 0}, az = {z, 0, 0, 0};
        vkn_rp_targets(r, 1, &ac, &az);
        vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);
        mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)info.rp);
        CHECK(o && o->rp.natt == 2 && o->rp.has_depth && o->rp.ndep == 2);
        if (o) {
            const VkImageLayout drest = on ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            const VkImageLayout dsub = on ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            CHECK_EQ(o->rp.att[1].initialLayout, drest);
            CHECK_EQ(o->rp.att[1].finalLayout, drest);
            CHECK_EQ(o->rp.depth.layout, dsub);
            CHECK_EQ((o->rp.dep[0].dstStageMask & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) != 0, on);
            CHECK_EQ((o->rp.dep[0].dstAccessMask & VK_ACCESS_SHADER_READ_BIT) != 0, on);
        }
        vkn_rp_rec_close(r); vkn_mtf_end(3); g_slot_serial[3][slot] = vkn_mtf_queue(3); vkn_mtf_flush();
        CHECK(vkn_mtf_wait(g_slot_serial[3][slot], UINT64_MAX));
        CHECK_EQ(layout_of(z->img), on ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    vkn_rp_depth_general_set(1);
}
// ---- [5.5f.1 2.12] the completion model ----
static int pending_cb(void) {   // command buffers of the mock still in flight
    int n = 0; pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < mk_nobj; i++) if (mk_obj_tab[i]->kind == MK_CB && mk_obj_tab[i]->pend_seq) n++;
    pthread_mutex_unlock(&mk_mu); return n;
}
static void rb(int c, uint32_t slot) {   // the engine's ring wait, begin
    if (g_slot_serial[c][slot]) CHECK(vkn_mtf_wait(g_slot_serial[c][slot], UINT64_MAX));
    vkn_rp_rec_begin(g_rec[c], vkn_mtf_begin((uint32_t)c, slot), slot);
}
static uint64_t rq(int c, uint32_t slot) { vkn_rp_rec_close(g_rec[c]); CHECK_EQ(vkn_mtf_end((uint32_t)c), 0); return g_slot_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
typedef struct { uint64_t s; _Atomic int ok, out; } wait_arg;
static void *wait_thread(void *p) { wait_arg *w = p; atomic_store(&w->ok, vkn_mtf_wait(w->s, UINT64_MAX)); atomic_store(&w->out, 1); return NULL; }
static void ms_sleep(long ms) { struct timespec d = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&d, NULL); }
static void mk_set(int *v, int x) { pthread_mutex_lock(&mk_mu); *v = x; pthread_mutex_unlock(&mk_mu); }
static int mk_get(const int *v) { pthread_mutex_lock(&mk_mu); const int x = *v; pthread_mutex_unlock(&mk_mu); return x; }
static void test_fail_keeps(void) {   // review 02
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int e0 = mk_errors; const uint32_t slot = 0;
    rb(0, slot); rb(1, slot);
    const uint64_t a = rq(0, slot); vkn_mtf_flush();   // N-1: in flight (the mock holds its fence until somebody waits)
    const uint64_t b = rq(1, slot);
    pthread_mutex_lock(&mk_mu); mk_fail_submit = 1; mk_fail_submit_r = VK_ERROR_OUT_OF_HOST_MEMORY; pthread_mutex_unlock(&mk_mu);
    vkn_mtf_flush();   // N: vkQueueSubmit fails
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.submit_fail - s0.submit_fail, 1);
    CHECK(!vkn_mtf_done(a)); CHECK(!vkn_mtf_done(b));   // N-1 still runs: neither counts as done (done used to jump to N)
    CHECK(pending_cb() >= 1);
    vkn_rp_rec_begin(g_rec[0], vkn_mtf_begin(0, slot), slot);   // N-1's buffer again, no ring wait by the engine: the core waits for its fence
    CHECK_EQ(mk_errors, e0);
    CHECK(vkn_mtf_done(a)); CHECK(vkn_mtf_done(b));
    rq(0, slot); vkn_mtf_flush(); CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    rb(1, slot); rq(1, slot); vkn_mtf_flush(); CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));   // the failed buffer records again
    mk_set(&mk_fail_submit_r, 0);
    CHECK_EQ(mk_errors, e0);
}
static void test_stuck(void) {   // review 01
    extern void vkn_mtf_test_set_fence_cap(uint64_t);
    vkn_mtf_test_set_fence_cap(20000000ull);   // 20 ms instead of 5 s
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int e0 = mk_errors; const uint32_t slot = 1;
    rb(2, slot); const uint64_t a = rq(2, slot); vkn_mtf_flush();
    mk_set(&mk_fence_stuck, 1);
    wait_arg w = {a, 0, 0}; pthread_t t; pthread_create(&t, NULL, wait_thread, &w);
    ms_sleep(80);
    CHECK(!atomic_load(&w.out));            // no limit: still waiting four caps later (it used to return 1 after the cap)
    CHECK(!vkn_mtf_done(a));
    CHECK(!vkn_mtf_wait(a, 5000000ull));    // a limit: 0
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.fence_timeouts - s0.fence_timeouts, 1);   // reported once
    CHECK(s1.wait_timeouts - s0.wait_timeouts >= 1);
    CHECK(pending_cb() >= 1);
    mk_set(&mk_fence_stuck, 0);
    pthread_join(t, NULL); CHECK(atomic_load(&w.ok));
    vkn_rp_rec_begin(g_rec[2], vkn_mtf_begin(2, slot), slot);   // no reset of a buffer in flight, no reset of a pending fence
    rq(2, slot); vkn_mtf_flush(); CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    CHECK_EQ(mk_errors, e0);
    vkn_mtf_test_set_fence_cap(0);
}
static void test_ring_waiter(void) {   // review 02's addendum: 64 in flight + a waiter on the oldest
    extern int vkn_mtf_test_set_subs(int);
    CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
    CHECK_EQ(vkn_mtf_test_set_subs(4), 0);
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int e0 = mk_errors; const uint32_t slot = 0;
    uint64_t q[5];
    for (int i = 0; i < 5; i++) rb(3 + i, slot);
    for (int i = 0; i < 4; i++) { q[i] = rq(3 + i, slot); vkn_mtf_flush(); }   // every fence slot in flight
    CHECK(!vkn_mtf_done(q[0])); CHECK(pending_cb() >= 4);
    mk_set(&mk_park_wait, 1);
    wait_arg w = {q[0], 0, 0}; pthread_t t; pthread_create(&t, NULL, wait_thread, &w);
    for (int i = 0; i < 2000 && mk_get(&mk_park_wait) != 2; i++) ms_sleep(1);
    CHECK_EQ(mk_get(&mk_park_wait), 2);     // the waiter sits in vkWaitForFences on the oldest fence
    q[4] = rq(7, slot); vkn_mtf_flush();    // a fifth submit
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(s1.submit_fail - s0.submit_fail, 0);   // it went through (it used to be dropped: "no free fence ... buffers lost")
    CHECK(s1.ring_waits - s0.ring_waits >= 1);
    CHECK(vkn_mtf_done(q[1]));
    mk_set(&mk_park_wait, 0);
    pthread_join(t, NULL); CHECK(atomic_load(&w.ok));
    CHECK(vkn_mtf_wait(q[4], UINT64_MAX));
    CHECK_EQ(mk_errors, e0);
    CHECK_EQ(vkn_mtf_test_set_subs(64), 0);
}
// [7.4 3.12] route B's safe-mode ladder (host/hle_etr_safe.c in the app; weak in vkn_mtf.c): every count, the note after a loss, the test switch
static _Atomic int g_safe_records, g_safe_notes, g_safe_fake; static char g_safe_why[200];
int xbg_safe_mode_record(const char *why);
int xbg_safe_mode_record(const char *why) { snprintf(g_safe_why, sizeof g_safe_why, "%s", why ? why : ""); return ++g_safe_records; }
void vkn_safe_note_lost(const char *where);
void vkn_safe_note_lost(const char *where) { (void)where; g_safe_notes++; }
int vkn_safe_fake_submit(void);
int vkn_safe_fake_submit(void) { return atomic_exchange(&g_safe_fake, 0); }
static void test_fake_hang(void) {   // DM_GFX_FAKE_GPU_CRASH=<s>:hang: the submit goes through, one count of a fence that never signalled
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int e0 = mk_errors, r0 = g_safe_records;
    atomic_store(&g_safe_fake, 2);
    rb(8, 0); const uint64_t a = rq(8, 0); vkn_mtf_flush();
    CHECK_EQ(g_safe_records - r0, 1); CHECK(strstr(g_safe_why, "hang") != NULL);
    mk_gpu_finish_all(); CHECK(vkn_mtf_wait(a, UINT64_MAX));
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.submit_fail - s0.submit_fail, 0);
    CHECK_EQ(mk_errors, e0);
}
static void test_lost(void) {   // the last test: the latch stays
    vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    const int e0 = mk_errors, r0 = g_safe_records, n0 = g_safe_notes;
    rb(9, 0); const uint64_t a = rq(9, 0); vkn_mtf_flush();
    mk_set(&mk_fence_lost, 1);
    CHECK(vkn_mtf_wait(a, UINT64_MAX));      // VK_ERROR_DEVICE_LOST: counted finished
    mk_set(&mk_fence_lost, 0);
    vkn_mtf_stats_get(&s1); CHECK(s1.fence_lost - s0.fence_lost >= 1);
    CHECK(g_safe_records - r0 >= 1); CHECK(strstr(g_safe_why, "VK_ERROR_DEVICE_LOST") != NULL);   // [7.4] a loss seen by a fence wait counts
    CHECK_EQ(g_safe_notes - n0, 1);          // [7.4] one note for the app
    CHECK(!vkn_mtf_lost());                  // (lost_stop off: submits go on)
    rb(10, 0); const uint64_t b = rq(10, 0); vkn_mtf_flush();
    CHECK(vkn_mtf_done(b));                  // after the loss a submit counts as finished at once
    mk_gpu_finish_all();                     // (the mock's fences of the confirmed submits: a lost device reuses their slots at once)
    atomic_store(&g_safe_fake, 1);           // [7.4] DM_GFX_FAKE_GPU_CRASH=<s>:lost: the submit fails as a lost device (no vkQueueSubmit)
    rb(11, 0); const uint64_t c = rq(11, 0); vkn_mtf_flush();
    vkn_mtf_stats_get(&s0); CHECK(s0.submit_fail - s1.submit_fail >= 1); CHECK(vkn_mtf_done(c));
    CHECK_EQ(g_safe_notes - n0, 1);          // (the latch was set already: no second note)
    mk_gpu_finish_all();
    CHECK_EQ(mk_errors, e0);
}
// ---- [5.5f.2 2.12] the presenter's waits without the queue lock ----
static pthread_mutex_t g_qmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_pres_in, g_watch_on;
static void q_lock(void *p) { (void)p; dm_present_queue_lock(); }
static void q_unlock(void *p) { (void)p; dm_present_queue_unlock(); }
typedef struct { VkResult r; } pres_arg;
static void *pres_thread(void *p) {   // android/vulkan_present.cpp present(): render_mutex held, the queue drained before the swapchain is made again
    pres_arg *a = p; const vkn_dev *d = vkn_device();
    dm_present_queue_lock();
    atomic_store(&g_pres_in, 1);
#ifdef MTF_TEST_OLD_PRESENT_WAIT
    a->r = vkQueueWaitIdle(d->queue);   // the old presenter: waited holding the lock (review 03)
#else
    VkFence f = VK_NULL_HANDLE; const vkn_qw_lock lk = {q_lock, q_unlock, NULL};
    a->r = vkn_qw_idle(d->dev, d->queue, &f, &lk, vkn_mtf_gate_tick);
#endif
    dm_present_queue_unlock();
#ifndef MTF_TEST_OLD_PRESENT_WAIT
    if (f) vkDestroyFence(d->dev, f, NULL);
#endif
    return NULL;
}
static void *flush_thread(void *p) { (void)p; vkn_mtf_flush(); return NULL; }
static void *watchdog(void *p) {
    for (int i = 0; i < 500 && atomic_load(&g_watch_on); i++) ms_sleep(10);
    if (atomic_load(&g_watch_on)) { printf("FAIL %s: hung for 5 s (presenter / submitter / signal cycle)\nvkn_mtf_test: hung\n", (const char *)p); fflush(stdout); _exit(1); }
    return NULL;
}
static void test_present_cycle(void) {
    extern void vkn_mtf_test_set_gpu_gate(int);
    static volatile uint32_t word = 700;
    vkn_mtf_test_set_gpu_gate(1);
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = &g_qmu; pthread_mutex_unlock(&mk_mu);
    const int e0 = mk_errors;
    for (int round = 0; round < 2; round++) {   // 0: the signal comes; 1: nobody signals - the presenter's tick forces the gate after gate_ms
        vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
        const uint32_t slot = (uint32_t)round & 1;
        gg_frame(slot, &word, word + 1); vkn_mtf_flush();   // END_FRAME's tail waits on the GPU for the host event
        CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][slot]));
        rb(8, slot ^ 1u); rq(8, slot ^ 1u);   // a submitter's item: submitted by another thread, which holds the list's mutex for the queue lock
        atomic_store(&g_watch_on, 1); atomic_store(&g_pres_in, 0);
        pthread_t wd, tp, ts; pres_arg pa = {VK_ERROR_UNKNOWN};
        pthread_create(&wd, NULL, watchdog, (void *)"present cycle");
        pthread_create(&tp, NULL, pres_thread, &pa);
        while (!atomic_load(&g_pres_in)) ms_sleep(1);
        ms_sleep(3);   // the presenter waits for the queue
        pthread_create(&ts, NULL, flush_thread, NULL);
        ms_sleep(3);
        if (round == 0) { __atomic_store_n(&word, word + 1, __ATOMIC_RELEASE); vkn_mtf_poke(); }   // the signal: needs the list's mutex
        pthread_join(ts, NULL); pthread_join(tp, NULL);
        atomic_store(&g_watch_on, 0); pthread_join(wd, NULL);
        CHECK_EQ(pa.r, VK_SUCCESS);
        CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
        vkn_mtf_stats_get(&s1);
        if (round == 0) { CHECK_EQ(s1.gg_forced - s0.gg_forced, 0); CHECK_EQ((s1.gg_open_poke + s1.gg_open_poll) - (s0.gg_open_poke + s0.gg_open_poll), 1); }
        else { CHECK_EQ(s1.gg_forced - s0.gg_forced, 1); CHECK(s1.gate_ticks - s0.gate_ticks >= 1); }
    }
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = NULL; pthread_mutex_unlock(&mk_mu);
    vkn_mtf_test_set_gpu_gate(0);
    CHECK_EQ(mk_errors, e0);
}
// ---- [Р13 2.12] minimise / restore during a frame: the presenter's waits for the window and its fence without the queue lock ----
static pthread_mutex_t g_wmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_wcv = PTHREAD_COND_INITIALIZER;
static int g_wlive = 1;                                          // under g_wmu: vulkan_present.cpp's `desired != nullptr`
static pthread_mutex_t g_present_mu = PTHREAD_MUTEX_INITIALIZER; // present_mutex: one present at a time
static _Atomic int g_pstage;                                     // 1 in the fence wait, 2 waiting for the window, 3 out
static void win_set(int live) { pthread_mutex_lock(&g_wmu); g_wlive = live; pthread_cond_broadcast(&g_wcv); pthread_mutex_unlock(&g_wmu); }
static void win_wait(void) {   // wait_window(): returns at once with a window; else waits for one - qunlocked (the queue lock let go)
    pthread_mutex_lock(&g_wmu); const int live = g_wlive; pthread_mutex_unlock(&g_wmu);
    if (live) return;
    atomic_store(&g_pstage, 2);
#ifndef MTF_TEST_OLD_WINDOW_WAIT
    dm_present_queue_unlock();
#endif
    pthread_mutex_lock(&g_wmu); while (!g_wlive) pthread_cond_wait(&g_wcv, &g_wmu); pthread_mutex_unlock(&g_wmu);
#ifndef MTF_TEST_OLD_WINDOW_WAIT
    dm_present_queue_lock();
#endif
}
typedef struct { VkFence prev; VkResult r; } min_arg;
static void *min_presenter(void *p) {   // present(): present_mutex, the queue lock, the overlap fence (<= 10 s), the window, the drain, the submit
    min_arg *a = p; const vkn_dev *d = vkn_device();
    const vkn_qw_lock lk = {q_lock, q_unlock, NULL};
    pthread_mutex_lock(&g_present_mu); dm_present_queue_lock();
    atomic_store(&g_pstage, 1);
    a->r = vkn_qw_fence(d->dev, a->prev, 10000000000ull, &lk, vkn_mtf_gate_tick);   // the previous present's fence (overlap)
    if (a->r == VK_SUCCESS) {
        win_wait();                                                                  // minimised: the background
        VkFence idle = VK_NULL_HANDLE;
        a->r = vkn_qw_idle(d->dev, d->queue, &idle, &lk, vkn_mtf_gate_tick);         // restored: the queue drained before the new swapchain
        if (idle) vkDestroyFence(d->dev, idle, NULL);
    }
    atomic_store(&g_pstage, 3);
    dm_present_queue_unlock(); pthread_mutex_unlock(&g_present_mu);
    return NULL;
}
typedef struct { _Atomic int done; } flush_arg;
static void *flush_mark(void *p) { vkn_mtf_flush(); atomic_store(&((flush_arg *)p)->done, 1); return NULL; }
static void test_present_minimise(void) {
    extern void vkn_mtf_test_set_gpu_gate(int);
    static volatile uint32_t word = 900;
    vkn_mtf_test_set_gpu_gate(1);
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = &g_qmu; pthread_mutex_unlock(&mk_mu);
    const vkn_dev *d = vkn_device(); const int e0 = mk_errors;
    uint64_t sub_ms_max = 0;
    for (int round = 0; round < 10; round++) {
        const uint32_t slot = (uint32_t)round & 1;
        gg_frame(slot, &word, word + 1); vkn_mtf_flush();   // END_FRAME's tail waits on the GPU for the host event
        CHECK(!vkn_mtf_done(g_slot_serial[NCTX - 1][slot]));
        VkFence prev = VK_NULL_HANDLE; const VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
        CHECK_EQ(vkCreateFence(d->dev, &fi, NULL, &prev), VK_SUCCESS);
        dm_present_queue_lock(); CHECK_EQ(vkQueueSubmit(d->queue, 0, NULL, prev), VK_SUCCESS); dm_present_queue_unlock();   // the previous present: behind the tail
        atomic_store(&g_watch_on, 1); atomic_store(&g_pstage, 0);
        pthread_t wd, tp; min_arg ma = {prev, VK_ERROR_UNKNOWN};
        pthread_create(&wd, NULL, watchdog, (void *)"minimise");
        if (!(round & 1)) win_set(0);                        // minimised before the present
        pthread_create(&tp, NULL, min_presenter, &ma);
        while (atomic_load(&g_pstage) < 1) ms_sleep(1);
        if (round & 1) { ms_sleep(2); win_set(0); }          // minimised while the present waits for its fence
        ms_sleep(2);
        __atomic_store_n(&word, word + 1, __ATOMIC_RELEASE); vkn_mtf_poke();   // the signal (needs the list's mutex)
        for (int i = 0; i < 2000 && atomic_load(&g_pstage) < 2; i++) ms_sleep(1);
        CHECK_EQ(atomic_load(&g_pstage), 2);                 // in the background, waiting for the window
        rb(8, slot ^ 1u); rq(8, slot ^ 1u);                  // a submitter's item while the app is in the background
        flush_arg fa = {0}; pthread_t ts; const uint64_t t0 = vkn_now_ns();
        pthread_create(&ts, NULL, flush_mark, &fa);
        for (int i = 0; i < 1000 && !atomic_load(&fa.done); i++) ms_sleep(1);
        const uint64_t ms = (vkn_now_ns() - t0) / 1000000ull; if (ms > sub_ms_max) sub_ms_max = ms;
        CHECK(atomic_load(&fa.done));                        // went through while the presenter waits (old: stands until the restore)
        CHECK_EQ(atomic_load(&g_pstage), 2);                 // (the window still gone)
        win_set(1);                                          // restored
        pthread_join(tp, NULL); pthread_join(ts, NULL);
        atomic_store(&g_watch_on, 0); pthread_join(wd, NULL);
        CHECK_EQ(ma.r, VK_SUCCESS); CHECK_EQ(atomic_load(&g_pstage), 3);
        CHECK(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX));
        vkDestroyFence(d->dev, prev, NULL);
    }
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = NULL; pthread_mutex_unlock(&mk_mu);
    vkn_mtf_test_set_gpu_gate(0);
    CHECK_EQ(mk_errors, e0);
    printf("minimise: 10 rounds, a submitter in the background went through in <= %llu ms\n", (unsigned long long)sub_ms_max);
}
// ---- [apres 3.12] the asynchronous present (cfg.apresent): phase A on this thread, phase B (vkQueuePresentKHR, 20 ms of "driver" with the queue
// lock held) on the present thread; every path of ours that submits the next frame's work waits for it (flush, early flush by a wait, begin of a
// listed buffer, submit-each), the next present too (its acquire); a suspend waits for it like a present in flight; a phase B failure goes to the
// present's failure path; =0: the one-call presenter, nothing of the two phases. The queue lock is a real mutex (mk_qlock_mu).
static uint64_t ap_pres(void) { return vkn_mtf_present(g_win->img, g_win->d.format, 64, 32, g_win->d.levels, g_win->d.layers, vkn_rp_rest(g_win), NULL, 1); }
static void ap_drain(void) { vkn_mtf_susp_report r; CHECK_EQ(vkn_mtf_suspend(1, 200, &r), 0); CHECK_EQ(vkn_mtf_suspend(0, 0, &r), 0); CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a)); }
static void test_apres(void) {
    extern void vkn_mtf_test_set_apresent(int, uint32_t, int);
    g_main_th = pthread_self();
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = &g_qmu; pthread_mutex_unlock(&mk_mu);
    const int e0 = mk_errors; vkn_mtf_stats s0, s1; vkn_mtf_stats_get(&s0);
    vkn_mtf_test_set_apresent(1, 0, 1);
    CHECK(vkn_mtf_apresent_able());
    atomic_store(&g_ap_b_us, 20000);
    uint64_t fs; const uint32_t slot = 0;
    // 1. frames: the present returns before its phase B; the next frame's flush waits for it
    for (int f = 0; f < 3; f++) {
        frame(40 + f, 1, &fs);
        const uint64_t t0 = vkn_now_ns(); const uint64_t ps = ap_pres(); const uint64_t dt = vkn_now_ns() - t0;
        CHECK(ps >= fs); CHECK_EQ(vkn_mtf_apresent_mode(), 1);
        printf("apres: frame %d: the present returned in %.2f ms (phase B: 20 ms of driver on the present thread)\n", f, dt / 1e6);
    }
    CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    // 2. each path that submits waits for the pending phase B: flush, an early flush by a wait, a begin of a listed buffer, submit-each
    vkn_mtf_stats_get(&s1); const uint64_t ow0 = s1.apr_order_waits;
    // (each present first: it pumps everything queued before it; the next frame's buffers come after it)
    ap_pres(); rb(2, slot); rq(2, slot); CHECK_EQ(vkn_mtf_flush(), 0); CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a));                          // flush
    ap_pres(); rb(3, slot); const uint64_t q3 = rq(3, slot); CHECK(vkn_mtf_wait(q3, UINT64_MAX)); CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a));   // early flush by a wait
    ap_pres(); rb(4, slot); rq(4, slot); vkn_rp_rec_begin(g_rec[4], vkn_mtf_begin(4, slot), slot); CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a)); // begin of a listed buffer
    rq(4, slot); vkn_mtf_flush();
    extern void vkn_mtf_test_set_submit(int);
    ap_pres(); rb(5, slot); vkn_mtf_test_set_submit(VKN_MTF_SUBMIT_EACH); rq(5, slot); vkn_mtf_test_set_submit(VKN_MTF_SUBMIT_ONE);
    CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a));                                                                                              // submit-each
    vkn_mtf_stats_get(&s1); CHECK(s1.apr_order_waits - ow0 >= 4);
    // 3. two presents in a row: the second one's phase A waits for the first one's phase B (room, depth 1)
    const uint64_t rw0 = s1.apr_room_waits;
    ap_pres(); ap_pres(); vkn_mtf_stats_get(&s1); CHECK_EQ(s1.apr_room_waits - rw0, 1);
    // 4. a suspend while phase B runs: it waits for it (a present in flight), nothing of the present left when it returns; the release makes nothing
    ap_drain(); ap_pres();
    vkn_mtf_susp_report r; const uint64_t t1 = vkn_now_ns();
    CHECK_EQ(vkn_mtf_suspend(1, 200, &r), 0);
    const uint64_t dts = vkn_now_ns() - t1;
    CHECK_EQ(r.pres_waited, 1); CHECK_EQ(atomic_load(&g_ap_b), atomic_load(&g_ap_a)); CHECK(r.idle);
    CHECK_EQ(vkn_mtf_suspend(0, 0, &r), 0); CHECK_EQ(r.released, 0);
    printf("apres: a suspend during phase B waited %.2f ms for it\n", dts / 1e6);
    // 5. a failing phase B (an error other than OUT_OF_DATE / SURFACE_LOST, which the presenter handles at its next present): the present's failure path
    vkn_mtf_stats_get(&s0);
    atomic_store(&g_ap_res, (int)VK_ERROR_OUT_OF_HOST_MEMORY); ap_pres(); ap_drain();
    vkn_mtf_stats_get(&s1); CHECK_EQ(s1.present_fail - s0.present_fail, 1); CHECK_EQ(s1.apr_fail - s0.apr_fail, 1); CHECK_EQ(s1.last_fail, VK_ERROR_OUT_OF_HOST_MEMORY);
    // 6. =0: the one-call presenter, nothing of the two phases
    const int a0 = atomic_load(&g_ap_a), rc0 = atomic_load(&g_rest_calls);
    vkn_mtf_test_set_apresent(0, 0, 1);
    frame(50, 1, &fs); ap_pres(); CHECK_EQ(vkn_mtf_apresent_mode(), 0);
    CHECK_EQ(atomic_load(&g_ap_a), a0); CHECK_EQ(atomic_load(&g_rest_calls) - rc0, 1);
    CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    vkn_mtf_stats_get(&s1);
    CHECK_EQ(atomic_load(&g_ap_bad), 0); CHECK_EQ(atomic_load(&g_ap_early), 0); CHECK_EQ(atomic_load(&g_ap_on_main), 0); CHECK_EQ(s1.apr_order_miss, 0);
    CHECK_EQ(s1.apr_b, (uint64_t)atomic_load(&g_ap_b)); CHECK(s1.apr_pres[1] >= 11); CHECK(s1.apr_pres[0] >= 1);
    printf("apres: %d presents in two phases, phase B %.2f ms avg / %.2f max, hand-off %.3f ms avg; next-frame submits that waited %llu (%.1f ms), room waits %llu (%.1f ms)\n",
           atomic_load(&g_ap_a), s1.apr_b ? s1.apr_b_ns / 1e6 / s1.apr_b : 0.0, s1.apr_b_max_ns / 1e6, s1.apr_b ? s1.apr_hand_ns / 1e6 / s1.apr_b : 0.0,
           (unsigned long long)s1.apr_order_waits, s1.apr_order_ns / 1e6, (unsigned long long)s1.apr_room_waits, s1.apr_room_ns / 1e6);
    atomic_store(&g_ap_b_us, 0);
    vkn_mtf_test_set_apresent(0, 0, 0);
    pthread_mutex_lock(&mk_mu); mk_qlock_mu = NULL; pthread_mutex_unlock(&mk_mu);
    CHECK_EQ(mk_errors, e0);
    all_rest("apres");
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1;
    mk_ts_period = 52.083f;   // [ovl 27.11] timestamps on the queue (the stamps test; nothing else reads it here)
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.norder = NCTX, .nctx = NALL, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NALL, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    for (int c = 0; c < NCTX; c++) { g_rec[c] = vkn_rp_rec_new((uint32_t)c); g_col[c] = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, RT); CHECK(g_col[c] && g_col[c]->bound); }
    g_dep = mkimg(VK_FORMAT_D32_SFLOAT_S8_UINT, 64, 32, DS); g_win = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 32, RT);
    CHECK(g_dep && g_win);
    test_one();
    test_each();
    test_early_ring();
    test_gate();
    test_gpu_gate();   // [pres 27.11]
    test_suspend();    // [Р27 3.12]
    test_present();
    test_prologue();
    test_rules();
    test_ghost();
    test_fb();
    test_fbdepth();
    test_fbcache();   // [5.5f.9]
    test_depth_general();   // [ghostfix]
    test_stamps();   // [ovl 27.11]
    test_split();    // [P3]
    test_hold();     // [4.4 29.11]
    test_apres(); printf("apres: done\n");   // [apres 3.12]
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    printf("stats: begins %llu queued %llu flushes %llu submits %llu early %llu ring waits %llu gates %llu forced %llu prologues %llu presents %llu fails %llu/%llu\n",
           (unsigned long long)s.begins, (unsigned long long)s.queued, (unsigned long long)s.flushes, (unsigned long long)s.submits, (unsigned long long)s.early_flushes,
           (unsigned long long)s.ring_waits, (unsigned long long)s.gates, (unsigned long long)s.gate_forced, (unsigned long long)s.prologues, (unsigned long long)s.presents,
           (unsigned long long)s.submit_fail, (unsigned long long)s.begin_fail);
    CHECK_EQ(s.submit_fail, 0); CHECK_EQ(s.begin_fail, 0); CHECK_EQ(s.fence_timeouts, 0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    // [5.5f.1 / 5.5f.2 2.12] after the totals above (they inject failures / hung fences)
    test_fail_keeps(); printf("failkeep: done\n");
    test_stuck(); printf("stuck: done\n");
    test_ring_waiter(); printf("ringwait: done\n");
    test_present_cycle(); printf("cycle: done\n");
    test_present_minimise(); printf("minimise: done\n");   // [Р13]
    test_fake_hang(); printf("fake hang: done\n");   // [7.4]
    test_lost(); printf("lost: done\n");   // (the last: the device-lost latch stays)
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_mtf_fini();
    if (g_fails) { printf("vkn_mtf_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_mtf_test: %d checks passed\n", g_checks);
    return 0;
}
