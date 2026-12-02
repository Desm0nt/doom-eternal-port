// [ETERNAL route B] Host test of dm/gfx/vkn/vkn_pool.c (package 1.3) against the mock of tests/vkn_mock_vk.h:
//   pick     the memory type per use and family on the memory types of Turnip, Qualcomm's driver, Mali, PowerVR, Xclipse; overrides;
//   init     the policy with the CPU + GPU self-test (the mock executes transfers), a GPU that reads stale memory (every type fails ->
//            off), the CPU-only self-test;
//   pools    sizes / alignment / mapping / (buffer, offset) arithmetic, bounds of find and resolve, many pools, the address limit, the
//            allocation limit, release (lookups miss at once, memory after the grace and the last borrower), borrow / unborrow, wrap;
//   flush    a non-coherent signalled type flushes atom-aligned ranges, a coherent one never calls Vulkan;
//   vpool    the page map: map / resolve one piece / split / unmapped runs / unmap / bounds and alignment refusals / a dead physical
//            pool (refused; stale when it dies mapped) / a 64 GB pool mapped at its end;
//   alias    [2.11] the second-buffer self-test (vkn_pool_st.c): passes on the mock, fails on a GPU that reads stale data through a second buffer
//            (the 1.3 copy test does not), the init drops those types; stale only on non-exportable memory: export passes (KB ADR-09).
//   threads  creators + releasers + lock-free readers + page-map writers and readers at once (TSan build).
//   placed   [pool fix 2] pools at the owner's address (VK_EXT_map_memory_placed): off without the extension / when the owner says no /
//            when the probe finds a mapping longer than the allocation's pages; placement over the owner's pages (neighbours untouched),
//            lookups / borrow there, release takes the mapping away at once (private zero pages back) and frees the memory after the grace
//            without touching the owner's pages; refusals (no address, unaligned address, allocation failure, address limit) give the
//            address back and leave the owner's bytes as they were.
//   oom      [5.5f.7 2.12] (review 23) the lookup snapshot cannot be allocated (the failing allocator, vkn_fail_alloc.h): a release takes
//            the pool out of the published snapshot all the same (the map generation moves), the collect after the grace frees it and no
//            lookup returns it; a pool made while no snapshot can be had is refused (nothing left behind) instead of living unseen.
// Ends with "vkn_pool_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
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
#include "vkn_fail_alloc.h"   // [5.5f.7] (linked with -Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc: vkn_host_test.sh; before the mock: its own allocations never fail)
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_policy.h"
#include "../vkn_pool.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld / %#llx vs %lld / %#llx)\n", __FILE__, __LINE__, #a, #b, a_, (unsigned long long)a_, b_, (unsigned long long)b_); } } while (0)
#define DL VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
#define HV VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
#define HC VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
#define CA VK_MEMORY_PROPERTY_HOST_CACHED_BIT
#define LZ VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT

static VkPhysicalDeviceMemoryProperties props(int n, const VkMemoryPropertyFlags *f) {
    VkPhysicalDeviceMemoryProperties m; memset(&m, 0, sizeof m); m.memoryTypeCount = (uint32_t)n;
    for (int i = 0; i < n; i++) m.memoryTypes[i].propertyFlags = f[i];
    return m;
}
static void set_mock_types(int n, const VkMemoryPropertyFlags *f) {   // (vkn_device() keeps the properties it read first: refreshed here)
    mk_mem_n = (uint32_t)n; for (int i = 0; i < n; i++) mk_mem_fl[i] = f[i];
    vkn_dev *d = (vkn_dev *)vkn_device(); if (d) vkGetPhysicalDeviceMemoryProperties(d->phys, &d->mem);
}
static void default_mock_types(void) { const VkMemoryPropertyFlags f[3] = {DL, HV | HC | CA, HV | HC | DL}; set_mock_types(3, f); }

// ================================================================================================================ pick
static void test_pick(void) {
    // Turnip (Mi 14 log): 0:0x7 1:0xf 2:0xb 3:0x11
    const VkMemoryPropertyFlags turnip[4] = {DL | HV | HC, DL | HV | HC | CA, DL | HV | CA, DL | LZ};
    VkPhysicalDeviceMemoryProperties m = props(4, turnip);
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_ADRENO, VKN_PU_STREAM, -1), 1);     // cached coherent (today's zero-copy type)
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_ADRENO, VKN_PU_STREAM, 0), 0);      // forced write-combined
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_MALI, VKN_PU_STREAM, -1), 0);       // DM_GFX_SIM_GPU=mali on Turnip: write-combined
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_MALI, VKN_PU_STREAM, 1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_ADRENO, VKN_PU_READBACK, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_ADRENO, VKN_PU_SIGNALLED, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0xf, VKN_FAM_ADRENO, VKN_PU_DEVICE, -1), 0);
    CHECK_EQ(vkn_pool_pick_type(&m, 0xd, VKN_FAM_ADRENO, VKN_PU_STREAM, -1), 0);     // type 1 not allowed: coherent uncached
    CHECK_EQ(vkn_pool_pick_type(&m, 0x8, VKN_FAM_ADRENO, VKN_PU_STREAM, -1), -1);    // lazily allocated only: none
    CHECK_EQ(vkn_pool_pick_type(&m, 0x4, VKN_FAM_ADRENO, VKN_PU_SIGNALLED, -1), 2);  // cached, not coherent: flushed
    CHECK_EQ(vkn_pool_pick_type(&m, 0x4, VKN_FAM_ADRENO, VKN_PU_STREAM, -1), -1);    // never a non-coherent type for a use without signals
    CHECK_EQ(vkn_pool_pick_type(&m, 0x4, VKN_FAM_ADRENO, VKN_PU_READBACK, -1), -1);
    // Qualcomm's own driver lists a cached coherent type first
    const VkMemoryPropertyFlags qc[3] = {DL, DL | HV | HC | CA, DL | HV | HC};
    m = props(3, qc);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_ADRENO, VKN_PU_STREAM, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_ADRENO, VKN_PU_DEVICE, -1), 2);
    // Mali (KB MALI: 0x7 coherent uncached, 0xb cached not coherent, no 0xf)
    const VkMemoryPropertyFlags mali[3] = {DL, DL | HV | HC, DL | HV | CA};
    m = props(3, mali);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_MALI, VKN_PU_STREAM, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_MALI, VKN_PU_STREAM, 1), 1);        // cached asked, none coherent: write-combined coherent
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_MALI, VKN_PU_SIGNALLED, -1), 2);    // cached + flush on the engine's signal
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_MALI, VKN_PU_READBACK, -1), 1);     // GPU writes, nobody invalidates: coherent
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_MALI, VKN_PU_DEVICE, -1), 1);
    // PowerVR (IMG: no host cached coherent types)
    const VkMemoryPropertyFlags pvr[3] = {DL, HV | HC, HV | CA};
    m = props(3, pvr);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_POWERVR, VKN_PU_STREAM, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_POWERVR, VKN_PU_SIGNALLED, -1), 2);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_POWERVR, VKN_PU_DEVICE, -1), 1);
    // Xclipse (RDNA): device-local host-visible (write-combined), host cached coherent system memory
    const VkMemoryPropertyFlags xcl[3] = {DL, DL | HV | HC, HV | HC | CA};
    m = props(3, xcl);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_XCLIPSE, VKN_PU_STREAM, -1), 1);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_XCLIPSE, VKN_PU_READBACK, -1), 2);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_XCLIPSE, VKN_PU_STREAM, 1), 2);
    CHECK_EQ(vkn_pool_pick_type(&m, 0x7, VKN_FAM_XCLIPSE, 9, -1), -1);
    CHECK_EQ(vkn_pool_pick_type(NULL, 0x7, VKN_FAM_XCLIPSE, VKN_PU_STREAM, -1), -1);
    CHECK(!strcmp(vkn_pool_use_name(VKN_PU_STREAM), "stream") && !strcmp(vkn_pool_use_name(7), "?"));
}

// ================================================================================================================ init
static vkn_pool_cfg cfg_of(int family, int selftest) { vkn_pool_cfg c = {.family = family, .cached = -1, .selftest = selftest, .addr_bits = 40, .max_allocs = 0}; return c; }
static void test_init(void) {
    default_mock_types();
    mk_exec_xfer = 1; mk_gpu_stale = 1;   // a GPU that reads stale memory: every host-visible type fails, every use off
    vkn_pool_cfg c = cfg_of(VKN_FAM_ADRENO, 2);
    CHECK(vkn_pool_init(&c) != 0);
    for (int u = 0; u < VKN_PU_N; u++) CHECK_EQ(vkn_pool_use_type(u), -1);
    const char *why = NULL;
    CHECK(vkn_pool_create(4096, 4096, VKN_PU_STREAM, 1, &why) == NULL && why && strstr(why, "no memory type"));
    mk_gpu_stale = 0;
    CHECK_EQ(vkn_pool_selftest_type(1, 1, 40, &why), 0);
    const int e0 = mk_errors;
    CHECK(vkn_pool_selftest_type(0, 0, 40, &why) != 0);   // device local only: no mapping (the mock calls the map an error)
    mk_errors = e0;
    CHECK(vkn_pool_selftest_type(1, 0, 8, &why) != 0 && strstr(why, "address limit"));
    c = cfg_of(VKN_FAM_MALI, 2);
    CHECK_EQ(vkn_pool_init(&c), 0);
    CHECK_EQ(vkn_pool_use_type(VKN_PU_STREAM), 2);       // write-combined on Mali
    CHECK_EQ(vkn_pool_use_type(VKN_PU_READBACK), 1);
    c = cfg_of(VKN_FAM_ADRENO, 2);
    const int s0 = mk_submits;
    CHECK_EQ(vkn_pool_init(&c), 0);
    CHECK(mk_submits > s0);                               // the GPU part ran
    CHECK_EQ(vkn_pool_use_type(VKN_PU_STREAM), 1);       // cached coherent on Adreno
    CHECK_EQ(vkn_pool_use_type(VKN_PU_DEVICE), 2);
    CHECK_EQ(vkn_pool_use_coherent(VKN_PU_SIGNALLED), 1);
    CHECK_EQ(vkn_pool_use_type(9), -1);
}

// ================================================================================================================ pools
static void test_pools(void) {
    const char *why = NULL; VkBuffer b; uint64_t off;
    const uint64_t mem0 = mk_live(MK_MEMORY), buf0 = mk_live(MK_BUFFER);
    vkn_pool *p = vkn_pool_create(10000, 0, VKN_PU_STREAM, 7, &why);
    CHECK(p && !why);
    if (!p) return;
    CHECK_EQ(p->size, 12288); CHECK_EQ((uintptr_t)p->cpu & 4095, 0); CHECK(p->buf && p->mem && !p->wrapped && p->coherent); CHECK_EQ(p->tag, 7); CHECK_EQ(p->mtype, 1);
    CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1); CHECK_EQ(mk_live(MK_BUFFER), buf0 + 1);
    p->cpu[0] = 1; p->cpu[12287] = 2;   // mapped and writable
    CHECK(vkn_pool_find(p->cpu, 1) == p); CHECK(vkn_pool_find(p->cpu + 12287, 1) == p); CHECK(vkn_pool_find(p->cpu + 12287, 2) == NULL);
    CHECK(vkn_pool_find(p->cpu - 1, 1) == NULL); CHECK(vkn_pool_find(p->cpu + 12288, 1) == NULL); CHECK(vkn_pool_find(p->cpu, 12288) == p);
    CHECK_EQ(vkn_pool_resolve(p->cpu + 100, 28, &b, &off), 0); CHECK(b == p->buf); CHECK_EQ(off, p->buf_off + 100);
    CHECK_EQ(vkn_pool_resolve(p->cpu + 12280, 9, &b, &off), -1);
    CHECK(vkn_pool_by_slot(p->slot) == p); CHECK(vkn_pool_by_slot(p->slot ^ 0x10000) == NULL);
    // alignment: 64 KB
    vkn_pool *q = vkn_pool_create(4096, 0x10000, VKN_PU_READBACK, 8, &why);
    CHECK(q && ((uintptr_t)q->cpu & 0xffff) == 0 && q->mem_off == q->buf_off && q->buf_off < 0x10000);
    // borrow: ours yes (offset of the pointer in the memory), wrapped / outside no
    VkDeviceMemory mem; uint64_t mo; uint32_t mt;
    CHECK_EQ(vkn_pool_borrow(p->cpu + 4096, 4096, &mem, &mo, &mt), 1); CHECK(mem == p->mem); CHECK_EQ(mo, p->mem_off + 4096); CHECK_EQ(mt, p->mtype);
    CHECK_EQ(vkn_pool_borrow(p->cpu + 4096, 12288, &mem, &mo, &mt), 0);
    static uint8_t host[8192] __attribute__((aligned(4096)));
    vkn_pool *w = vkn_pool_wrap(host, sizeof host, 99);
    CHECK(w && w->wrapped && !w->buf); CHECK(vkn_pool_find(host + 10, 1) == w); CHECK_EQ(vkn_pool_resolve(host, 16, &b, &off), -1);
    CHECK_EQ(vkn_pool_borrow(host, 16, &mem, &mo, &mt), 0);
    CHECK(vkn_pool_wrap(NULL, 10, 0) == NULL && vkn_pool_wrap(host, 0, 0) == NULL);
    // release while borrowed: lookups miss at once, memory stays until the borrower lets go (and the grace passed)
    vkn_pool_set_grace_ms(0);
    const uint32_t ps = p->slot; uint8_t *pc = p->cpu;
    vkn_pool_release(p);
    CHECK(vkn_pool_find(pc, 1) == NULL); CHECK(vkn_pool_by_slot(ps) == NULL);
    CHECK_EQ(vkn_pool_borrow(pc, 1, &mem, &mo, &mt), 0);   // released: no new borrower
    vkn_pool_collect(0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0 + 2);              // p (borrowed) and q
    vkn_pool_unborrow(mem);                              // p's memory (mem still holds it: the second borrow above failed)
    vkn_pool_collect(0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    vkn_pool_release(q); vkn_pool_release(w);
    vkn_pool_collect(0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0);
    // grace: a released pool stays readable until it passed
    vkn_pool_set_grace_ms(60000);
    vkn_pool *g = vkn_pool_create(4096, 0, VKN_PU_DEVICE, 1, &why);
    CHECK(g); vkn_pool_release(g); vkn_pool_collect(0); CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    vkn_pool_collect(1); CHECK_EQ(mk_live(MK_MEMORY), mem0);
    vkn_pool_set_grace_ms(0);
    // many pools: distinct, non-overlapping, every one found at both ends, (buffer, offset) arithmetic
    enum { N = 300 };
    vkn_pool *v[N]; uint64_t total = 0;
    for (int i = 0; i < N; i++) {
        const uint64_t sz = 4096ull * (1 + (uint64_t)(i * 37 % 61));
        v[i] = vkn_pool_create(sz - (i & 1) * 100, i % 3 ? 0 : 8192, i % 4, (uint64_t)i, &why);
        CHECK(v[i] != NULL); if (!v[i]) return;
        CHECK_EQ(v[i]->size, sz); total += sz;
        memset(v[i]->cpu, i & 0xff, (size_t)sz);
    }
    CHECK_EQ(vkn_pool_count(), N);
    for (int i = 0; i < N; i++) {
        CHECK(vkn_pool_find(v[i]->cpu, v[i]->size) == v[i]); CHECK(vkn_pool_find(v[i]->cpu + v[i]->size - 1, 1) == v[i]);
        CHECK_EQ(v[i]->cpu[v[i]->size / 2], i & 0xff);   // nobody else's bytes
        CHECK_EQ(vkn_pool_resolve(v[i]->cpu + 64, 64, &b, &off), 0); CHECK(b == v[i]->buf); CHECK_EQ(off, v[i]->buf_off + 64);
    }
    vkn_pool_stats st; vkn_pool_stats_get(&st);
    CHECK_EQ(st.live[0] + st.live[1] + st.live[2] + st.live[3], N); CHECK_EQ(st.bytes[0] + st.bytes[1] + st.bytes[2] + st.bytes[3], total); CHECK_EQ(st.allocs, N);
    uint8_t *vc[N]; for (int i = 0; i < N; i++) vc[i] = v[i]->cpu;
    for (int i = 0; i < N; i += 2) vkn_pool_release(v[i]);
    for (int i = 0; i < N; i++) CHECK((vkn_pool_find(vc[i], 1) != NULL) == (i & 1));
    for (int i = 1; i < N; i += 2) vkn_pool_release(v[i]);
    vkn_pool_collect(0);
    CHECK_EQ(vkn_pool_count(), 0); CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0);
    // the address limit and the allocation limit
    vkn_pool_cfg c = cfg_of(VKN_FAM_ADRENO, 0); c.addr_bits = 16;
    CHECK_EQ(vkn_pool_init(&c), 0);
    CHECK(vkn_pool_create(4096, 0, VKN_PU_STREAM, 1, &why) == NULL && why && strstr(why, "address limit"));
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0);   // nothing left behind
    c.addr_bits = 40; c.max_allocs = 2; CHECK_EQ(vkn_pool_init(&c), 0);
    vkn_pool *a1 = vkn_pool_create(4096, 0, VKN_PU_STREAM, 1, &why), *a2 = vkn_pool_create(4096, 0, VKN_PU_STREAM, 2, &why);
    CHECK(a1 && a2 && vkn_pool_create(4096, 0, VKN_PU_STREAM, 3, &why) == NULL && strstr(why, "allocation count"));
    vkn_pool_release(a1); vkn_pool_collect(0);
    vkn_pool *a3 = vkn_pool_create(4096, 0, VKN_PU_STREAM, 3, &why); CHECK(a3 != NULL);
    vkn_pool_release(a2); vkn_pool_release(a3); vkn_pool_collect(0);
    CHECK(vkn_pool_create(0, 0, VKN_PU_STREAM, 3, &why) == NULL);
    CHECK(vkn_pool_create(4096, 0, 7, 3, &why) == NULL);
    c.max_allocs = 0; CHECK_EQ(vkn_pool_init(&c), 0);
    vkn_pool_stats_get(&st); CHECK(st.refused >= 2); CHECK_EQ(st.borrowed_live, 0);
}

// ================================================================================================================ flush
static void test_flush(void) {
    const VkMemoryPropertyFlags nc[3] = {DL, HV | CA, HV | HC | DL};   // the signalled use gets cached non-coherent memory
    set_mock_types(3, nc);
    vkn_pool_cfg c = cfg_of(VKN_FAM_MALI, 2);
    CHECK_EQ(vkn_pool_init(&c), 0);
    CHECK_EQ(vkn_pool_use_type(VKN_PU_SIGNALLED), 1); CHECK_EQ(vkn_pool_use_coherent(VKN_PU_SIGNALLED), 0);
    CHECK_EQ(vkn_pool_use_type(VKN_PU_STREAM), 2); CHECK_EQ(vkn_pool_use_coherent(VKN_PU_STREAM), 1);
    const char *why;
    vkn_pool *s = vkn_pool_create(65536, 0, VKN_PU_SIGNALLED, 1, &why), *t = vkn_pool_create(65536, 0, VKN_PU_STREAM, 2, &why);
    CHECK(s && t && !s->coherent && t->coherent);
    if (!s || !t) return;
    const int f0 = mk_flushes;
    vkn_pool_flush(t, 0, 100); CHECK_EQ(mk_flushes, f0);          // coherent: nothing
    vkn_pool_flush(s, 100, 10); CHECK_EQ(mk_flushes, f0 + 1);
    vkn_pool_flush(s, 65000, 10000); CHECK_EQ(mk_flushes, f0 + 2); // clamped to the pool (the mock checks the range)
    vkn_pool_flush(s, 70000, 1); vkn_pool_flush(s, 0, 0); vkn_pool_flush(NULL, 0, 1); CHECK_EQ(mk_flushes, f0 + 2);
    vkn_pool_stats st; vkn_pool_stats_get(&st); CHECK(st.flushes >= 2 && st.flush_calls >= 6);
    vkn_pool_release(s); vkn_pool_release(t); vkn_pool_collect(0);
    default_mock_types();
    c = cfg_of(VKN_FAM_ADRENO, 1); CHECK_EQ(vkn_pool_init(&c), 0);
}

// ================================================================================================================ vpool
static void test_vpool(void) {
    const char *why; vkn_pool *a = vkn_pool_create(1 << 20, 0, VKN_PU_STREAM, 1, &why), *b = vkn_pool_create(1 << 20, 0, VKN_PU_STREAM, 2, &why);
    static uint8_t host[1 << 16] __attribute__((aligned(4096)));
    vkn_pool *w = vkn_pool_wrap(host, sizeof host, 3);
    CHECK(a && b && w); if (!a || !b || !w) return;
    vkn_vpool *v = vkn_vpool_create(64ull << 20, 0x55);
    CHECK(v && vkn_vpool_size(v) == 64ull << 20 && vkn_vpool_tag(v) == 0x55);
    vkn_pool *p; uint64_t po, run;
    CHECK_EQ(vkn_vpool_resolve(v, 0, 4096, &p, &po, &run), 0); CHECK(p == NULL); CHECK_EQ(run, 4096);   // never mapped
    CHECK_EQ(vkn_vpool_map(v, 0, a, 8192, 3 * 4096), 0);
    CHECK_EQ(vkn_vpool_resolve(v, 0, 3 * 4096, &p, &po, &run), 1); CHECK(p == a); CHECK_EQ(po, 8192); CHECK_EQ(run, 3 * 4096);
    CHECK_EQ(vkn_vpool_resolve(v, 4096 + 100, 100, &p, &po, &run), 1); CHECK_EQ(po, 12288 + 100); CHECK_EQ(run, 100);
    CHECK_EQ(vkn_vpool_map(v, 3 * 4096, b, 0, 4096), 0);   // next page from another pool: a split
    CHECK_EQ(vkn_vpool_resolve(v, 4096, 3 * 4096, &p, &po, &run), 1); CHECK(p == a); CHECK_EQ(run, 2 * 4096);
    CHECK_EQ(vkn_vpool_resolve(v, 3 * 4096 + 8, 8, &p, &po, &run), 1); CHECK(p == b); CHECK_EQ(po, 8);
    CHECK_EQ(vkn_vpool_map(v, 4 * 4096, a, 0, 4096), 0);   // same pool, not the next physical page: a split too
    CHECK_EQ(vkn_vpool_resolve(v, 3 * 4096, 2 * 4096, &p, &po, &run), 1); CHECK(p == b); CHECK_EQ(run, 4096);
    CHECK_EQ(vkn_vpool_map(v, 1 << 20, w, 4096, 2 * 4096), 0);   // a wrapped (engine) physical pool
    CHECK_EQ(vkn_vpool_resolve(v, (1 << 20) + 4096, 4096, &p, &po, &run), 1); CHECK(p == w); CHECK_EQ(po, 8192);
    // the unmapped run between pieces: up to the next mapped page
    CHECK_EQ(vkn_vpool_resolve(v, 5 * 4096, 1 << 20, &p, &po, &run), 0); CHECK_EQ(run, (1 << 20) - 5 * 4096);
    CHECK_EQ(vkn_vpool_map(v, 4096, NULL, 0, 4096), 0);   // unmap the middle page
    CHECK_EQ(vkn_vpool_resolve(v, 0, 3 * 4096, &p, &po, &run), 1); CHECK_EQ(run, 4096);
    CHECK_EQ(vkn_vpool_resolve(v, 4096, 4096, &p, &po, &run), 0); CHECK_EQ(run, 4096);
    CHECK_EQ(vkn_vpool_map(v, 40ull << 20, NULL, 0, 1 << 20), 0);   // unmapping pages never mapped (no leaf): fine
    // refusals: nothing changes
    CHECK_EQ(vkn_vpool_map(v, 100, a, 0, 4096), -1); CHECK_EQ(vkn_vpool_map(v, 0, a, 100, 4096), -1); CHECK_EQ(vkn_vpool_map(v, 0, a, 0, 100), -1);
    CHECK_EQ(vkn_vpool_map(v, (64ull << 20) - 4096, a, 0, 8192), -1); CHECK_EQ(vkn_vpool_map(v, 0, a, (1 << 20) - 4096, 8192), -1);
    CHECK_EQ(vkn_vpool_map(v, 0, a, 0, 0), -1); CHECK_EQ(vkn_vpool_map(NULL, 0, a, 0, 4096), -1);
    CHECK_EQ(vkn_vpool_resolve(v, 0, 3 * 4096, &p, &po, &run), 1); CHECK(p == a); CHECK_EQ(po, 8192);
    CHECK_EQ(vkn_vpool_resolve(v, 64ull << 20, 1, &p, &po, &run), -1); CHECK_EQ(vkn_vpool_resolve(v, 0, 0, &p, &po, &run), -1);
    CHECK_EQ(vkn_vpool_resolve(v, (64ull << 20) - 1, 2, &p, &po, &run), -1);
    // a physical pool that dies while mapped: its pages resolve as stale-unmapped; a dead pool cannot be mapped
    vkn_pool_stats s0; vkn_pool_stats_get(&s0);
    vkn_pool_set_grace_ms(60000);   // (the pool struct stays readable: the slot check refuses it)
    vkn_pool_release(b);
    CHECK_EQ(vkn_vpool_resolve(v, 3 * 4096, 4096, &p, &po, &run), 0); CHECK(p == NULL);
    vkn_pool_stats s1; vkn_pool_stats_get(&s1); CHECK_EQ(s1.vresolve_stale, s0.vresolve_stale + 1);
    CHECK_EQ(vkn_vpool_map(v, 8 * 4096, b, 0, 4096), -1);
    vkn_pool_collect(1); vkn_pool_set_grace_ms(0);
    // a 64 GB virtual pool mapped at its very end
    vkn_vpool *big = vkn_vpool_create(64ull << 30, 1);
    CHECK(big != NULL);
    CHECK_EQ(vkn_vpool_map(big, (64ull << 30) - 8192, a, 0, 8192), 0);
    CHECK_EQ(vkn_vpool_resolve(big, (64ull << 30) - 8192, 8192, &p, &po, &run), 1); CHECK(p == a); CHECK_EQ(run, 8192);
    CHECK_EQ(vkn_vpool_resolve(big, 0, 1 << 20, &p, &po, &run), 0); CHECK_EQ(run, 1 << 20);
    vkn_pool_stats_get(&s1); CHECK_EQ(s1.vpools, s0.vpools + 1); CHECK(s1.vpages_live >= 2 + 4);
    vkn_vpool_destroy(big); vkn_vpool_destroy(v); vkn_vpool_destroy(NULL);
    vkn_pool_stats_get(&s1); CHECK_EQ(s1.vpages_live, 0); CHECK_EQ(s1.vpools, s0.vpools - 1);
    CHECK(vkn_vpool_create(0, 0) == NULL);
    vkn_pool_release(a); vkn_pool_release(w); vkn_pool_collect(0);
}

// [3.14б 27.11] the run tables (vkn_vpool_run_full) against the walk without limit (vkn_vpool_run): every page of a map with runs of one pool,
// pool changes, a page not the next, a gap, a wrapped pool; then after a remap and after a pool died (the table built again, the same answers)
static void vrt_compare(vkn_vpool *v, uint64_t npg, int *bad) {
    for (uint64_t pg = 0; pg < npg; pg++) {
        vkn_pool *p1 = NULL, *p2 = NULL; uint64_t o1 = 0, o2 = 0, l1 = 0, h1 = 0, l2 = 0, h2 = 0; int ex = 0;
        const uint64_t voff = (pg << 12) + (pg * 40) % 4096;
        const int r1 = vkn_vpool_run_full(v, voff, &p1, &o1, &l1, &h1), r2 = vkn_vpool_run(v, voff, 1ull << 40, 1ull << 40, &p2, &o2, &l2, &h2, &ex);
        int ok = r1 == r2;
        if (ok && r1 == 1) ok = l1 == l2 && h1 == h2 && ex && p1->buf == p2->buf && p1->buf_off + o1 == p2->buf_off + o2;   // (the same byte of the same buffer)
        if (!ok && (*bad)++ < 4) printf("  run table at page %llu: %d [%llx %llx) vs walk %d [%llx %llx)\n", (unsigned long long)pg, r1, (unsigned long long)l1, (unsigned long long)h1, r2, (unsigned long long)l2, (unsigned long long)h2);
    }
}
static void test_vpool_runs(void) {
    const char *why; vkn_pool *a = vkn_pool_create(1 << 20, 0, VKN_PU_STREAM, 11, &why), *b = vkn_pool_create(1 << 20, 0, VKN_PU_STREAM, 12, &why);
    static uint8_t host[1 << 16] __attribute__((aligned(4096)));
    vkn_pool *w = vkn_pool_wrap(host, sizeof host, 13);
    CHECK(a && b && w); if (!a || !b || !w) return;
    vkn_vpool *v = vkn_vpool_create(16ull << 20, 0x66); CHECK(v != NULL); if (!v) return;
    CHECK_EQ(vkn_vpool_map(v, 0, a, 0, 64 * 4096), 0);                  // a run of 64 pages
    CHECK_EQ(vkn_vpool_map(v, 64 * 4096, b, 4096, 8 * 4096), 0);         // another pool right after
    CHECK_EQ(vkn_vpool_map(v, 72 * 4096, b, 20 * 4096, 4 * 4096), 0);    // the same pool, not the next page
    CHECK_EQ(vkn_vpool_map(v, 80 * 4096, a, 100 * 4096, 30 * 4096), 0);  // after a gap of 4 pages
    CHECK_EQ(vkn_vpool_map(v, 110 * 4096, w, 0, 16 * 4096), 0);          // a wrapped pool
    CHECK_EQ(vkn_vpool_map(v, (2ull << 20) - 4096, a, 200 * 4096, 2 * 4096), 0);   // over a leaf boundary (512 pages)
    vkn_pool_stats s0; vkn_pool_stats_get(&s0);
    int bad = 0; vrt_compare(v, 1024, &bad);
    vkn_pool *p = NULL; uint64_t po, lo, hi;
    CHECK_EQ(vkn_vpool_run_full(v, 10 * 4096 + 5, &p, &po, &lo, &hi), 1); CHECK(p == a && po == 10 * 4096 + 5 && lo == 0 && hi == 64 * 4096);
    CHECK_EQ(vkn_vpool_run_full(v, 76 * 4096, &p, &po, &lo, &hi), 0);   // the gap
    CHECK_EQ(vkn_vpool_run_full(v, 16ull << 20, &p, &po, &lo, &hi), -1);
    vkn_pool_stats s1; vkn_pool_stats_get(&s1); CHECK_EQ(s1.vtab_builds - s0.vtab_builds, 1);   // one table for all of them
    CHECK_EQ(vkn_vpool_map(v, 20 * 4096, NULL, 0, 2 * 4096), 0);         // a remap: built again
    vrt_compare(v, 1024, &bad);
    vkn_pool_set_grace_ms(60000); vkn_pool_release(b);                   // a pool gone: its pages are no run any more
    vrt_compare(v, 1024, &bad);
    CHECK_EQ(vkn_vpool_run_full(v, 66 * 4096, &p, &po, &lo, &hi), 0);
    vkn_vpool_set_join(0); vrt_compare(v, 1024, &bad); vkn_vpool_set_join(1);
    vkn_pool_stats_get(&s1); CHECK_EQ(s1.vtab_builds - s0.vtab_builds, 4);
    CHECK_EQ(bad, 0);
    vkn_vpool_destroy(v); vkn_pool_collect(1); vkn_pool_set_grace_ms(0);
    vkn_pool_release(a); vkn_pool_release(w); vkn_pool_collect(0);
    printf("vpool runs [3.14б]: the run table answers every page as the walk without limit does (remap, pool gone, join off included), %llu tables\n", (unsigned long long)(s1.vtab_builds - s0.vtab_builds));
}

// ================================================================================================================ threads
static vkn_pool *volatile g_shared[16];
static int g_stop;
static void *creator(void *arg) {
    const int id = (int)(intptr_t)arg; const char *why;
    for (int r = 0; r < 200; r++) {
        vkn_pool *p = vkn_pool_create(4096u * (1 + (unsigned)(r % 5)), 0, r % 4, (uint64_t)(id * 1000 + r), &why);
        if (!p) { CHECK(p != NULL); continue; }
        memset(p->cpu, id, 64);
        CHECK(vkn_pool_find(p->cpu, 64) == p);
        VkDeviceMemory m; uint64_t mo; uint32_t mt;
        if (r % 3 == 0 && vkn_pool_borrow(p->cpu, 8, &m, &mo, &mt)) { vkn_pool_release(p); vkn_pool_unborrow(m); }
        else vkn_pool_release(p);
        if (r % 16 == 0) vkn_pool_collect(0);
    }
    return NULL;
}
static void *reader(void *arg) {
    (void)arg; uint64_t hits = 0;
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 16; i++) {
            vkn_pool *p = __atomic_load_n(&g_shared[i], __ATOMIC_ACQUIRE); if (!p) continue;
            VkBuffer b; uint64_t off;
            if (vkn_pool_find(p->cpu, 1) == p && !vkn_pool_resolve(p->cpu + 8, 8, &b, &off)) hits += b == p->buf && off == p->buf_off + 8;
        }
        vkn_pool_find((void *)(uintptr_t)0x1000, 1);
    }
    CHECK(hits > 0);
    return NULL;
}
static vkn_vpool *g_tv; static vkn_pool *g_tphys;
static void *mapper(void *arg) {
    const int id = (int)(intptr_t)arg;
    int bad = 0;
    for (int r = 0; r < 2000; r++) { const uint64_t pg = (uint64_t)(id * 64 + r % 64) * 4096; bad += vkn_vpool_map(g_tv, pg, r & 1 ? NULL : g_tphys, (uint64_t)(r % 16) * 4096, 4096) != 0; }
    CHECK_EQ(bad, 0);
    return NULL;
}
static void *vreader(void *arg) {
    (void)arg; uint64_t bad = 0, n = 0;
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) for (uint64_t pg = 0; pg < 255; pg += 3, n++) {
        vkn_pool *p; uint64_t po, run;
        const int r = vkn_vpool_resolve(g_tv, pg * 4096, 8192, &p, &po, &run);
        bad += !(r == 0 || (r == 1 && p == g_tphys && po < 16 * 4096 && run >= 1));
    }
    CHECK_EQ(bad, 0); CHECK(n > 0);
    return NULL;
}
static void test_threads(void) {
    const char *why; const uint64_t mem0 = mk_live(MK_MEMORY);
    vkn_pool_set_grace_ms(500);   // readers may still be inside an old lookup snapshot when a creator collects
    for (int i = 0; i < 16; i++) g_shared[i] = vkn_pool_create(65536, 0, VKN_PU_STREAM, 500u + (unsigned)i, &why);
    g_tphys = vkn_pool_create(16 * 4096, 0, VKN_PU_STREAM, 900, &why); g_tv = vkn_vpool_create(1 << 20, 1);
    pthread_t t[10];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, creator, (void *)(intptr_t)i);
    for (int i = 4; i < 6; i++) pthread_create(&t[i], NULL, reader, NULL);
    for (int i = 6; i < 8; i++) pthread_create(&t[i], NULL, mapper, (void *)(intptr_t)(i - 6));
    for (int i = 8; i < 10; i++) pthread_create(&t[i], NULL, vreader, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    for (int i = 6; i < 8; i++) pthread_join(t[i], NULL);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    for (int i = 4; i < 6; i++) pthread_join(t[i], NULL);
    for (int i = 8; i < 10; i++) pthread_join(t[i], NULL);
    for (int i = 0; i < 16; i++) { vkn_pool_release(g_shared[i]); g_shared[i] = NULL; }
    vkn_pool_release(g_tphys); vkn_vpool_destroy(g_tv);
    vkn_pool_collect(1); vkn_pool_set_grace_ms(0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(vkn_pool_count(), 0);
    vkn_pool_stats st; vkn_pool_stats_get(&st); CHECK_EQ(st.borrowed_live, 0); CHECK_EQ(st.pending, 0);
}

// ================================================================================================================ placed (pool fix 2)
static uint8_t *g_arena; static int g_takes, g_gives; static uint64_t g_take_bytes, g_take_align; static uintptr_t g_take_at;
static void *t_take(void *ctx, uint64_t bytes, uint64_t align) { (void)ctx; g_takes++; g_take_bytes = bytes; g_take_align = align; return (void *)g_take_at; }
static void t_give(void *ctx, void *at) { (void)ctx; g_gives++; CHECK(at == (void *)g_take_at); }
static void test_placed(void) {
    const char *why = NULL; vkn_pool_cfg c = cfg_of(VKN_FAM_ADRENO, 0); vkn_pool_stats st;
    vkn_pool_set_grace_ms(0);
    // the device has no extension (no entry points): off, a reason, nothing taken
    c.placed = 1; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_placed_on(), 0);
    CHECK(vkn_pool_create_placed(8192, 4096, VKN_PU_STREAM, 1, t_take, t_give, NULL, &why) == NULL && why && strstr(why, "off")); CHECK_EQ(g_takes, 0);
    // a "driver" mapping more than the allocation's pages: the probe refuses (nothing left behind)
    const uint64_t mem0 = mk_live(MK_MEMORY), buf0 = mk_live(MK_BUFFER);
    mk_placed_ext = 1; mk_placed_extra = 65536; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_placed_on(), 0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0);
    mk_placed_extra = 0; c.placed = 0; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_placed_on(), 0);   // the owner says no
    c.placed = 1; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_placed_on(), 1);
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0); CHECK(mk_placed_maps >= 7); CHECK_EQ(mk_placed_unmaps, mk_placed_maps);
    // the owner's memory: 64 pages with a pattern; the pool goes 3 pages in
#ifdef MAP_32BIT   // below 2^40 (the limit the pools keep), as the mock's memory
    g_arena = (uint8_t *)mmap(NULL, 64 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
#else
    g_arena = (uint8_t *)mmap(NULL, 64 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    CHECK(g_arena != MAP_FAILED); if (g_arena == MAP_FAILED) return;
    memset(g_arena, 0x5a, 64 * 4096); g_take_at = (uintptr_t)g_arena + 3 * 4096;
    vkn_pool *p = vkn_pool_create_placed(10000, 4096, VKN_PU_STREAM, 11, t_take, t_give, NULL, &why);
    CHECK(p && !why); if (!p) { printf("placed: refused: %s\n", why ? why : "-"); return; }
    CHECK(p->cpu == g_arena + 3 * 4096); CHECK_EQ(p->size, 12288); CHECK_EQ(p->placed, 1); CHECK_EQ(p->room, 12288); CHECK_EQ(g_take_bytes, 12288); CHECK_EQ(g_take_align, 4096);
    CHECK_EQ(p->tag, 11); CHECK(p->buf && p->mem && !p->wrapped); CHECK_EQ(p->mem_off, 0); CHECK_EQ(p->buf_off, 0); CHECK_EQ(g_gives, 0);
    CHECK_EQ(p->cpu[0], 0); CHECK_EQ(p->cpu[12287], 0);                     // our (zeroed) memory under the owner's address
    CHECK_EQ(g_arena[3 * 4096 - 1], 0x5a); CHECK_EQ(g_arena[6 * 4096], 0x5a);   // neighbours untouched
    p->cpu[5] = 7; p->cpu[12287] = 8;
    CHECK(vkn_pool_find(p->cpu + 100, 1) == p); CHECK(vkn_pool_find(p->cpu, 12288) == p); CHECK(vkn_pool_find(p->cpu + 12288, 1) == NULL);
    VkBuffer b; uint64_t off; CHECK_EQ(vkn_pool_resolve(p->cpu + 64, 64, &b, &off), 0); CHECK(b == p->buf); CHECK_EQ(off, 64);
    VkDeviceMemory mem; uint64_t mo; uint32_t mt; CHECK_EQ(vkn_pool_borrow(p->cpu + 4096, 16, &mem, &mo, &mt), 1); CHECK(mem == p->mem); CHECK_EQ(mo, 4096); vkn_pool_unborrow(mem);
    vkn_pool_stats_get(&st); CHECK_EQ(st.placed_live, 1); CHECK_EQ(st.placed, 1);
    // release: the mapping goes at once (private zero pages back under the address), the memory after the grace, the owner's pages untouched
    vkn_pool_set_grace_ms(60000);
    uint8_t *pc = p->cpu; vkn_pool_release(p);
    CHECK(vkn_pool_find(pc, 1) == NULL); CHECK_EQ(pc[5], 0); CHECK_EQ(pc[12287], 0); pc[5] = 9; CHECK_EQ(pc[5], 9);
    CHECK_EQ(g_arena[3 * 4096 - 1], 0x5a); CHECK_EQ(g_arena[6 * 4096], 0x5a);
    vkn_pool_collect(0); CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    vkn_pool_collect(1); CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0);
    CHECK_EQ(pc[5], 9); CHECK_EQ(g_arena[6 * 4096], 0x5a);                  // freeing the memory left the owner's pages alone
    vkn_pool_stats_get(&st); CHECK_EQ(st.placed_live, 0); CHECK_EQ(st.unplaced, 1);
    vkn_pool_set_grace_ms(0);
    // a 64 KB alignment is passed to the owner; a released pool's address can carry the next pool
    vkn_pool *q = vkn_pool_create_placed(65536, 65536, VKN_PU_READBACK, 12, t_take, t_give, NULL, &why);
    CHECK(q && q->cpu == pc && q->room == 65536); CHECK_EQ(g_take_align, 65536); CHECK_EQ(q->cpu[5], 0);
    if (q) { vkn_pool_release(q); vkn_pool_collect(0); }
    // refusals give the address back and leave the owner's bytes alone
    memset(g_arena, 0x5a, 64 * 4096); const int gives0 = g_gives;
    g_take_at = 0; CHECK(vkn_pool_create_placed(8192, 4096, VKN_PU_STREAM, 13, t_take, t_give, NULL, &why) == NULL && strstr(why, "no address")); CHECK_EQ(g_gives, gives0);
    g_take_at = (uintptr_t)g_arena + 100; CHECK(vkn_pool_create_placed(8192, 4096, VKN_PU_STREAM, 13, t_take, t_give, NULL, &why) == NULL && strstr(why, "not page aligned")); CHECK_EQ(g_gives, gives0 + 1);
    g_take_at = (uintptr_t)g_arena + 8 * 4096; mk_fail_alloc = 1;
    CHECK(vkn_pool_create_placed(8192, 4096, VKN_PU_STREAM, 13, t_take, t_give, NULL, &why) == NULL && strstr(why, "allocation failed")); CHECK_EQ(g_gives, gives0 + 2);
    CHECK_EQ(g_arena[8 * 4096], 0x5a); CHECK_EQ(g_arena[9 * 4096 + 4095], 0x5a);
    c.addr_bits = 16; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_placed_on(), 1);
    CHECK(vkn_pool_create_placed(8192, 4096, VKN_PU_STREAM, 13, t_take, t_give, NULL, &why) == NULL && strstr(why, "address limit")); CHECK_EQ(g_gives, gives0 + 3);
    CHECK_EQ(g_arena[8 * 4096], 0x5a);
    c.addr_bits = 40; CHECK_EQ(vkn_pool_init(&c), 0);
    CHECK_EQ(mk_live(MK_MEMORY), mem0); CHECK_EQ(mk_live(MK_BUFFER), buf0); CHECK_EQ(vkn_pool_count(), 0);
    vkn_pool_stats_get(&st); CHECK(st.place_refused >= 4);
    munmap(g_arena, 64 * 4096); mk_placed_ext = 0;
    c.placed = 0; CHECK_EQ(vkn_pool_init(&c), 0);
}

// [pool fix 2, bisect] exportable memory (the mock ignores the chain: the pools still work) and lend 2 (vkn_pool_zc_skip)
static void test_bisect(void) {
    const char *why = NULL; vkn_pool_cfg c = cfg_of(VKN_FAM_ADRENO, 1); c.export_dmabuf = 1;
    CHECK_EQ(vkn_pool_init(&c), 0);
    vkn_pool *p = vkn_pool_create(8192, 0, VKN_PU_STREAM, 21, &why); CHECK(p != NULL); if (!p) return;
    static uint8_t host[4096] __attribute__((aligned(4096))); vkn_pool *w = vkn_pool_wrap(host, sizeof host, 22);
    VkDeviceMemory mem; uint64_t mo; uint32_t mt;
    CHECK_EQ(vkn_pool_zc_skip(p->cpu, 16), 0); CHECK_EQ(vkn_pool_borrow(p->cpu, 16, &mem, &mo, &mt), 1); vkn_pool_unborrow(mem);   // lend 1: lent, not skipped
    vkn_pool_set_lend(2);
    CHECK_EQ(vkn_pool_zc_skip(p->cpu, 16), 1); CHECK_EQ(vkn_pool_zc_skip(p->cpu + 8190, 16), 0); CHECK_EQ(vkn_pool_zc_skip(host, 16), 0);
    CHECK_EQ(vkn_pool_borrow(p->cpu, 16, &mem, &mo, &mt), 0);
    vkn_pool_set_lend(0); CHECK_EQ(vkn_pool_zc_skip(p->cpu, 16), 0); CHECK_EQ(vkn_pool_borrow(p->cpu, 16, &mem, &mo, &mt), 0);
    vkn_pool_set_lend(1);
    vkn_pool_release(p); vkn_pool_release(w); vkn_pool_collect(1);
    c.export_dmabuf = 0; CHECK_EQ(vkn_pool_init(&c), 0);
}

// ================================================================================================================ [2.11] second buffer
// vkn_pool_st.c on the mock: its compute shader is run on the CPU by the mock (mk_cs_exec), mk_alias_stale models KB ADR-09 (the "GPU" reads
// zeros through a second buffer over the memory; 2 = only on memory not allocated exportable).
static void test_alias(void) {
    default_mock_types();
    mk_exec_xfer = 1; mk_gpu_stale = 0; mk_alias_stale = 0;
    const char *why = NULL; const int runs0 = mk_cs_runs, s0 = mk_submits;
    CHECK_EQ(vkn_pool_selftest_type(1, 2, 40, &why), 0);   // copy / fill + the second buffer: passes
    CHECK(mk_cs_runs >= runs0 + 4 && mk_submits >= s0 + 2 + 4);   // 4 rounds, each one dispatch (+ the 2 copy / fill rounds)
    // a GPU that misses CPU writes through a SECOND buffer only: the 1.3 test (own buffer) passes, the 2.11 test fails and names it
    mk_alias_stale = 1;
    CHECK_EQ(vkn_pool_selftest_type(1, 1, 40, &why), 0);
    why = NULL; CHECK(vkn_pool_selftest_type(1, 2, 40, &why) != 0 && why && strstr(why, "SECOND"));
    if (why) printf("  second-buffer failure as reported: %s\n", why);
    mk_alias_stale = 3;   // copies through the second buffer fine, shader reads stale: the uniform / storage part names it
    why = NULL; CHECK(vkn_pool_selftest_type(1, 2, 40, &why) != 0 && why && strstr(why, "uniform block read through the SECOND"));
    mk_alias_stale = 1;
    // the init: every host-visible type fails with selftest 3 -> those uses off, the failed types reported
    vkn_pool_cfg c = cfg_of(VKN_FAM_ADRENO, 3);
    CHECK(vkn_pool_init(&c) != 0);
    CHECK_EQ(vkn_pool_failed_types(), 0x6);   // types 1 and 2 (host-visible) dropped
    for (int u = 0; u < VKN_PU_N; u++) CHECK_EQ(vkn_pool_use_type(u), -1);
    c.selftest = 2; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_failed_types(), 0);   // (the copy-only test cannot see it)
    // the squares class: stale only on the driver's own memory; exportable memory passes
    mk_alias_stale = 2; c.selftest = 3;
    c.export_dmabuf = 0; CHECK(vkn_pool_init(&c) != 0); CHECK_EQ(vkn_pool_failed_types(), 0x6); CHECK_EQ(vkn_pool_export_on(), 0);
    c.export_dmabuf = 1; CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_failed_types(), 0); CHECK_EQ(vkn_pool_export_on(), 1);
    uint32_t runs = 0, own = 0; vkn_pool_alias_counts(&runs, &own); CHECK(runs >= 2 && own == 0);
    CHECK_EQ(vkn_pool_use_type(VKN_PU_STREAM), 1);
    // Mali with the second-buffer test on a sound GPU: stream keeps its write-combined type 2
    mk_alias_stale = 0; c.export_dmabuf = 0; c.family = VKN_FAM_MALI;
    CHECK_EQ(vkn_pool_init(&c), 0); CHECK_EQ(vkn_pool_use_type(VKN_PU_STREAM), 2);
    mk_gpu_stale = 0; mk_alias_stale = 0; c.family = VKN_FAM_ADRENO; c.selftest = 2; CHECK_EQ(vkn_pool_init(&c), 0);
    // the spirv words the mock knows the shader by
    size_t n = 0; const uint32_t *w = vkn_pool_st_spv(&n); CHECK(w && n > 100 && w[0] == 0x07230203u);
}

// ================================================================================================================ [5.5f.7] oom
static void test_oom(void) {
    static uint8_t h1[8192] __attribute__((aligned(4096))), h2[8192] __attribute__((aligned(4096))), h3[8192] __attribute__((aligned(4096)));
    vkn_pool_set_grace_ms(0);
    const int n0 = vkn_pool_count();
    vkn_pool *a = vkn_pool_wrap(h1, sizeof h1, 501), *b = vkn_pool_wrap(h2, sizeof h2, 502);
    CHECK(a && b); if (!a || !b) return;
    CHECK(vkn_pool_find(h1 + 8, 8) == a); CHECK(vkn_pool_find(h2 + 8, 8) == b);
    // the release while no snapshot can be allocated
    const uint64_t g0 = vkn_pool_map_gen();
    fa_arm(1, 0); vkn_pool_release(a); const uint64_t nf = fa_failed(); fa_disarm();
    CHECK(nf >= 1);                                   // (the snapshot's allocation was tried and failed)
    CHECK(vkn_pool_map_gen() != g0);                  // cached lookups see a change
    CHECK(vkn_pool_find(h1 + 8, 8) == NULL);          // out of what the readers see at once
    CHECK(vkn_pool_find(h2 + 8, 8) == b);             // the others stay
    vkn_pool_collect(0);                              // the grace (0) passed: a freed
    CHECK(vkn_pool_find(h1 + 8, 8) == NULL); CHECK(vkn_pool_find(h1, sizeof h1) == NULL);
    VkBuffer bb; uint64_t bo; CHECK_EQ(vkn_pool_resolve(h1, 16, &bb, &bo), -1);
    CHECK_EQ(vkn_pool_count(), n0 + 1);
    // a pool made while no snapshot can be had: refused, nothing left (k-th allocation of the wrap: 1 the pool, then the table / snapshot)
    fa_count(); vkn_pool *t = vkn_pool_wrap(h3, sizeof h3, 503); const uint64_t calls = fa_calls(); fa_disarm();
    CHECK(t && calls >= 2); if (t) { vkn_pool_release(t); vkn_pool_collect(0); }
    for (uint64_t k = 1; k <= calls; k++) {
        fa_arm(k, 1); vkn_pool *u = vkn_pool_wrap(h3, sizeof h3, 504); fa_disarm();
        CHECK(u == NULL); CHECK(vkn_pool_find(h3 + 8, 8) == NULL); CHECK_EQ(vkn_pool_count(), n0 + 1);
        if (u) { vkn_pool_release(u); vkn_pool_collect(0); }
    }
    vkn_pool *c = vkn_pool_wrap(h1, sizeof h1, 505); CHECK(c && vkn_pool_find(h1 + 8, 8) == c);   // (the range again, a new pool)
    vkn_pool_release(b); if (c) vkn_pool_release(c); vkn_pool_collect(0);
    CHECK_EQ(vkn_pool_count(), n0); CHECK(vkn_pool_find(h2, 8) == NULL);
    printf("oom: a release without a snapshot hides the pool at once (%llu allocation(s) failed), a make without one is refused (%llu ways)\n",
           (unsigned long long)nf, (unsigned long long)calls);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_ALONGSIDE);
    test_pick();
    test_init();
    test_pools();
    test_flush();
    test_vpool();
    test_vpool_runs();   // [3.14б]
    test_threads();
    test_placed();   // [pool fix 2]
    test_bisect();   // [pool fix 2, bisect]
    test_alias();    // [2.11] the second-buffer self-test
    test_oom();      // [5.5f.7]
    vkn_pool_collect(1);
    vkn_retire_all();
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("vkn_pool_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_pool_test: %d checks passed\n", g_checks);
    return 0;
}
