// [ETERNAL] Host test of the shared native Vulkan core as it is built in this port (route B, docs/NATIVE_PLAN_2026-11-25.md package 1.2):
// the live modules of dm/gfx/vkn (vkn_core.c, vkn_mirror.c, vkn_astc.c; DM_VKN_CORE) against the mock of tests/vkn_mock_vk.h.
// The checks are DOS2's (dos2-port wt-vk 65843fe3, dm/gfx/vulkan/engine/tests/vkn_stage2_test.c: test_no_device / test_arena /
// test_retire_upload / test_tab / test_mirror and the pure + pack part of test_tex_astc_pack), taken over unchanged where they only
// touch these modules; the parts that need DOS2's engine modules (vkn_buf / vkn_tex / vkn_shader / vkn_state, nr_reg.c) are left out,
// and the ASTC pack is driven through vkn_astc's own API instead of vkn_tex. Plus Eternal's own: the mode word the boot sets
// (DM_VK_NATIVE 0 / 2 / 1 as dm/host/hle_etr_vkn.c parses it) and a threaded arena / retire run (5 threads, as the 5 job threads that
// will record from 13 contexts in package 1.4).
// Ends with "vkn_core_test: N checks passed" (exit 0) or the failures and exit 1. Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mirror.h"
#include "../vkn_astc.h"
#include "../../../host/hle_etr_vkn_mode.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld / %#llx vs %lld / %#llx)\n", __FILE__, __LINE__, #a, #b, a_, (unsigned long long)a_, b_, (unsigned long long)b_); } } while (0)
#define H(idx, gen) ((uint64_t)(gen) << 32 | (uint32_t)(idx))

static void frames(int n) { for (int i = 0; i < n; i++) vkn_frame_end(); }
static uint64_t used_of(int cls) { uint64_t u[VKN_ARENAS], r[VKN_ARENAS]; vkn_arena_stats(u, r); return u[cls]; }
static uint64_t res_of(int cls) { uint64_t u[VKN_ARENAS], r[VKN_ARENAS]; vkn_arena_stats(u, r); return r[cls]; }

// ================================================================================================================ the mode word
static void test_mode(void) {
    // vkn_set_mode: only 1 and 2 stick
    vkn_set_mode(VKN_ALONGSIDE); CHECK_EQ(vkn_mode(), VKN_ALONGSIDE); vkn_set_mode(7); CHECK_EQ(vkn_mode(), VKN_OFF); vkn_set_mode(VKN_NATIVE); CHECK_EQ(vkn_mode(), VKN_NATIVE);
    vkn_set_mode(VKN_OFF); CHECK_EQ(vkn_mode(), VKN_OFF);
    // DM_VK_NATIVE as the boot reads it (hle_etr_vkn_mode.h): unset / empty / 0 = off; 2 = alongside; 1 = refused (not reachable yet) -> off;
    // anything else = off with a reason
    const char *why = NULL;
    CHECK_EQ(etr_vkn_parse_mode(NULL, &why), VKN_OFF); CHECK(why == NULL);
    CHECK_EQ(etr_vkn_parse_mode("", &why), VKN_OFF); CHECK(why == NULL);
    CHECK_EQ(etr_vkn_parse_mode("0", &why), VKN_OFF); CHECK(why == NULL);
    CHECK_EQ(etr_vkn_parse_mode("2", &why), VKN_ALONGSIDE); CHECK(why == NULL);
    CHECK_EQ(etr_vkn_parse_mode(" 2", &why), VKN_OFF); CHECK(why != NULL);
    CHECK_EQ(etr_vkn_parse_mode("1", &why), VKN_OFF); CHECK(why != NULL && strstr(why, "not reachable"));
    CHECK_EQ(etr_vkn_parse_mode("3", &why), VKN_OFF); CHECK(why != NULL);
    CHECK_EQ(etr_vkn_parse_mode("2x", &why), VKN_OFF); CHECK(why != NULL);
    CHECK_EQ(etr_vkn_parse_mode("on", &why), VKN_OFF); CHECK(why != NULL);
}

// ================================================================================================================ core (DOS2 stage 2)
static int g_ret_runs[8];
static void ret_fn(void *ctx) { g_ret_runs[(intptr_t)ctx]++; }
static int g_up_order[16], g_up_n; static VkCommandBuffer g_up_cb[16];
static void up_fn(VkCommandBuffer cb, void *ctx) { if (g_up_n < 16) { g_up_cb[g_up_n] = cb; g_up_order[g_up_n++] = (int)(intptr_t)ctx; } }

static void test_no_device(void) {
    mk_dev_on = 0;
    CHECK(vkn_device() == NULL);
    vkn_block b; CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 64, 0, &b), -1);
    CHECK_EQ(vkn_mem_type(0x7, 0, 0), -1);
    CHECK_EQ(vkn_upload_flush(), 0);
    CHECK(vkn_once_begin() == VK_NULL_HANDLE);
    CHECK_EQ(vkn_astc_open(), VKN_ASTC_NONE);   // no device: nothing opened, not latched
    CHECK_EQ(mk_created[MK_BUFFER] + mk_created[MK_IMAGE] + mk_created[MK_SAMPLER] + mk_created[MK_POOL], 0);
    mk_dev_on = 1;
    const vkn_dev *dv = vkn_device();
    CHECK(dv != NULL);
    if (dv) { CHECK(dv->dev == MK_DEV && dv->phys == MK_PHYS && dv->queue == MK_QUEUE); CHECK_EQ(dv->family, 2); CHECK_EQ(dv->mem.memoryTypeCount, 3); }
    CHECK(vkn_device() == dv);
    CHECK_EQ(vkn_mem_type(0x7, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT), 1);
    CHECK_EQ(vkn_mem_type(0x5, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT), 2);
    CHECK_EQ(vkn_mem_type(0x7, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0);
    CHECK_EQ(vkn_mem_type(0x1, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0), -1);
}

static void test_arena(void) {
    const uint64_t buf0 = mk_created[MK_BUFFER];
    vkn_block a, b, c, d, e;
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 100, 0, &a), 0);
    CHECK_EQ(a.off, 0); CHECK_EQ(a.size, 112); CHECK(a.cpu != NULL); CHECK_EQ(a.cls, VKN_ARENA_STATIC);
    CHECK_EQ(mk_created[MK_BUFFER], buf0 + 1);
    mk_obj *cb = mk_obj_of((uint64_t)(uintptr_t)a.buf);
    CHECK(cb && cb->kind == MK_BUFFER && cb->size == 16u << 20);
    if (cb) {
        const VkBufferUsageFlags want = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        CHECK_EQ(cb->usage & want, want);
        mk_obj *m = mk_obj_of(cb->bound);
        CHECK(m && m->mem_type == 1 && m->mapped);
        CHECK(a.cpu == cb->cpu);
    }
    memset(a.cpu, 0x5a, (size_t)a.size);
    CHECK_EQ(used_of(VKN_ARENA_STATIC), 112); CHECK_EQ(res_of(VKN_ARENA_STATIC), 16u << 20);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 1000, 256, &b), 0);
    CHECK_EQ(b.off, 256); CHECK_EQ(b.size, 1008); CHECK(b.buf == a.buf); CHECK(b.cpu == (uint8_t *)a.cpu + 256);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 32, 16, &c), 0);
    CHECK_EQ(c.off, 112);
    vkn_block_free(&b);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, (16u << 20) - 144, 16, &d), 0);
    CHECK_EQ(d.off, 144); CHECK(d.buf == a.buf);
    CHECK_EQ(mk_created[MK_BUFFER], buf0 + 1);
    vkn_block_free(&d); vkn_block_free(&a); vkn_block_free(&c);
    CHECK_EQ(used_of(VKN_ARENA_STATIC), 0);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 16u << 20, 16, &e), 0);
    CHECK_EQ(e.off, 0); CHECK(e.buf == a.buf); CHECK_EQ(mk_created[MK_BUFFER], buf0 + 1); CHECK_EQ(res_of(VKN_ARENA_STATIC), 16u << 20);
    vkn_block f; CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 64, 0, &f), 0);
    CHECK(f.buf != e.buf); CHECK_EQ(f.off, 0); CHECK_EQ(res_of(VKN_ARENA_STATIC), 32u << 20); CHECK_EQ(mk_created[MK_BUFFER], buf0 + 2);
    vkn_block_free(&e); vkn_block_free(&f);
    CHECK_EQ(res_of(VKN_ARENA_STATIC), 32u << 20);
    vkn_block g, h2;
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 64, 0, &g), 0); vkn_block_free(&g);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 64, 0, &h2), 0); CHECK(h2.buf == g.buf && h2.off == g.off); vkn_block_free(&h2);
    vkn_block al[4]; const uint32_t aligns[4] = {16, 256, 4096, 65536};
    for (int i = 0; i < 4; i++) { CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 48, aligns[i], &al[i]), 0); CHECK_EQ(al[i].off % aligns[i], 0); CHECK_EQ(al[i].size, 48); }
    for (int i = 0; i < 4; i++) vkn_block_free(&al[i]);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 48, 48, &g), -1);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 0, 16, &g), -1);
    CHECK_EQ(vkn_block_alloc(VKN_ARENAS, 16, 16, &g), -1);
    CHECK_EQ(vkn_block_alloc(-1, 16, 16, &g), -1);
    vkn_block s1, st1; CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 64, 0, &st1), 0); CHECK_EQ(vkn_block_alloc(VKN_ARENA_STAGING, 64, 0, &s1), 0);
    CHECK(s1.buf != st1.buf); CHECK_EQ(s1.cls, VKN_ARENA_STAGING);
    vkn_block_free(&st1);
    const uint64_t r0 = res_of(VKN_ARENA_STAGING), mem0 = mk_destroyed[MK_MEMORY], bufd0 = mk_destroyed[MK_BUFFER];
    vkn_block big; const uint64_t bs = (20u << 20) + 1;
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STAGING, bs, 0, &big), 0);
    CHECK_EQ(big.off, 0); CHECK_EQ(big.size, (bs + 15) & ~15ull); CHECK(big.buf != s1.buf);
    CHECK_EQ(res_of(VKN_ARENA_STAGING), r0 + ((bs + 0xffff) & ~0xffffull));
    mk_obj *bo = mk_obj_of((uint64_t)(uintptr_t)big.buf); CHECK(bo && bo->size == ((bs + 0xffff) & ~0xffffull));
    memset(big.cpu, 1, (size_t)big.size);
    vkn_block_free(&big);
    CHECK_EQ(res_of(VKN_ARENA_STAGING), r0);
    CHECK_EQ(mk_destroyed[MK_MEMORY], mem0 + 1); CHECK_EQ(mk_destroyed[MK_BUFFER], bufd0 + 1);
    CHECK(!mk_is_live((uint64_t)(uintptr_t)big.buf, MK_BUFFER));
    vkn_block_free(&s1);
    CHECK_EQ(used_of(VKN_ARENA_STAGING), 0); CHECK_EQ(used_of(VKN_ARENA_STATIC), 0);
    enum { NB = 600 }; static vkn_block many[NB];
    for (int i = 0; i < NB; i++) CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 16 + 16 * (i % 7), 0, &many[i]), 0);
    for (int i = 0; i < NB; i += 2) vkn_block_free(&many[i]);
    for (int i = 1; i < NB; i += 2) vkn_block_free(&many[i]);
    CHECK_EQ(used_of(VKN_ARENA_STATIC), 0);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 16u << 20, 16, &e), 0); CHECK_EQ(e.off, 0); vkn_block_free(&e);
}

static void test_retire_upload(void) {
    memset(g_ret_runs, 0, sizeof g_ret_runs);
    const uint64_t f0 = vkn_frame();
    vkn_retire(ret_fn, (void *)1);
    frames(1); vkn_retire(ret_fn, (void *)2);
    frames(1); CHECK_EQ(g_ret_runs[1], 0);
    frames(1); CHECK_EQ(g_ret_runs[1], 1); CHECK_EQ(g_ret_runs[2], 0);
    frames(1); CHECK_EQ(g_ret_runs[1], 1); CHECK_EQ(g_ret_runs[2], 1);
    CHECK_EQ(vkn_frame(), f0 + 4);
    vkn_retire(ret_fn, (void *)3); vkn_retire_all(); CHECK_EQ(g_ret_runs[3], 1);
    frames(5); CHECK_EQ(g_ret_runs[3], 1);
    vkn_block b; CHECK_EQ(vkn_block_alloc(VKN_ARENA_STAGING, 4096, 0, &b), 0);
    vkn_retire_block(&b);
    frames(2); CHECK_EQ(used_of(VKN_ARENA_STAGING), 4096);
    frames(1); CHECK_EQ(used_of(VKN_ARENA_STAGING), 0);
    g_up_n = 0;
    vkn_upload_push(up_fn, (void *)1, 100); vkn_upload_push(up_fn, (void *)2, 0); vkn_upload_push(up_fn, (void *)3, 28);
    CHECK_EQ(vkn_upload_pending_bytes(), 128);
    VkCommandBuffer tcb = mk_test_cb();
    CHECK_EQ(vkn_upload_run(tcb), 3);
    CHECK_EQ(g_up_n, 3); CHECK(g_up_order[0] == 1 && g_up_order[1] == 2 && g_up_order[2] == 3); CHECK(g_up_cb[0] == tcb && g_up_cb[2] == tcb);
    CHECK_EQ(vkn_upload_pending_bytes(), 0); CHECK_EQ(vkn_upload_run(tcb), 0);
    const int sub0 = mk_submits, ql0 = mk_qlocks; g_up_n = 0;
    CHECK_EQ(vkn_upload_flush(), 0); CHECK_EQ(mk_submits, sub0);
    vkn_upload_push(up_fn, (void *)7, 10); vkn_upload_push(up_fn, (void *)8, 10);
    CHECK_EQ(vkn_upload_flush(), 2);
    CHECK_EQ(mk_submits, sub0 + 1); CHECK_EQ(mk_qlocks, ql0 + 1); CHECK_EQ(mk_qlock_depth, 0);
    CHECK(g_up_n == 2 && g_up_order[0] == 7 && g_up_order[1] == 8); CHECK(g_up_cb[0] == mk_last_submitted && g_up_cb[0] != tcb);
    CHECK_EQ(mk_created[MK_POOL], 1); CHECK_EQ(mk_created[MK_FENCE], 1);
    vkn_upload_push(up_fn, (void *)9, 1); CHECK_EQ(vkn_upload_flush(), 1);
    CHECK_EQ(mk_created[MK_POOL], 1); CHECK_EQ(mk_submits, sub0 + 2); CHECK(g_up_cb[2] == g_up_cb[0]);
    VkCommandBuffer ocb = vkn_once_begin(); CHECK(ocb == g_up_cb[0]); CHECK_EQ(vkn_once_end(ocb), 0); CHECK_EQ(mk_submits, sub0 + 3);
}

static void test_tab(void) {
    CHECK_EQ(vkn_h_idx(H(5, 0x3fffff)), 5); CHECK_EQ(vkn_h_gen(H(5, 0x3fffff)), 0x3fffff); CHECK_EQ(vkn_h_gen(0xffc0000100000007ull), 0x1);
    vkn_tab t; CHECK_EQ(vkn_tab_init(&t, 16, 8), 0);
    int alive = -1;
    uint64_t *r = (uint64_t *)vkn_tab_put(&t, H(3, 1), &alive);
    CHECK(r != NULL); CHECK_EQ(alive, 0); CHECK_EQ(*r, 0); *r = 0x1234;
    CHECK(vkn_tab_get(&t, H(3, 1)) == r); CHECK(vkn_tab_get(&t, H(3, 2)) == NULL); CHECK(vkn_tab_get(&t, H(4, 1)) == NULL);
    CHECK(vkn_tab_at(&t, 3) == r); CHECK(vkn_tab_at(&t, 16) == NULL);
    uint64_t *r2 = (uint64_t *)vkn_tab_put(&t, H(3, 2), &alive);
    CHECK(r2 == r); CHECK_EQ(alive, 1); CHECK_EQ(t.replaced, 1); CHECK_EQ(*r2, 0x1234);
    CHECK(vkn_tab_get(&t, H(3, 1)) == NULL); CHECK(vkn_tab_get(&t, H(3, 2)) == r);
    CHECK_EQ(vkn_tab_kill(&t, H(3, 1)), 0); CHECK_EQ(vkn_tab_kill(&t, H(3, 2)), 1); CHECK_EQ(vkn_tab_kill(&t, H(3, 2)), 0);
    CHECK(vkn_tab_get(&t, H(3, 2)) == NULL); CHECK_EQ(t.kills, 1);
    CHECK(vkn_tab_put(&t, H(16, 1), NULL) == NULL); CHECK_EQ(t.overflow, 1);
    CHECK(vkn_tab_put(&t, H(15, 1), &alive) != NULL && alive == 0); CHECK(vkn_tab_get(&t, H(15, 1)) != NULL);
    CHECK(vkn_tab_get(&t, 0) == NULL);
    CHECK_EQ(t.puts, 3);
    free(t.rec); free(t.handle);
}

// ================================================================================================================ arenas / retire from 5 threads
// (Eternal: the engine's five job threads will record from 13 contexts, package 1.4; the arena / retire / upload locks must hold.)
enum { MT_THREADS = 5, MT_ROUNDS = 400 };
static int g_mt_bad;
static void *mt_worker(void *arg) {
    const int id = (int)(intptr_t)arg;
    vkn_block keep[8]; int nk = 0;
    for (int i = 0; i < MT_ROUNDS; i++) {
        vkn_block b;
        const uint64_t sz = 16 + (uint64_t)((i * 37 + id * 11) % 4096);
        if (vkn_block_alloc(i & 1 ? VKN_ARENA_STAGING : VKN_ARENA_STATIC, sz, i % 3 ? 16 : 256, &b)) { __atomic_add_fetch(&g_mt_bad, 1, __ATOMIC_RELAXED); continue; }
        memset(b.cpu, id, (size_t)b.size);   // a block is this thread's alone: nobody else writes it
        if (((uint8_t *)b.cpu)[b.size - 1] != (uint8_t)id) __atomic_add_fetch(&g_mt_bad, 1, __ATOMIC_RELAXED);
        if (nk < 8) keep[nk++] = b;
        else if (i % 2) vkn_retire_block(&b); else vkn_block_free(&b);
        if (i % 50 == 0) vkn_upload_push(up_fn, (void *)(intptr_t)0, 1);
    }
    for (int k = 0; k < nk; k++) {
        if (((uint8_t *)keep[k].cpu)[0] != (uint8_t)id) __atomic_add_fetch(&g_mt_bad, 1, __ATOMIC_RELAXED);
        vkn_block_free(&keep[k]);
    }
    return NULL;
}
static void test_threads(void) {
    pthread_t t[MT_THREADS];
    for (int i = 0; i < MT_THREADS; i++) CHECK_EQ(pthread_create(&t[i], NULL, mt_worker, (void *)(intptr_t)(i + 1)), 0);
    for (int k = 0; k < 20; k++) frames(1);   // frame ends (retirements) while the threads allocate
    for (int i = 0; i < MT_THREADS; i++) pthread_join(t[i], NULL);
    CHECK_EQ(g_mt_bad, 0);
    g_up_n = 0; CHECK(vkn_upload_flush() > 0);
    frames(3);
    CHECK_EQ(used_of(VKN_ARENA_STATIC), 0); CHECK_EQ(used_of(VKN_ARENA_STAGING), 0); CHECK_EQ(vkn_upload_pending_bytes(), 0);
}

// ================================================================================================================ mirror (DOS2 stage 2)
static void test_mirror(void) {
    enum { RB = 100, ST = 128, ROWS = 96 };
    static uint8_t m[ST * ROWS];
    for (int i = 0; i < ST * ROWS; i++) m[i] = (uint8_t)(i * 7);
    CHECK(vkn_mirror_hash(m, 37, 0) == vkn_mirror_hash(m, 37, 0)); CHECK(vkn_mirror_hash(m, 37, 0) != vkn_mirror_hash(m, 36, 0));
    CHECK(vkn_mirror_hash(m, 37, 0) != vkn_mirror_hash(m, 37, 1));
    { uint8_t z[64]; memset(z, 0, sizeof z); const uint64_t h0 = vkn_mirror_hash(z, 64, 0); z[63] = 1; CHECK(vkn_mirror_hash(z, 64, 0) != h0); z[63] = 0; z[0] = 0x80; CHECK(vkn_mirror_hash(z, 64, 0) != h0); }
    vkn_mirror_stats a; vkn_mirror_stats_get(&a);
    vkn_mirror_run r[VKN_MIRROR_RUNS]; int full = 0;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(full, 1); CHECK_EQ(r[0].y, 0); CHECK_EQ(r[0].rows, ROWS);
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 0); CHECK_EQ(full, 0);
    m[20 * ST + 99] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(r[0].y, 16); CHECK_EQ(r[0].rows, 16);
    m[20 * ST + 100] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 0);
    m[0] ^= 1; m[95 * ST] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 2);
    CHECK_EQ(r[0].y, 0); CHECK_EQ(r[0].rows, 16); CHECK_EQ(r[1].y, 80); CHECK_EQ(r[1].rows, 16);
    m[17 * ST] ^= 1; m[40 * ST + 5] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(r[0].y, 16); CHECK_EQ(r[0].rows, 32);
    m[1] ^= 1; m[33 * ST] ^= 1; m[70 * ST] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 7, m, ST, RB, ROWS, r, 2, &full), 2);
    CHECK_EQ(r[0].y, 0); CHECK_EQ(r[0].rows, 16); CHECK_EQ(r[1].y, 32); CHECK_EQ(r[1].rows, 48);
    CHECK_EQ(vkn_mirror_diff(1, 8, m, ST, RB, ROWS, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(full, 1);
    CHECK_EQ(vkn_mirror_diff(1, 8, m, ST, RB, ROWS - 8, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(full, 1); CHECK_EQ(r[0].rows, ROWS - 8);
    m[87 * ST] ^= 1;
    CHECK_EQ(vkn_mirror_diff(1, 8, m, ST, RB, ROWS - 8, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(r[0].y, 80); CHECK_EQ(r[0].rows, 8);
    vkn_mirror_forget(1);
    CHECK_EQ(vkn_mirror_diff(1, 8, m, ST, RB, ROWS - 8, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(full, 1);
    CHECK_EQ(vkn_mirror_diff(2, 0, NULL, ST, RB, ROWS, r, 4, &full), -1); CHECK_EQ(vkn_mirror_diff(2, 0, m, 64, RB, ROWS, r, 4, &full), -1);
    CHECK_EQ(vkn_mirror_diff(2, 0, m, ST, RB, 0, r, 4, &full), -1); CHECK_EQ(vkn_mirror_diff(2, 0, m, ST, RB, ROWS, r, 0, &full), -1);
    for (uint64_t k = 100; k < 100 + VKN_MIRROR_KEYS; k++) CHECK_EQ(vkn_mirror_diff(k, 0, m, ST, RB, 16, r, 4, &full), 1);
    CHECK_EQ(vkn_mirror_diff(1, 8, m, ST, RB, ROWS - 8, r, VKN_MIRROR_RUNS, &full), 1); CHECK_EQ(full, 1);
    CHECK_EQ(vkn_mirror_diff(100 + VKN_MIRROR_KEYS - 1, 0, m, ST, RB, 16, r, 4, &full), 0);
    vkn_mirror_stats b2; vkn_mirror_stats_get(&b2);
    CHECK_EQ(b2.merged - a.merged, 1); CHECK(b2.evicted - a.evicted >= 2); CHECK_EQ(b2.forgot - a.forgot, 1);
    vkn_mirror_forget_all();
    CHECK_EQ(vkn_mirror_diff(100 + VKN_MIRROR_KEYS - 1, 0, m, ST, RB, 16, r, 4, &full), 1); CHECK_EQ(full, 1);
    vkn_mirror_forget_all();
}

// ================================================================================================================ ASTC pack (DOS2 stage 2, through vkn_astc's API)
static uint32_t t_crc32(const uint8_t *p, uint64_t n) {
    uint32_t c = ~0u;
    for (uint64_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static uint32_t t_adler32(const uint8_t *p, uint64_t n) {
    uint32_t a = 1, b = 0;
    for (uint64_t i = 0; i < n; i++) { a = (a + p[i]) % 65521u; b = (b + a) % 65521u; }
    return b << 16 | a;
}
static int g_key_calls;
int vkn_shlib_astc_key(const void *mem, uint64_t size, uint32_t *crc, uint32_t *adler) {   // the pack key (vkn_shlib.cpp's, inert in this port)
    g_key_calls++; *crc = t_crc32((const uint8_t *)mem, size); *adler = t_adler32((const uint8_t *)mem, size); return 0;
}
typedef struct { vkn_astc_entry e; const uint8_t *data; } tp_ent;
static int tp_less(const void *a, const void *b) {
    const vkn_astc_entry *x = &((const tp_ent *)a)->e, *y = &((const tp_ent *)b)->e;
    const uint64_t kx[7] = {x->crc, x->adler, x->bytes, x->format, x->width, x->height, x->levels}, ky[7] = {y->crc, y->adler, y->bytes, y->format, y->width, y->height, y->levels};
    for (int i = 0; i < 7; i++) if (kx[i] != ky[i]) return kx[i] < ky[i] ? -1 : 1;
    return 0;
}
static void tp_write(const char *path, tp_ent *e, uint32_t n, const char *magic) {
    FILE *f = fopen(path, "wb"); CHECK(f != NULL); if (!f) return;
    vkn_astc_hdr h; memset(&h, 0, sizeof h); memcpy(h.magic, magic, 4); h.version = 1; h.entries = n; h.data_off = 64;
    fwrite(&h, 64, 1, f);
    uint64_t off = 64;
    for (uint32_t i = 0; i < n; i++) { e[i].e.data_off = off; fwrite(e[i].data, 1, e[i].e.data_bytes, f); off += e[i].e.data_bytes; }
    h.data_bytes = off - 64; h.index_off = off;
    qsort(e, n, sizeof *e, tp_less);
    for (uint32_t i = 0; i < n; i++) fwrite(&e[i].e, sizeof e[i].e, 1, f);
    fseek(f, 0, SEEK_SET); fwrite(&h, 64, 1, f); fclose(f);
}
static tp_ent tp_of(const uint8_t *stor, uint64_t bytes, uint16_t fmt, uint16_t w, uint16_t h, uint16_t levels, uint8_t b, const uint8_t *data, uint32_t data_bytes) {
    tp_ent t; memset(&t, 0, sizeof t);
    t.e.crc = t_crc32(stor, bytes); t.e.adler = t_adler32(stor, bytes); t.e.bytes = (uint32_t)bytes; t.e.format = fmt; t.e.width = w; t.e.height = h; t.e.levels = levels;
    t.e.bw = t.e.bh = b; t.e.data_bytes = data_bytes; t.e.psnr_x100 = 4500; t.data = data;
    return t;
}
static void test_astc(void) {
    char path[256], bad[300];
    snprintf(path, sizeof path, "%s/vkn_core_astc_%d.pack", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    snprintf(bad, sizeof bad, "%s.bad", path);
    CHECK_EQ(t_crc32((const uint8_t *)"123456789", 9), 0xCBF43926u); CHECK_EQ(t_adler32((const uint8_t *)"Wikipedia", 9), 0x11E60398u);
    vkn_astc_entry pe; memset(&pe, 0, sizeof pe); pe.width = 20; pe.height = 12; pe.bw = pe.bh = 6; pe.levels = 3;
    CHECK_EQ(vkn_astc_level_bytes(&pe, 0), 4 * 2 * 16); CHECK_EQ(vkn_astc_level_bytes(&pe, 1), 2 * 1 * 16); CHECK_EQ(vkn_astc_level_bytes(&pe, 4), 16);
    CHECK_EQ(vkn_astc_vkformat(4, 4, 1), VK_FORMAT_ASTC_4x4_SRGB_BLOCK); CHECK_EQ(vkn_astc_vkformat(5, 5, 0), VK_FORMAT_ASTC_5x5_UNORM_BLOCK);
    CHECK_EQ(vkn_astc_vkformat(6, 6, 1), VK_FORMAT_ASTC_6x6_SRGB_BLOCK); CHECK_EQ(vkn_astc_vkformat(8, 8, 0), VK_FORMAT_UNDEFINED);
    CHECK(vkn_astc_srgb(0x48) && vkn_astc_srgb(0x45) && !vkn_astc_srgb(0x44) && !vkn_astc_srgb(0x41));
    CHECK(vkn_astc_cacheable(0x44, 1, 1, 1, 4096, 64, 64)); CHECK(!vkn_astc_cacheable(0x49, 1, 1, 1, 4096, 64, 64)); CHECK(!vkn_astc_cacheable(0x44, 8, 6, 1, 4096, 64, 64));
    CHECK(!vkn_astc_cacheable(0x44, 1, 2, 1, 4096, 64, 64)); CHECK(!vkn_astc_cacheable(0x44, 1, 1, 4, 4096, 64, 64)); CHECK(!vkn_astc_cacheable(0x44, 1, 1, 1, 4096, 70000, 64));
    { uint8_t z[48]; memset(z, 0, sizeof z); z[20] = 1; CHECK_EQ(vkn_astc_sanitize(z, 48), 2); CHECK(z[0] == 0xFC && z[1] == 0xFD && z[7] == 0xFF && z[8] == 0 && z[20] == 1 && z[32] == 0xFC); }

    // storages (any bytes: the pack keys them, nothing decodes them here): A 16x16 BC3 x3, B the same shape other bytes, C 20x20 BC1 (5x5), D 12x12 BC1 x2 (6x6)
    static uint8_t sa[400], sb[400], sc[256], sd[96];
    for (unsigned i = 0; i < sizeof sa; i++) { sa[i] = (uint8_t)(i * 7 + 3); sb[i] = (uint8_t)(i * 7 + 9); }
    for (unsigned i = 0; i < sizeof sc; i++) sc[i] = (uint8_t)(i * 5 + 5);
    for (unsigned i = 0; i < sizeof sd; i++) sd[i] = (uint8_t)(i * 3 + 1);
    uint8_t da[336], dc[256], dd[80];
    for (unsigned i = 0; i < sizeof da; i++) da[i] = (uint8_t)((i * 13 + 1) | 1);
    memset(da + 256, 0, 16);
    for (unsigned i = 0; i < sizeof dc; i++) dc[i] = (uint8_t)(i | 0x80);
    for (unsigned i = 0; i < sizeof dd; i++) dd[i] = (uint8_t)(255 - i);
    uint8_t ea[336]; memcpy(ea, da, sizeof ea); vkn_astc_sanitize(ea, sizeof ea);
    tp_ent ents[5] = {tp_of(sa, sizeof sa, 0x44, 16, 16, 3, 4, da, 336), tp_of(sa, sizeof sa, 0x48, 16, 16, 3, 4, da, 336), tp_of(sb, sizeof sb, 0x44, 16, 16, 3, 4, da, 336),
                      tp_of(sc, sizeof sc, 0x42, 20, 20, 1, 5, dc, 256), tp_of(sd, sizeof sd, 0x42, 12, 12, 2, 6, dd, 80)};
    ents[2].e.bytes = (uint32_t)sizeof sb + 16;   // B's key with another byte count: B must miss
    tp_write(path, ents, 5, "D3AC");
    { vkn_astc_entry idx[5]; for (int i = 0; i < 5; i++) idx[i] = ents[i].e;
      CHECK(vkn_astc_find(idx, 5, t_crc32(sa, sizeof sa), t_adler32(sa, sizeof sa), (uint32_t)sizeof sa, 0x48, 3, 16, 16) >= 0);
      CHECK_EQ(vkn_astc_find(idx, 5, t_crc32(sa, sizeof sa), t_adler32(sa, sizeof sa), (uint32_t)sizeof sa, 0x48, 2, 16, 16), -1);
      CHECK_EQ(vkn_astc_find(idx, 5, t_crc32(sb, sizeof sb), t_adler32(sb, sizeof sb), (uint32_t)sizeof sb, 0x44, 3, 16, 16), -1); }

    setenv("DM_ASTC_CACHE_PATH", path, 1); unsetenv("DM_VK_NATIVE_ASTC");
    mk_bc = 0; mk_astc = 5;   // ASTC 4x4 and 6x6 sampled, no 5x5
    vkn_astc_reset();
    vkn_astc_entry e; const char *why = NULL;
    CHECK_EQ(vkn_astc_lookup(sa, sizeof sa, 0x44, 3, 16, 16, &e, &why), 1); CHECK(why == NULL);
    vkn_astc_stats as; vkn_astc_get_stats(&as);
    CHECK_EQ(as.state, VKN_ASTC_READY); CHECK_EQ(as.entries, 5); CHECK_EQ(as.block_ok[0], 1); CHECK_EQ(as.block_ok[1], 0); CHECK_EQ(as.block_ok[2], 1);
    CHECK_EQ(e.bw, 4); CHECK_EQ(e.levels, 3); CHECK_EQ(e.data_bytes, 336);
    { uint8_t got[336]; CHECK_EQ(vkn_astc_read(&e, got), 0); CHECK(!memcmp(got, ea, sizeof got)); }   // the zero block arrives as transparent black
    CHECK_EQ(vkn_astc_lookup(sa, sizeof sa, 0x48, 3, 16, 16, &e, &why), 1);                              // the sRGB twin over the same blocks
    CHECK_EQ(vkn_astc_lookup(sb, sizeof sb, 0x44, 3, 16, 16, &e, &why), 0); CHECK(why && !strcmp(why, "key"));
    CHECK_EQ(vkn_astc_lookup(sa, sizeof sa, 0x44, 2, 16, 16, &e, &why), 0); CHECK(why && !strcmp(why, "shape"));
    const int k0 = g_key_calls;
    CHECK_EQ(vkn_astc_lookup(sa, 404, 0x44, 3, 16, 16, &e, &why), 0); CHECK(why && !strcmp(why, "shape")); CHECK_EQ(g_key_calls, k0);   // no entry of the shape: never hashed
    CHECK_EQ(vkn_astc_lookup(sc, sizeof sc, 0x42, 1, 20, 20, &e, &why), 0); CHECK(why && !strcmp(why, "block"));                     // 5x5 not on this device
    CHECK_EQ(vkn_astc_lookup(sd, sizeof sd, 0x42, 2, 12, 12, &e, &why), 1); CHECK_EQ(e.bw, 6);
    { uint8_t got[80]; CHECK_EQ(vkn_astc_read(&e, got), 0); CHECK(!memcmp(got, dd, sizeof got)); }
    vkn_astc_get_stats(&as);
    CHECK_EQ(as.lookups, 7); CHECK_EQ(as.hits, 3); CHECK_EQ(as.miss_shape, 2); CHECK_EQ(as.miss_key, 1); CHECK_EQ(as.miss_block, 1); CHECK_EQ(as.reads, 2);
    // a short read: the rest transparent black, counted
    { vkn_astc_entry s = e; s.data_bytes = 16 * 64; s.data_off = 64 + 336 * 3 + 256 + 80 - 16;   // the last 16 data bytes, then the index, then the end
      static uint8_t got[16 * 64]; CHECK_EQ(vkn_astc_read(&s, got), -1); vkn_astc_get_stats(&as); CHECK_EQ(as.read_fails, 1); }
    // no file, DM_VK_NATIVE_ASTC=0, a bad magic, a corrupt index entry: NONE / NONE / BAD / BAD, lookups say "off"
    setenv("DM_ASTC_CACHE_PATH", bad, 1); unlink(bad); vkn_astc_reset();
    CHECK_EQ(vkn_astc_open(), VKN_ASTC_NONE); CHECK_EQ(vkn_astc_lookup(sa, sizeof sa, 0x44, 3, 16, 16, &e, &why), 0); CHECK(why && !strcmp(why, "off"));
    setenv("DM_ASTC_CACHE_PATH", path, 1); setenv("DM_VK_NATIVE_ASTC", "0", 1); vkn_astc_reset();
    CHECK_EQ(vkn_astc_open(), VKN_ASTC_NONE); unsetenv("DM_VK_NATIVE_ASTC");
    { tp_ent x[1] = {tp_of(sa, sizeof sa, 0x44, 16, 16, 3, 4, da, 336)}; tp_write(bad, x, 1, "XXAC"); }
    setenv("DM_ASTC_CACHE_PATH", bad, 1); vkn_astc_reset(); CHECK_EQ(vkn_astc_open(), VKN_ASTC_BAD);
    { tp_ent x[1] = {tp_of(sa, sizeof sa, 0x44, 16, 16, 3, 7, da, 336)}; tp_write(bad, x, 1, "D3AC"); }   // block 7x7: corrupt entry
    vkn_astc_reset(); CHECK_EQ(vkn_astc_open(), VKN_ASTC_BAD);
    // no ASTC on the device at all: NONE
    setenv("DM_ASTC_CACHE_PATH", path, 1); mk_astc = 0; vkn_astc_reset(); CHECK_EQ(vkn_astc_open(), VKN_ASTC_NONE);
    mk_astc = 5; vkn_astc_reset(); CHECK_EQ(vkn_astc_open(), VKN_ASTC_READY);
    vkn_astc_reset(); unsetenv("DM_ASTC_CACHE_PATH");
    unlink(path); unlink(bad);
}

static void test_leaks(void) {
    vkn_retire_all();
    CHECK_EQ(mk_live(MK_IMAGE), 0); CHECK_EQ(mk_live(MK_VIEW), 0); CHECK_EQ(mk_live(MK_SAMPLER), 0);
    CHECK_EQ(mk_live(MK_MEMORY), mk_live(MK_BUFFER));   // only arena chunks are left: one memory per chunk
    CHECK_EQ(used_of(VKN_ARENA_STAGING), 0); CHECK_EQ(used_of(VKN_ARENA_STATIC), 0); CHECK_EQ(vkn_upload_pending_bytes(), 0);
    CHECK_EQ(mk_qlock_depth, 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_mode();
    vkn_set_mode(VKN_ALONGSIDE);
    test_no_device();
    test_arena();
    test_retire_upload();
    test_tab();
    test_threads();
    test_mirror();
    test_astc();
    test_leaks();
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("vkn_core_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_core_test: %d checks passed\n", g_checks);
    return 0;
}
