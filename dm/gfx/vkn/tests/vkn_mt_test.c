// [ETERNAL route B] Host test of dm/gfx/vkn/vkn_mt.c (package 1.4, docs/NATIVE_PLAN_2026-11-25.md): recording from 13 contexts on 5
// threads, against the mock Vulkan of tests/vkn_mock_vk.h. Built plain, ASan + UBSan and TSan by tests/vkn_host_test.sh.
//   map       the lock-free read table: 5 readers while a writer inserts and replaces; full table refused; key 0 refused;
//   vk        13 recorder pools + 26 primary buffers on the mock device (and none without a device);
//   frames    the synthetic frame of the game: a frame thread begins the 13 contexts (array order), 5 worker threads write them in
//             jobs (each context in 3 segments on 3 different threads, one after another - the engine's job dependencies - while
//             different contexts run at once), the frame thread ends and submits the 13 in array order; a census thread reads the
//             counters all the time. Two variants: count only (mode 2: nothing recorded) and record (vkCmdDispatch into the context's
//             own ring buffer from whichever thread owns the segment). Exact totals by kind / context / tag, hand-offs, threads per
//             context; no collisions, no order errors, mock errors 0;
//   forced    a forced second writer: thread A inside a call on DEPTH_OCCLUSION, thread B enters it -> one collision, reported with both
//             threads and both call sites; B's call does not own the span; after A leaves B owns it;
//   race      two threads writing one context with no ordering at all: the owner check finds them (collisions > 0);
//   frame     order errors: a submit out of array order, a short sequence; double begin, end without begin, same ring slot twice,
//             recording calls outside begin .. end;
//   cost      (plain build) ns per counted call on one thread.
// Ends with "vkn_mt_test: N checks passed" (exit 0) or the failures and exit 1.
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
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mt.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

enum { NCTX = 13, NTHR = 5, SEGS = 3, NKIND = 6, NTAG = 4 };
enum { K_BEGIN, K_END, K_DRAW, K_DISPATCH, K_BIND, K_BARRIER };   // K_BEGIN / K_END: setup kinds
static const char *const k_ctx[NCTX] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_kind[NKIND] = {"BeginRecording", "EndRecording", "DrawElements", "DispatchCompute", "BindProgram", "Barrier"};
static const uint8_t k_flags[NKIND] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP, 0, 0, 0, 0};
static const char *const k_tag[NTAG] = {"compute A", "compute B", "draw wrapper", "draw raw"};

static int32_t tid(void) { return (int32_t)syscall(SYS_gettid); }
static uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }

// ---- collisions as reported ----
static vkn_mt_collision g_rep[64]; static int g_nrep; static pthread_mutex_t g_rep_mu = PTHREAD_MUTEX_INITIALIZER;
static void on_coll(const vkn_mt_collision *c) { pthread_mutex_lock(&g_rep_mu); if (g_nrep < 64) g_rep[g_nrep] = *c; g_nrep++; pthread_mutex_unlock(&g_rep_mu); }
static int nrep(void) { pthread_mutex_lock(&g_rep_mu); const int n = g_nrep; pthread_mutex_unlock(&g_rep_mu); return n; }

// ---- census totals (a census thread folds the deltas; the test reads the sums at the end) ----
typedef struct { uint64_t kind[NKIND], ctx[NCTX + 1], tag[NTAG * (NCTX + 1)], calls, frames, begins, ends, submits, handoffs, outside, order, dbl, nobegin, slotrep, coll; } totals;
static totals g_tot; static pthread_mutex_t g_tot_mu = PTHREAD_MUTEX_INITIALIZER;
static void fold(int log) {
    vkn_mt_snap s; vkn_mt_census(&s, log);
    pthread_mutex_lock(&g_tot_mu);
    for (int k = 0; k < NKIND; k++) g_tot.kind[k] += s.kind[k];
    for (int c = 0; c <= NCTX; c++) g_tot.ctx[c] += s.ctx[c];
    for (int j = 0; j < NTAG * (NCTX + 1); j++) g_tot.tag[j] += s.tag[j];
    g_tot.calls += s.calls; g_tot.frames += s.frames; g_tot.begins += s.begins; g_tot.ends += s.ends; g_tot.submits += s.submits; g_tot.handoffs += s.handoffs;
    g_tot.outside += s.outside; g_tot.order += s.order_errors; g_tot.dbl += s.double_begins; g_tot.nobegin += s.end_without_begin; g_tot.slotrep += s.slot_repeats;
    g_tot.coll += s.collisions;
    pthread_mutex_unlock(&g_tot_mu);
}
static totals take(void) { fold(0); pthread_mutex_lock(&g_tot_mu); totals t = g_tot; memset(&g_tot, 0, sizeof g_tot); pthread_mutex_unlock(&g_tot_mu); return t; }
static _Atomic int g_census_stop;
static void *census_thread(void *a) { (void)a; while (!atomic_load(&g_census_stop)) { fold(0); usleep(500); } return NULL; }

// ================================================================================================================ map
static vkn_mt_map *g_m;
static _Atomic int g_map_stop; static _Atomic uint64_t g_map_bad;
static void *map_reader(void *a) {
    (void)a; uint64_t loops = 0;
    while (!atomic_load(&g_map_stop) || loops < 1000) {
        for (uint64_t k = 1; k <= 26; k++) { uint32_t v; if (!vkn_mt_map_get(g_m, 0x1000 + k * 0x130, &v) || (v != k && v != k + 1000)) atomic_fetch_add(&g_map_bad, 1); }
        for (uint64_t k = 27; k <= 60; k++) { uint32_t v; if (vkn_mt_map_get(g_m, 0x1000 + k * 0x130, &v) && v != k) atomic_fetch_add(&g_map_bad, 1); }
        loops++;
    }
    return NULL;
}
static void test_map(void) {
    g_m = vkn_mt_map_new(64);
    CHECK(g_m != NULL);
    for (uint64_t k = 1; k <= 26; k++) CHECK_EQ(vkn_mt_map_put(g_m, 0x1000 + k * 0x130, (uint32_t)k), 0);
    CHECK_EQ(vkn_mt_map_put(g_m, 0, 1), -1);
    pthread_t r[NTHR]; for (int i = 0; i < NTHR; i++) pthread_create(&r[i], NULL, map_reader, NULL);
    for (uint64_t k = 27; k <= 40; k++) CHECK_EQ(vkn_mt_map_put(g_m, 0x1000 + k * 0x130, (uint32_t)k), 0);   // inserts while read
    for (uint64_t k = 1; k <= 26; k++) CHECK_EQ(vkn_mt_map_put(g_m, 0x1000 + k * 0x130, (uint32_t)(k + 1000)), 0);   // replaces while read
    atomic_store(&g_map_stop, 1);
    for (int i = 0; i < NTHR; i++) pthread_join(r[i], NULL);
    CHECK_EQ(atomic_load(&g_map_bad), 0);
    CHECK_EQ(vkn_mt_map_count(g_m), 40);
    uint32_t v = 0; CHECK(vkn_mt_map_get(g_m, 0x1000 + 5 * 0x130, &v) && v == 1005); CHECK(!vkn_mt_map_get(g_m, 0x7777, &v));
    int full = 0; for (uint64_t k = 41; k <= 64; k++) full += vkn_mt_map_put(g_m, 0x1000 + k * 0x130, (uint32_t)k) != 0;
    CHECK_EQ(vkn_mt_map_count(g_m), 48); CHECK_EQ(full, 16);   // 64 slots, a quarter kept empty
}

// ================================================================================================================ frames
static pthread_barrier_t g_go, g_done;
static int g_frames, g_record, g_calls_per_seg = 40;
static _Atomic int g_seg_done[NCTX];   // segments of the context finished this frame (the job dependency: segment j waits for j)
static _Atomic int g_quit;
static int g_wtid[NTHR];
static void seg_calls(vkn_mt_thr *t, int c, int f, int seg) {
    for (int n = 0; n < g_calls_per_seg; n++) {
        const int k = K_DRAW + (n + seg) % 4;
        const uint32_t tok = vkn_mt_enter(t, (uint32_t)c, (uint32_t)k, 0x1000 + (uint64_t)n);
        vkn_mt_count(t, (uint32_t)k, (uint32_t)c);
        if (k == K_DISPATCH) vkn_mt_tag(t, (uint32_t)((c + seg) & 1), (uint32_t)c);
        if (k == K_DRAW) vkn_mt_tag(t, 2, (uint32_t)c);
        if (g_record && k == K_DISPATCH) vkCmdDispatch(vkn_mt_vk_cb((uint32_t)c), 1, 1, 1);
        vkn_mt_leave(tok);
    }
    (void)f;
}
static void *worker(void *a) {
    const int w = (int)(intptr_t)a;
    g_wtid[w] = tid();
    vkn_mt_thr *t = vkn_mt_self();
    for (int f = 0;; f++) {
        pthread_barrier_wait(&g_go);
        if (atomic_load(&g_quit)) break;
        // this thread's segments: (context c, segment s) with (c + s + f) % NTHR == w; s waits until s segments of c are done
        int left = 0; for (int c = 0; c < NCTX; c++) for (int s = 0; s < SEGS; s++) left += (c + s + f) % NTHR == w;
        while (left) {
            for (int c = 0; c < NCTX; c++) for (int s = 0; s < SEGS; s++) {
                if ((c + s + f) % NTHR != w || atomic_load_explicit(&g_seg_done[c], memory_order_acquire) != s) continue;
                seg_calls(t, c, f, s);
                atomic_store_explicit(&g_seg_done[c], s + 1, memory_order_release);
                left--;
            }
        }
        pthread_barrier_wait(&g_done);
    }
    return NULL;
}
static void run_frames(int nframes, int record) {
    g_frames = nframes; g_record = record;
    pthread_barrier_init(&g_go, NULL, NTHR + 1); pthread_barrier_init(&g_done, NULL, NTHR + 1);
    atomic_store(&g_quit, 0);
    pthread_t w[NTHR]; for (int i = 0; i < NTHR; i++) pthread_create(&w[i], NULL, worker, (void *)(intptr_t)i);
    vkn_mt_thr *t = vkn_mt_self();
    for (int f = 0; f < nframes; f++) {
        for (int c = 0; c < NCTX; c++) {   // frame start (0x33015e0): all 13 in array order
            atomic_store(&g_seg_done[c], 0);
            vkn_mt_begin((uint32_t)c, (uint32_t)(f & 1));
            vkn_mt_count(t, K_BEGIN, (uint32_t)c);
            if (record) CHECK_EQ(vkn_mt_vk_begin((uint32_t)c), 0);
        }
        pthread_barrier_wait(&g_go);
        pthread_barrier_wait(&g_done);
        for (int c = 0; c < NCTX; c++) {   // frame end (job 0x3297924): end + submit, array order
            vkn_mt_count(t, K_END, (uint32_t)c);
            vkn_mt_end((uint32_t)c);
            if (record) CHECK_EQ(vkn_mt_vk_end((uint32_t)c), 0);
            vkn_mt_submit((uint32_t)c);
        }
    }
    atomic_store(&g_quit, 1); pthread_barrier_wait(&g_go);
    for (int i = 0; i < NTHR; i++) pthread_join(w[i], NULL);
    pthread_barrier_destroy(&g_go); pthread_barrier_destroy(&g_done);
}
static void check_frames(const totals *x, int nframes) {
    const uint64_t per_ctx = (uint64_t)SEGS * g_calls_per_seg;
    CHECK_EQ(x->frames, nframes); CHECK_EQ(x->begins, nframes * NCTX); CHECK_EQ(x->ends, nframes * NCTX); CHECK_EQ(x->submits, nframes * NCTX);
    CHECK_EQ(x->calls, (uint64_t)nframes * NCTX * (per_ctx + 2));
    for (int c = 0; c < NCTX; c++) CHECK_EQ(x->ctx[c], (uint64_t)nframes * (per_ctx + 2));
    CHECK_EQ(x->ctx[NCTX], 0);
    CHECK_EQ(x->kind[K_BEGIN], nframes * NCTX); CHECK_EQ(x->kind[K_END], nframes * NCTX);
    // the 4 recording kinds rotate per call (n + seg) % 4: each gets a quarter of a segment's 40 calls
    for (int k = K_DRAW; k <= K_BARRIER; k++) CHECK_EQ(x->kind[k], (uint64_t)nframes * NCTX * per_ctx / 4);
    uint64_t tagged = 0; for (int j = 0; j < NTAG * (NCTX + 1); j++) tagged += x->tag[j];
    CHECK_EQ(tagged, (uint64_t)nframes * NCTX * per_ctx / 2);   // dispatches + wrapper draws
    for (int c = 0; c < NCTX; c++) CHECK_EQ(x->tag[2 * (NCTX + 1) + c], (uint64_t)nframes * per_ctx / 4);
    // every segment starts on a thread other than the context's last writer (segments s, s+1 on neighbouring threads; the first segment of
    // the next frame on the thread after the last one's): one hand-off per segment
    CHECK_EQ(x->handoffs, (uint64_t)nframes * NCTX * SEGS);
    CHECK_EQ(x->outside, 0); CHECK_EQ(x->order, 0); CHECK_EQ(x->dbl, 0); CHECK_EQ(x->nobegin, 0); CHECK_EQ(x->slotrep, 0); CHECK_EQ(x->coll, 0);
}
static void test_frames(void) {
    pthread_t cs; atomic_store(&g_census_stop, 0); pthread_create(&cs, NULL, census_thread, NULL);
    const int nrep0 = nrep();
    run_frames(150, 0);   // mode 2: count only
    atomic_store(&g_census_stop, 1); pthread_join(cs, NULL);
    totals x = take(); check_frames(&x, 150);
    CHECK_EQ(nrep(), nrep0);
    // record: the contexts' own buffers, written by whichever thread owns the segment
    CHECK_EQ(vkn_mt_vk_init(), 0); CHECK(vkn_mt_vk_ready());
    CHECK_EQ(mk_live(MK_POOL), NCTX); CHECK_EQ(mk_live(MK_CB), NCTX * VKN_MT_RING);
    VkCommandBuffer seen[NCTX][VKN_MT_RING];
    for (int c = 0; c < NCTX; c++) for (int s = 0; s < VKN_MT_RING; s++) { vkn_mt_begin((uint32_t)c, (uint32_t)s); seen[c][s] = vkn_mt_vk_cb((uint32_t)c); vkn_mt_end((uint32_t)c); }
    for (int c = 0; c < NCTX; c++) { CHECK(seen[c][0] && seen[c][1] && seen[c][0] != seen[c][1]); if (c) CHECK(seen[c][0] != seen[c - 1][0]); }
    // (the 26 begins above: an odd start for the ring and the frame count; take() drops them)
    for (int c = 0; c < NCTX; c++) vkn_mt_submit((uint32_t)c);
    x = take();
    const uint64_t ev0 = mk_seq;
    pthread_t cs2; atomic_store(&g_census_stop, 0); pthread_create(&cs2, NULL, census_thread, NULL);
    run_frames(12, 1);
    atomic_store(&g_census_stop, 1); pthread_join(cs2, NULL);
    x = take(); check_frames(&x, 12);
    // the mock's log: per frame and context one begin, 30 dispatches (a quarter of 3 x 40), one end, all in the context's slot buffer
    uint64_t begins = 0, ends = 0, disp = 0;
    for (uint64_t q = ev0; q < mk_seq; q++) { const mk_ev *e = mk_ev_at(q); if (!e) continue; begins += e->op == MK_E_BEGIN_CB; ends += e->op == MK_E_END_CB; disp += e->op == MK_E_DISPATCH; }
    CHECK_EQ(begins, 12 * NCTX); CHECK_EQ(ends, 12 * NCTX); CHECK_EQ(disp, 12 * NCTX * SEGS * g_calls_per_seg / 4);
    CHECK_EQ(mk_errors, 0);
}

// ================================================================================================================ forced second writer
static _Atomic int g_f_stage; static int32_t g_tid_a, g_tid_b; static uint32_t g_tok_b, g_tok_b2;
static void *writer_a(void *a) {
    (void)a; g_tid_a = tid(); vkn_mt_thr *t = vkn_mt_self();
    const uint32_t tok = vkn_mt_enter(t, 5, K_DRAW, 0xaaaa);   // inside a call on DEPTH_OCCLUSION ...
    CHECK(tok != 0);
    atomic_store(&g_f_stage, 1);
    while (atomic_load(&g_f_stage) != 2) usleep(100);           // ... while B comes in
    vkn_mt_leave(tok);
    atomic_store(&g_f_stage, 3);
    return NULL;
}
static void *writer_b(void *a) {
    (void)a; g_tid_b = tid(); vkn_mt_thr *t = vkn_mt_self();
    while (atomic_load(&g_f_stage) != 1) usleep(100);
    g_tok_b = vkn_mt_enter(t, 5, K_BIND, 0xbbbb);
    vkn_mt_leave(g_tok_b);
    atomic_store(&g_f_stage, 2);
    while (atomic_load(&g_f_stage) != 3) usleep(100);
    g_tok_b2 = vkn_mt_enter(t, 5, K_BIND, 0xbbbc);   // A is out: B owns the context now
    vkn_mt_leave(g_tok_b2);
    return NULL;
}
static void test_forced(void) {
    const int n0 = nrep(); take();
    pthread_t a, b; pthread_create(&a, NULL, writer_a, NULL); pthread_create(&b, NULL, writer_b, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
    CHECK_EQ(nrep(), n0 + 1);
    CHECK_EQ(g_tok_b, 0); CHECK(g_tok_b2 != 0);
    pthread_mutex_lock(&g_rep_mu); const vkn_mt_collision r = g_rep[n0]; pthread_mutex_unlock(&g_rep_mu);
    CHECK_EQ(r.ctx, 5); CHECK_EQ(r.kind_in, K_DRAW); CHECK_EQ(r.kind_new, K_BIND); CHECK_EQ(r.tid_in, g_tid_a); CHECK_EQ(r.tid_new, g_tid_b);
    CHECK_EQ(r.where_in, 0xaaaa); CHECK_EQ(r.where_new, 0xbbbb);
    totals x = take(); CHECK_EQ(x.coll, 1);
}

// ================================================================================================================ unordered writers
static _Atomic int g_r_go;
static void *racer(void *a) {
    vkn_mt_thr *t = vkn_mt_self();
    while (!atomic_load(&g_r_go)) {}
    for (int n = 0; n < 20000; n++) { const uint32_t tok = vkn_mt_enter(t, 7, K_DRAW, (uint64_t)(intptr_t)a); vkn_mt_count(t, K_DRAW, 7); for (volatile int s = 0; s < 20; s++) {} vkn_mt_leave(tok); }
    return NULL;
}
static void test_race(void) {
    const int n0 = nrep(); take();
    vkn_mt_begin(7, ~0u);
    pthread_t a, b; pthread_create(&a, NULL, racer, (void *)1); pthread_create(&b, NULL, racer, (void *)2);
    atomic_store(&g_r_go, 1);
    pthread_join(a, NULL); pthread_join(b, NULL);
    vkn_mt_end(7);
    totals x = take();
    printf("race: %llu collisions, %llu hand-offs in 2 x 20000 unordered calls on one context\n", (unsigned long long)x.coll, (unsigned long long)x.handoffs);
    CHECK(x.coll > 0); CHECK_EQ(nrep(), n0 + (int)x.coll);
    CHECK_EQ(x.ctx[7], 40000);
}

// ================================================================================================================ frame bookkeeping errors
static void test_frame_errors(void) {
    take();
    vkn_mt_thr *t = vkn_mt_self();
    vkn_mt_submit(0); vkn_mt_submit(1); vkn_mt_submit(3);   // 2 skipped
    for (int c = 4; c < NCTX; c++) vkn_mt_submit((uint32_t)c);
    vkn_mt_submit(0); vkn_mt_submit(1); vkn_mt_submit(0);   // a sequence of 2
    for (int c = 1; c < NCTX; c++) vkn_mt_submit((uint32_t)c);
    const uint32_t s = vkn_mt_slot(2);
    vkn_mt_begin(2, s);                                  // same slot as last time
    vkn_mt_begin(2, ~0u);                                // while recording (and the next slot)
    CHECK_EQ(vkn_mt_slot(2), (s + 1) % VKN_MT_RING);
    vkn_mt_end(2); vkn_mt_end(2);                        // the second without a begin
    vkn_mt_count(t, K_DRAW, 2);                          // a recording call outside begin .. end
    vkn_mt_count(t, K_BEGIN, 2);                         // a setup call outside: fine
    vkn_mt_count(t, K_DRAW, NCTX + 5);                   // not a context
    totals x = take();
    CHECK_EQ(x.order, 2); CHECK_EQ(x.slotrep, 1); CHECK_EQ(x.dbl, 1); CHECK_EQ(x.nobegin, 1); CHECK_EQ(x.outside, 1); CHECK_EQ(x.ctx[NCTX], 1);
    CHECK_EQ(vkn_mt_enter(t, NCTX, K_DRAW, 0), 0);      // no span on "not a context"
    // the census lines once (eyes only: the port's test checks its own lines)
    vkn_mt_count(t, K_DRAW, 4); fold(1); take();
}

// ================================================================================================================ cost
static void test_cost(void) {
    vkn_mt_thr *t = vkn_mt_self();
    vkn_mt_begin(9, ~0u);
    const int n = 4000000; const uint64_t t0 = now_ns();
    for (int i = 0; i < n; i++) vkn_mt_count(t, K_BIND, 9);
    const uint64_t t1 = now_ns();
    for (int i = 0; i < n; i++) { const uint32_t tok = vkn_mt_enter(t, 9, K_BIND, 1); vkn_mt_count(t, K_BIND, 9); vkn_mt_leave(tok); }
    const uint64_t t2 = now_ns();
    vkn_mt_end(9);
    printf("cost: vkn_mt_count %.1f ns/call; with the owner-check span %.1f ns/call (one thread, this host)\n", (double)(t1 - t0) / n, (double)(t2 - t1) / n);
    take();
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_ALONGSIDE);
    test_map();
    // no device: no pools, a clean -1
    mk_dev_on = 0;
    const vkn_mt_cfg cfg = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = NKIND, .kind_name = k_kind, .kind_flags = k_flags, .ntag = NTAG, .tag_name = k_tag,
                            .check = 1, .report = on_coll};
    vkn_mt_cfg bad = cfg; bad.nctx = 40; CHECK_EQ(vkn_mt_init(&bad), -1); CHECK(!vkn_mt_on());
    CHECK_EQ(vkn_mt_init(&cfg), 0); CHECK(vkn_mt_on()); CHECK_EQ(vkn_mt_nctx(), NCTX); CHECK_EQ(vkn_mt_check(), 1);
    CHECK_EQ(vkn_mt_vk_init(), -1); CHECK(!vkn_mt_vk_ready()); CHECK(vkn_mt_vk_cb(0) == VK_NULL_HANDLE); CHECK_EQ(mk_live(MK_POOL), 0);
    mk_dev_on = 1;
    test_frames();
    test_forced();
    test_race();
    test_frame_errors();
#ifndef VKN_MT_NO_COST
    test_cost();
#endif
    vkn_mt_vk_fini(); CHECK_EQ(mk_live(MK_POOL), 0); CHECK(!vkn_mt_vk_ready());
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("vkn_mt_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_mt_test: %d checks passed\n", g_checks);
    return 0;
}
