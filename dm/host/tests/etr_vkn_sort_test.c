// [ETERNAL route B] Host test of packages 3.6 / 3.8, the list side (dm/host/hle_etr_vkn_sort.c): the class of a draw from its pipeline word
// (vkn_pso_decode), the replay order (by pipeline, stable) and its checks, "equal but the index range", taking / replaying lists through a
// journalling emitter (the draw path's etr_vkn_draw_emit is stubbed here: the draw test runs the real one under the mock's depth model),
// the cuts (another class, another command buffer, a full list), the flush hook, mode 2 (base order replayed, the sort checked), the
// census counters; two recording threads and a census thread at once (TSan). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_sort.h"
#include "../../gfx/vkn/vkn_pso.h"
#include "../../gfx/vkn/vkn.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the neighbours
int etr_vkn_mode(void) { return VKN_NATIVE; }
int vkn_mprof_level(void) { return 0; }
static void (*g_hook)(uint32_t);
void vkn_rp_set_flush_hook(void (*fn)(uint32_t ctx)) { g_hook = fn; }
uint64_t etr_vkn_frame_presents(void) { return 0; }
enum { JMAX = 4096 };
typedef struct { int ctx; VkCommandBuffer cb; VkPipeline pipe; uint32_t seq, count; uint64_t ibo; int first, fidx; } jent;
static __thread jent t_j[JMAX]; static __thread int t_nj, t_ends;
static __thread VkPipeline t_bound;
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) {
    if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, cb, p->pipe, p->seq, p->count, p->ibo, first, first_index};
    const int b = p->pipe != t_bound; t_bound = p->pipe;
    return b;
}
void etr_vkn_draw_emit_end(int ctx) { (void)ctx; t_ends++; }

static etr_vkn_pkt pk(uintptr_t pipe, uint64_t ibo, uint32_t count, int cls) {
    etr_vkn_pkt p; memset(&p, 0, sizeof p);
    p.pipe = (VkPipeline)pipe; p.pl = (VkPipelineLayout)(uintptr_t)0x100; p.set = (VkDescriptorSet)(uintptr_t)0x200; p.si = 2; p.ndyn = 2; p.dyn[0] = 16; p.dyn[1] = 32;
    p.nvb = 1; p.vb[0] = (VkBuffer)(uintptr_t)0x300; p.vbo[0] = 64; p.ib = (VkBuffer)(uintptr_t)0x400; p.ibo = ibo; p.itype = VK_INDEX_TYPE_UINT16; p.count = count; p.cls = (uint8_t)cls;
    return p;
}
static void test_class(void) {
    // word bits (vkn_pso_decode): 6 depth write OFF, 13-14 compare (0 LEQUAL, 1 GEQUAL, 2 ALWAYS, 3 EQUAL), 51 depth test OFF, 36-47 stencil,
    // 7-10 colour write OFF, 0-5 / 18-19 blending
    const uint64_t leq = 0, geq = 1ull << 13, alw = 2ull << 13, eq = 3ull << 13, nowr = 1ull << 6, notest = 1ull << 51, sten = 1ull << 36, blend = 1, nocol = 0xfull << 7;
    CHECK_EQ(etr_vkn_sort_class(leq, 0, 0, 0, 1), ETR_SORT_C_MIN);
    CHECK_EQ(etr_vkn_sort_class(geq, 0, 0, 0, 1), ETR_SORT_C_MAX);
    CHECK_EQ(etr_vkn_sort_class(alw, 0, 0, 0, 1), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(geq | nowr, 0, 0, 0, 1), ETR_SORT_C_KEEP);    // a test without a write: order matters for nothing, but it is
    CHECK_EQ(etr_vkn_sort_class(geq | notest, 0, 0, 0, 1), ETR_SORT_C_KEEP);  //  not a depth draw of the pre-pass kind: kept
    CHECK_EQ(etr_vkn_sort_class(geq | sten, 0, 0, 0, 1), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(geq, 0, 0, 1, 1), ETR_SORT_C_KEEP);           // fragment-stage storage
    CHECK_EQ(etr_vkn_sort_class(geq, 0, 1, 0, 1), ETR_SORT_C_KEEP);           // the "в" writer: exact except ties -> mode 3 only
    CHECK_EQ(etr_vkn_sort_class(geq, 0, 1, 0, 3), ETR_SORT_C_MAX);
    CHECK_EQ(etr_vkn_sort_class(geq, 1, 0, 0, 1), ETR_SORT_C_KEEP);           // colour written
    CHECK_EQ(etr_vkn_sort_class(geq | nocol, 1, 0, 0, 1), ETR_SORT_C_MAX);    // a colour target with every channel masked: depth only
    CHECK_EQ(etr_vkn_sort_class(geq, 1, 0, 0, 3), ETR_SORT_C_MAX);
    CHECK_EQ(etr_vkn_sort_class(geq | blend, 1, 0, 0, 3), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(eq | nowr, 1, 0, 0, 1), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(eq | nowr, 1, 0, 0, 3), ETR_SORT_C_EQUAL);    // shading over the pre-pass depth (mode 3)
    CHECK_EQ(etr_vkn_sort_class(eq | nowr | blend, 1, 0, 0, 3), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(eq | nowr, 1, 1, 0, 3), ETR_SORT_C_KEEP);
    // [5.16 30.11] the phone's OPAQUE words (rtdump f36-r8 / f37e-r28): EQUAL, no depth write, stencil ALWAYS + REPLACE on depth pass (bit 46:
    // szpass 3), KEEP on the fails - EQUAL at mode 3 (it was KEEP: PRE2 held nothing on the phone); a write on depth fail / stencil fail, or a
    // stencil fail op under a compare that is not ALWAYS, stays KEEP; the min / max classes keep refusing any stencil test
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull, 5, 0, 0, 3), ETR_SORT_C_EQUAL);
    CHECK_EQ(etr_vkn_sort_class(0x0000400000006040ull, 5, 0, 0, 3), ETR_SORT_C_EQUAL);
    CHECK_EQ(etr_vkn_sort_class(0x0004000000006040ull, 5, 0, 0, 3), ETR_SORT_C_EQUAL);   // (no stencil: as before)
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull, 5, 0, 0, 1), ETR_SORT_C_KEEP);    // (mode 1: no EQUAL class)
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull, 5, 1, 0, 3), ETR_SORT_C_KEEP);    // ("в" writer)
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull, 5, 0, 1, 3), ETR_SORT_C_KEEP);    // (fragment-stage storage)
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull | 2ull << 42, 5, 0, 0, 3), ETR_SORT_C_KEEP);   // REPLACE on depth fail
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull | 2ull << 39, 5, 0, 0, 3), ETR_SORT_C_EQUAL);  // REPLACE on stencil fail, compare ALWAYS: never fails
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull | 2ull << 39 | 5ull << 36, 5, 0, 0, 3), ETR_SORT_C_KEEP);   // ... under EQUAL: it fails somewhere
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull | 5ull << 36, 5, 0, 0, 3), ETR_SORT_C_EQUAL);  // compare EQUAL, fail ops KEEP (reads only what ties wrote)
    CHECK_EQ(etr_vkn_sort_class(geq | sten, 0, 0, 0, 3), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(0x0004400000006040ull | 1, 5, 0, 0, 3), ETR_SORT_C_KEEP);    // (blending)
    CHECK_EQ(etr_vkn_sort_class(geq, 0, 0, 0, 0), ETR_SORT_C_KEEP);
    CHECK_EQ(etr_vkn_sort_class(vkn_pso_key_word(geq, 0, 1), 0, 0, 0, 1), ETR_SORT_C_MAX);   // (the normalised key word: no colour target)
    CHECK_EQ(etr_vkn_sort_class(vkn_pso_key_word(geq, 0, 0), 0, 0, 0, 1), ETR_SORT_C_KEEP);  // (no depth aspect: depth off)
}
static void test_order(void) {
    enum { N = 300 };
    static etr_vkn_pkt p[N]; static uint32_t o[N];
    uint64_t x = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < N; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; p[i] = pk(0x1000 + 0x10 * (x % 7), 2 * (x >> 8 & 63), 3, ETR_SORT_C_MAX); p[i].seq = (uint32_t)i; }
    etr_vkn_sort_order(p, N, 1, o);
    {   // by pipeline in the order of their first packets, stable
        int first[7]; for (int k = 0; k < 7; k++) first[k] = N;
        for (int i = N - 1; i >= 0; i--) first[((uintptr_t)p[i].pipe - 0x1000) / 0x10] = i;
        int ok = 1;
        for (int i = 1; i < N; i++) {
            const etr_vkn_pkt *a = &p[o[i - 1]], *b = &p[o[i]];
            const int fa = first[((uintptr_t)a->pipe - 0x1000) / 0x10], fb = first[((uintptr_t)b->pipe - 0x1000) / 0x10];
            if (a->pipe == b->pipe ? a->seq > b->seq : fa > fb) ok = 0;
        }
        CHECK(ok);
        int grouped = 1, seen[7] = {0}; for (int i = 0; i < N; i++) { const int k = (int)(((uintptr_t)p[o[i]].pipe - 0x1000) / 0x10); if (seen[k] && p[o[i - 1]].pipe != p[o[i]].pipe) grouped = 0; seen[k] = 1; }
        CHECK(grouped);   // (each pipeline's packets in one run)
    }
    CHECK_EQ(etr_vkn_sort_check(p, N, o), 0);
    etr_vkn_sort_order(p, N, 2, o); int id = 1; for (int i = 0; i < N; i++) id &= o[i] == (uint32_t)i; CHECK(id);   // mode 2: arrival
    etr_vkn_sort_order(p, N, 1, o); const uint32_t keep = o[5]; o[5] = o[6]; CHECK_EQ(etr_vkn_sort_check(p, N, o), 1); o[5] = keep;
    p[o[3]].cls = ETR_SORT_C_MIN; CHECK_EQ(etr_vkn_sort_check(p, N, o), 2);
    for (int i = 0; i < N; i++) p[i].cls = ETR_SORT_C_KEEP;
    etr_vkn_sort_order(p, N, 1, o); CHECK_EQ(etr_vkn_sort_check(p, N, o), 3);
    // equal but the index range
    etr_vkn_pkt a = pk(0x10, 0, 3, 1), b = pk(0x10, 64, 9, 1);
    CHECK(etr_vkn_sort_same_but_range(&a, &b));
    b.dyn[1] = 48; CHECK(!etr_vkn_sort_same_but_range(&a, &b)); b.dyn[1] = 32;
    b.vbo[0] = 0; CHECK(!etr_vkn_sort_same_but_range(&a, &b)); b.vbo[0] = 64;
    b.dv.vp.width = 5; CHECK(!etr_vkn_sort_same_but_range(&a, &b)); b.dv.vp.width = 0;
    b.indirect = 1; CHECK(!etr_vkn_sort_same_but_range(&a, &b)); b.indirect = 0;
    b.ib = (VkBuffer)(uintptr_t)0x401; CHECK(!etr_vkn_sort_same_but_range(&a, &b));
}
static void test_lists(void) {
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xc0, cb2 = (VkCommandBuffer)(uintptr_t)0xc1;
    etr_vkn_sort_test_reset(1, 1, 1);
    CHECK(g_hook != NULL);
    t_nj = 0; t_ends = 0; t_bound = VK_NULL_HANDLE;
    // pipelines 3, 1, 2, 1, 3, 1 with index offsets: the replay 3, 3, 1, 1, 1, 2 (the order of first appearance, stable), firstIndex = offset / 2
    const uintptr_t pp[6] = {0x30, 0x10, 0x20, 0x10, 0x30, 0x10};
    for (int i = 0; i < 6; i++) { etr_vkn_pkt q = pk(pp[i], 2 * (uint64_t)i, 3 + (uint32_t)i, ETR_SORT_C_MAX); CHECK_EQ(etr_vkn_sort_take(5, cb, &q), 1); }
    CHECK_EQ(etr_vkn_sort_held(5), 6); CHECK_EQ(t_nj, 0);
    etr_vkn_pkt keep = pk(0x10, 0, 3, ETR_SORT_C_KEEP); CHECK_EQ(etr_vkn_sort_take(5, cb, &keep), 0);   // KEEP: never taken
    g_hook(5);   // the pass ends
    CHECK_EQ(etr_vkn_sort_held(5), 0); CHECK_EQ(t_nj, 6); CHECK_EQ(t_ends, 1);
    static const uint32_t want_seq[6] = {0, 4, 1, 3, 5, 2};
    int ok = 1; for (int i = 0; i < 6; i++) ok &= t_j[i].seq == want_seq[i] && t_j[i].fidx == 1 && t_j[i].first == (i == 0) && t_j[i].cb == cb && t_j[i].ctx == 5;
    CHECK(ok);
    CHECK_EQ(etr_vkn_sort_stat("binds_base"), 6); CHECK_EQ(etr_vkn_sort_stat("binds_sorted"), 3); CHECK_EQ(etr_vkn_sort_stat("moved"), 4);
    CHECK_EQ(etr_vkn_sort_stat("ib_base"), 6); CHECK_EQ(etr_vkn_sort_stat("firstidx"), 6); CHECK_EQ(etr_vkn_sort_stat("check_bad"), 0);
    // equal but the range: after the sort (3,3) and (1,1,1) are runs of equal state
    CHECK_EQ(etr_vkn_sort_stat("runs"), 2); CHECK_EQ(etr_vkn_sort_stat("run_draws"), 5);
    // a class change cuts the list; another command buffer drops a list that never ended (counted)
    t_nj = 0;
    etr_vkn_pkt a = pk(0x10, 0, 3, ETR_SORT_C_MAX), b = pk(0x10, 2, 3, ETR_SORT_C_MIN);
    etr_vkn_sort_take(5, cb, &a); etr_vkn_sort_take(5, cb, &b);
    CHECK_EQ(t_nj, 1); CHECK_EQ(etr_vkn_sort_stat("class_flush"), 1); CHECK_EQ(etr_vkn_sort_held(5), 1);
    etr_vkn_sort_take(5, cb2, &b);
    CHECK_EQ(etr_vkn_sort_stat("cb_flush"), 1); CHECK_EQ(etr_vkn_sort_held(5), 1); CHECK_EQ(t_nj, 1);
    etr_vkn_sort_flush(5); CHECK_EQ(t_nj, 2); CHECK(t_j[1].cb == cb2);
    etr_vkn_sort_flush(5); CHECK_EQ(t_nj, 2);   // (nothing held: nothing)
    // an odd index offset keeps its offset (firstIndex impossible); indirect draws keep theirs
    t_nj = 0; etr_vkn_pkt c = pk(0x10, 3, 3, ETR_SORT_C_MAX), d = pk(0x10, 4, 3, ETR_SORT_C_MAX); d.indirect = 1;
    etr_vkn_sort_take(6, cb, &c); etr_vkn_sort_take(6, cb, &d); etr_vkn_sort_flush(6);
    CHECK(t_nj == 2 && t_j[0].fidx == 0 && t_j[1].fidx == 0); CHECK_EQ(etr_vkn_sort_stat("offset_kept"), 2);
    // a long list: grows past its first capacity
    t_nj = 0; for (int i = 0; i < 3000; i++) { etr_vkn_pkt q = pk(0x10 + 0x10 * (uintptr_t)(i % 3), 2 * (uint64_t)(i % 50), 3, ETR_SORT_C_MIN); etr_vkn_sort_take(7, cb, &q); }
    CHECK_EQ(etr_vkn_sort_held(7), 3000); etr_vkn_sort_flush(7); CHECK_EQ(t_nj, 3000); CHECK_EQ(etr_vkn_sort_stat("maxlist"), 3000);
    { int sorted = 1; for (int i = 1; i < 3000; i++) if ((uintptr_t)t_j[i - 1].pipe > (uintptr_t)t_j[i].pipe) sorted = 0; CHECK(sorted); }
    // the worst interleaving at the list's size: 16384 packets over 64 pipelines, each after another (an insertion sort would take seconds)
    {
        enum { M = 16384 }; static etr_vkn_pkt q[M]; static uint32_t oo[M];
        for (int i = 0; i < M; i++) { q[i] = pk(0x100 + 0x10 * (uintptr_t)(i % 64), 0, 3, ETR_SORT_C_MIN); q[i].seq = (uint32_t)i; }
        etr_vkn_sort_order(q, M, 1, oo);
        int ok = etr_vkn_sort_check(q, M, oo) == 0; for (int i = 1; i < M; i++) if (q[oo[i - 1]].pipe == q[oo[i]].pipe ? oo[i - 1] > oo[i] : (uintptr_t)q[oo[i - 1]].pipe > (uintptr_t)q[oo[i]].pipe) ok = 0;
        CHECK(ok); CHECK(oo[0] == 0 && oo[1] == 64 && oo[M / 64] == 1);
    }
    // mode 2: the base order replayed, the sort built and checked; PREMERGE=2: offsets bound as they are
    etr_vkn_sort_test_reset(2, 2, 0); t_nj = 0;
    for (int i = 0; i < 6; i++) { etr_vkn_pkt q = pk(pp[i], 2 * (uint64_t)i, 3, ETR_SORT_C_MAX); etr_vkn_sort_take(5, cb, &q); }
    etr_vkn_sort_flush(5);
    { int id = 1; for (int i = 0; i < 6; i++) id &= t_j[i].seq == (uint32_t)i && t_j[i].fidx == 0; CHECK(id); }
    CHECK_EQ(etr_vkn_sort_stat("checks"), 1); CHECK_EQ(etr_vkn_sort_stat("check_bad"), 0); CHECK_EQ(etr_vkn_sort_stat("moved"), 4);
    // mode 0: nothing taken
    etr_vkn_sort_test_reset(0, 1, 0); { etr_vkn_pkt q = pk(0x10, 0, 3, ETR_SORT_C_MAX); CHECK_EQ(etr_vkn_sort_take(5, cb, &q), 0); }
    etr_vkn_sort_census();
}
static void test_census(void) {
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xd0;
    etr_vkn_sort_test_reset(1, 1, 1);
    etr_vkn_pkt a = pk(0x10, 0, 30, ETR_SORT_C_MAX), b = pk(0x10, 64, 300, ETR_SORT_C_MAX), c = pk(0x20, 64, 3000, ETR_SORT_C_KEEP), d = pk(0x20, 64, 3000, ETR_SORT_C_KEEP);
    a.kind = ETR_SORT_K_WRITER; c.kind = ETR_SORT_K_OWNFS; d.indirect = 1; d.dyn[0] = 99;
    etr_vkn_sort_note(5, cb, &a, 1); etr_vkn_sort_note(5, cb, &b, 1); etr_vkn_sort_note(5, cb, &c, 0); etr_vkn_sort_note(5, cb, &d, 0);
    etr_vkn_sort_cen(5, "close");
    CHECK_EQ(etr_vkn_sort_cen(5, "draws"), 4); CHECK_EQ(etr_vkn_sort_cen(5, "indices"), 3330); CHECK_EQ(etr_vkn_sort_cen(5, "indirect"), 1);
    CHECK_EQ(etr_vkn_sort_cen(5, "writer"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "ownfs"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "plain"), 2);
    CHECK_EQ(etr_vkn_sort_cen(5, "h0"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "h2"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "h3"), 1);
    CHECK_EQ(etr_vkn_sort_cen(5, "ch_pipe"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "ch_ibo"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "ch_dyn"), 1);
    CHECK_EQ(etr_vkn_sort_cen(5, "same_range"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "c_max"), 2); CHECK_EQ(etr_vkn_sort_cen(5, "taken"), 2);
    CHECK_EQ(etr_vkn_sort_cen(5, "recs"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "distinct"), 2);
    // c -> d: equal but the dynamic offsets (and indirect: not a range merge)
    CHECK_EQ(etr_vkn_sort_cen(5, "same_dyn"), 0);
}
// two recording threads (contexts 3 and 9) and a census thread at once
static void *rec_thread(void *arg) {
    const int ctx = (int)(intptr_t)arg; const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)(0xe0 + ctx);
    for (int f = 0; f < 200; f++) {
        for (int i = 0; i < 40; i++) { etr_vkn_pkt q = pk(0x10 + 0x10 * (uintptr_t)(i % 4), 2 * (uint64_t)i, 3, ETR_SORT_C_MIN); etr_vkn_sort_note(ctx, cb, &q, etr_vkn_sort_take(ctx, cb, &q)); }
        etr_vkn_sort_flush(ctx);
    }
    return NULL;
}
static _Atomic int g_stop;
static void *cen_thread(void *arg) { (void)arg; while (!atomic_load(&g_stop)) { etr_vkn_sort_census(); (void)etr_vkn_sort_stat("taken"); } return NULL; }
static void test_threads(void) {
    etr_vkn_sort_test_reset(1, 1, 1);
    pthread_t a, b, c; pthread_create(&c, NULL, cen_thread, NULL);
    pthread_create(&a, NULL, rec_thread, (void *)(intptr_t)3); pthread_create(&b, NULL, rec_thread, (void *)(intptr_t)9);
    pthread_join(a, NULL); pthread_join(b, NULL); atomic_store(&g_stop, 1); pthread_join(c, NULL);
    CHECK_EQ(etr_vkn_sort_stat("taken"), 2 * 200 * 40); CHECK_EQ(etr_vkn_sort_stat("replayed"), 2 * 200 * 40); CHECK_EQ(etr_vkn_sort_stat("lists"), 400);
    CHECK_EQ(etr_vkn_sort_cen(3, "draws"), 200 * 40);
}
int main(void) {
    test_class(); test_order(); test_lists(); test_census(); test_threads();
    if (g_fails) { printf("etr_vkn_sort_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_sort_test: %d checks passed\n", g_checks);
    return 0;
}
