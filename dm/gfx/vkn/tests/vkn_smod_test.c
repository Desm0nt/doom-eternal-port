// [ETERNAL route B 1.3 27.11] Host test of dm/gfx/vkn/vkn_smod.c (the shader-module store) with vkn_heap.c's modules on the mock:
//   registry  the live bytes of real modules (made / destroyed), the made total stays;
//   keep1     DM_VK_NATIVE_SPV_KEEP=1: no tokens (adopt says no: the caller keeps its module);
//   held      =0 with room: a token, its real module held; acquire gives the real one, no regen;
//   drop      budget 0: the real module goes at once (the mock's module count), acquire makes it again through the owner's regen (the same
//             words: hash equal), release drops it again; a regen giving other words: counted as differing, the new module used;
//   lru       a budget of two modules: the least recently used goes; a pinned one stays over the budget until released;
//   verify    =2: every acquire makes the modules again and compares; the kept one used, the copy destroyed;
//   fail      a regen that fails: acquire -1, nothing pinned after;
//   destroy   destroying a token destroys its real module; the registry ends empty;
//   threads   4 builders acquiring / releasing tokens under a small budget while the regen makes modules (TSan build).
// Ends with "vkn_smod_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_heap.h"
#include "../vkn_smod.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

typedef struct { uint32_t w[16]; VkShaderModule tok; int calls, other, fail; } owner;   // a "program": its words, its token
static int regen(void *ctx) {
    owner *o = (owner *)ctx;
    __atomic_add_fetch(&o->calls, 1, __ATOMIC_RELAXED);
    if (o->fail) return -5;
    uint32_t w[16]; memcpy(w, o->w, sizeof w); if (o->other) w[10] ^= 0x55;
    const VkShaderModule m = vkn_module_create(w, 16);
    return m && vkn_smod_refill(o->tok, m) >= 0 ? 0 : -1;
}
static void owner_init(owner *o, uint32_t seed) {
    memset(o, 0, sizeof *o);
    o->w[0] = 0x07230203u; o->w[1] = 0x10000; o->w[3] = 16; for (int i = 5; i < 16; i++) o->w[i] = seed * 7919u + (uint32_t)i;
}
static VkShaderModule owner_token(owner *o) {
    const VkShaderModule m = vkn_module_create(o->w, 16);
    CHECK(m != VK_NULL_HANDLE);
    o->tok = vkn_smod_adopt(m, regen, o);
    return o->tok ? o->tok : m;
}
static vkn_smod_stats S(void) { vkn_smod_stats s; vkn_smod_stats_get(&s); return s; }

static void test_registry_keep1(void) {
    vkn_smod_test_set(1, 32 << 20);
    owner a; owner_init(&a, 1);
    const VkShaderModule m = vkn_module_create(a.w, 16);
    CHECK_EQ(S().live, 1); CHECK_EQ(S().live_bytes, 64);
    CHECK(vkn_smod_adopt(m, regen, &a) == VK_NULL_HANDLE);   // =1: as before
    CHECK(!vkn_smod_is_token(m));
    VkShaderModule out[5], in[5] = {m, 0, 0, 0, 0};
    CHECK_EQ(vkn_smod_acquire(in, out, 5), 0); CHECK(out[0] == m); vkn_smod_release(in, 5);
    vkn_module_destroy(m);
    CHECK_EQ(S().live, 0); CHECK_EQ(S().live_bytes, 0); CHECK_EQ(S().peak_bytes, 64);
    vkn_smod_test_set(0, 32 << 20);   // (nothing alive: the store starts again)
    CHECK_EQ(S().peak_bytes, 0);
}
static void test_held_drop(void) {
    vkn_smod_test_set(0, 32 << 20);
    const uint64_t m0 = mk_live(MK_SMOD);
    owner a; owner_init(&a, 2);
    const VkShaderModule t = owner_token(&a);
    CHECK(a.tok != VK_NULL_HANDLE); CHECK(vkn_smod_is_token(t)); CHECK_EQ(mk_live(MK_SMOD), m0 + 1);
    CHECK_EQ(S().tokens, 1); CHECK_EQ(S().held, 1); CHECK_EQ(S().held_bytes, 64);
    VkShaderModule in[5] = {t, 0, 0, 0, 0}, out[5];
    CHECK_EQ(vkn_smod_acquire(in, out, 5), 0); CHECK(out[0] && out[0] != t && !vkn_smod_is_token(out[0])); CHECK_EQ(a.calls, 0);
    const uint64_t h0 = mk_find((uint64_t)(uintptr_t)out[0], MK_SMOD)->code_hash;
    vkn_smod_release(in, 5);
    // budget 0: dropped at the next trim (a release)
    vkn_smod_test_set(0, 0); CHECK_EQ(vkn_smod_acquire(in, out, 5), 0); vkn_smod_release(in, 5);
    CHECK_EQ(S().held, 0); CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().dropped, 1); CHECK_EQ(S().live, 0);
    CHECK_EQ(vkn_smod_acquire(in, out, 5), 0); CHECK_EQ(a.calls, 1); CHECK(out[0] != VK_NULL_HANDLE);
    CHECK_EQ(mk_find((uint64_t)(uintptr_t)out[0], MK_SMOD)->code_hash, h0);   // the same words again
    CHECK_EQ(S().held, 1); CHECK_EQ(mk_live(MK_SMOD), m0 + 1);   // pinned: kept over the budget
    vkn_smod_release(in, 5);
    CHECK_EQ(S().held, 0); CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().regens, 1); CHECK_EQ(S().mismatch, 0);
    a.other = 1;   // a regen of other words: counted, the new module used (the first is gone)
    CHECK_EQ(vkn_smod_acquire(in, out, 5), 0); CHECK(out[0] != VK_NULL_HANDLE); CHECK_EQ(S().mismatch, 1); vkn_smod_release(in, 5);
    a.other = 0;
    // a module adopted under budget 0 goes at once
    owner b; owner_init(&b, 3);
    const VkShaderModule tb = owner_token(&b);
    CHECK(vkn_smod_is_token(tb)); CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().tokens, 2);
    vkn_module_destroy(t); vkn_module_destroy(tb);
    CHECK_EQ(S().tokens, 0); CHECK_EQ(S().live, 0); CHECK_EQ(mk_live(MK_SMOD), m0);
}
static void test_lru_pins(void) {
    vkn_smod_test_set(0, 128);   // two modules of 64 bytes
    const uint64_t m0 = mk_live(MK_SMOD);
    owner o[3]; VkShaderModule t[3];
    for (int i = 0; i < 3; i++) { owner_init(&o[i], 10 + (uint32_t)i); t[i] = owner_token(&o[i]); }
    CHECK_EQ(S().held, 2); CHECK_EQ(mk_live(MK_SMOD), m0 + 2);   // the first (least recent) went
    VkShaderModule in[1] = {t[0]}, out[1];
    CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); CHECK_EQ(o[0].calls, 1); CHECK_EQ(o[1].calls + o[2].calls, 0);
    CHECK_EQ(S().held, 3);   // pinned 0 + 1 + 2 until the release trims
    VkShaderModule in1[1] = {t[1]};
    CHECK_EQ(vkn_smod_acquire(in1, out, 1), 0); CHECK_EQ(o[1].calls, 0);   // 1 still held: no regen (and now the most recent)
    vkn_smod_release(in1, 1);
    CHECK_EQ(S().held, 2);   // 2 (least recent, unpinned) went; 0 is pinned
    vkn_smod_release(in, 1);
    CHECK_EQ(S().held, 2); CHECK_EQ(mk_live(MK_SMOD), m0 + 2);
    for (int i = 0; i < 3; i++) vkn_module_destroy(t[i]);
    CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().tokens, 0);
}
static void test_verify_fail(void) {
    vkn_smod_test_set(2, 32 << 20);
    const uint64_t m0 = mk_live(MK_SMOD);
    owner a; owner_init(&a, 20); const VkShaderModule t = owner_token(&a);
    VkShaderModule in[1] = {t}, out[1];
    const uint64_t v0 = S().verified;
    CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); const VkShaderModule kept = out[0];
    CHECK_EQ(a.calls, 1); CHECK_EQ(S().verified, v0 + 1); CHECK_EQ(mk_live(MK_SMOD), m0 + 1);   // the copy destroyed
    vkn_smod_release(in, 1);
    CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); CHECK(out[0] == kept); vkn_smod_release(in, 1);
    a.other = 1; const uint64_t x0 = S().mismatch;
    CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); CHECK(out[0] == kept); CHECK_EQ(S().mismatch, x0 + 1); vkn_smod_release(in, 1);
    a.other = 0;
    // a failing regen: =0, budget 0 (dropped), acquire -1, not pinned after
    vkn_smod_test_set(0, 0); CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); vkn_smod_release(in, 1); CHECK_EQ(S().held, 0);
    a.fail = 1; const uint64_t f0 = S().regen_fail;
    CHECK_EQ(vkn_smod_acquire(in, out, 1), -1); CHECK(out[0] == VK_NULL_HANDLE); CHECK_EQ(S().regen_fail, f0 + 1);
    a.fail = 0;
    CHECK_EQ(vkn_smod_acquire(in, out, 1), 0); CHECK(out[0] != VK_NULL_HANDLE); vkn_smod_release(in, 1);
    CHECK_EQ(S().held, 0);   // (no pin was left by the failure: the release dropped it)
    vkn_module_destroy(t);
    CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().tokens, 0); CHECK_EQ(S().live, 0);
}
static int mk_find_locked_smod(VkShaderModule m) { pthread_mutex_lock(&mk_mu); const int r = mk_find((uint64_t)(uintptr_t)m, MK_SMOD) != NULL; pthread_mutex_unlock(&mk_mu); return r; }
enum { TN = 4, TO = 24 };
static owner g_o[TO]; static VkShaderModule g_t[TO];
static void *thr(void *arg) {
    uint32_t x = (uint32_t)(uintptr_t)arg * 2654435761u + 1;
    for (int i = 0; i < 400; i++) {
        x = x * 1103515245u + 12345u;
        VkShaderModule in[3] = {g_t[(x >> 8) % TO], g_t[(x >> 16) % TO], 0}, out[3];
        if (vkn_smod_acquire(in, out, 3)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); continue; }
        if (!out[0] || !out[1] || !mk_find_locked_smod(out[0]) || !mk_find_locked_smod(out[1])) __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED);
        vkn_smod_release(in, 3);
    }
    return NULL;
}
static void test_threads(void) {
    vkn_smod_test_set(0, 64 * 5);
    const uint64_t m0 = mk_live(MK_SMOD);
    for (int i = 0; i < TO; i++) { owner_init(&g_o[i], 100 + (uint32_t)i); g_t[i] = owner_token(&g_o[i]); }
    pthread_t th[TN]; for (int i = 0; i < TN; i++) pthread_create(&th[i], NULL, thr, (void *)(intptr_t)i);
    for (int i = 0; i < TN; i++) pthread_join(th[i], NULL);
    const vkn_smod_stats s = S();
    CHECK(s.held_bytes <= 64 * 5); CHECK(s.regens > 0); CHECK_EQ(s.mismatch, 0); CHECK_EQ(s.regen_fail, 0);
    printf("threads: regens %llu, dropped %llu, refills %llu\n", (unsigned long long)s.regens, (unsigned long long)s.dropped, (unsigned long long)s.refills);
    for (int i = 0; i < TO; i++) vkn_module_destroy(g_t[i]);
    CHECK_EQ(mk_live(MK_SMOD), m0); CHECK_EQ(S().tokens, 0); CHECK_EQ(S().live, 0);
}

// [5.5f.10 / review 31] the hash of a big module is taken outside the store's lock: another thread's call into the store (here the
// census read, which takes the same g_mu as acquire / LRU) does not wait for it
static volatile int g_hgo, g_hdone; static uint64_t g_hmax;
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void *hash_reader(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&g_hgo, __ATOMIC_ACQUIRE)) {}
    while (!__atomic_load_n(&g_hdone, __ATOMIC_ACQUIRE)) {
        const uint64_t t0 = now_ns(); vkn_smod_stats s; vkn_smod_stats_get(&s); const uint64_t dt = now_ns() - t0;
        if (dt > g_hmax) g_hmax = dt;
    }
    return NULL;
}
static void test_hash_unlocked(void) {
    vkn_smod_test_set(0, 32 << 20);
    enum { NW = 8u << 20 };   // 32 MB of words: tens of ms of hashing
    uint32_t *w = malloc((size_t)NW * 4); CHECK(w != NULL); if (!w) return;
    for (uint32_t i = 0; i < NW; i++) w[i] = i * 2654435761u;
    const VkShaderModule m = (VkShaderModule)(uintptr_t)0x5f610000u;   // (a handle the store only registers)
    pthread_t th; pthread_create(&th, NULL, hash_reader, NULL);
    __atomic_store_n(&g_hgo, 1, __ATOMIC_RELEASE);
    { struct timespec ts = {0, 2000000}; nanosleep(&ts, NULL); }   // (the reader is in its loop)
    const uint64_t t0 = now_ns(); vkn_smod_made(m, w, NW); const uint64_t made = now_ns() - t0;
    __atomic_store_n(&g_hdone, 1, __ATOMIC_RELEASE); pthread_join(th, NULL);
    printf("hash: vkn_smod_made of %u words %.1f ms, the longest store call of another thread meanwhile %.3f ms\n", (unsigned)NW, made / 1e6, g_hmax / 1e6);
    CHECK(made > 2000000ull);          // (the case means something: the hash is long)
    CHECK(g_hmax * 4 < made);          // not held for the hash (the old code: the reader waited the whole hash)
    CHECK_EQ(S().live, 1); CHECK_EQ(S().live_bytes, (uint64_t)NW * 4);
    CHECK_EQ(vkn_smod_destroying(m), 0); CHECK_EQ(S().live, 0);
    free(w);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_ALONGSIDE);
    mk_exec_xfer = 1;
    const vkn_heap_cfg cfg = {.mem_cap = 16ull << 20, .chunk_mb = 4, .uab = 0, .max_samplers = 32, .placeholder_clear = 1};
    CHECK_EQ(vkn_heap_init(&cfg), 0);
    test_registry_keep1();
    test_held_drop();
    test_lru_pins();
    test_verify_fail();
    test_threads();
    test_hash_unlocked();   // [5.5f.10]
    vkn_heap_shutdown();
    if (g_fails) { printf("vkn_smod_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_smod_test: %d checks passed\n", g_checks);
    return 0;
}
