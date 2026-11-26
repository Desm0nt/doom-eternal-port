// [ETERNAL route B 3.14 26.11] Per-thread counters (docs/NATIVE_PLAN_2026-11-25.md row 3.14): a counter that three recording threads bump
// on every draw lives on a cache line all three write, and each bump is an atomic read-modify-write of a line another core owns (С5: 6-7
// such operations per draw in the address lookup alone). Here every thread gets its own block of a module's counters (no other thread writes
// it: a bump is a relaxed load + store of its own line), the census sums the blocks. A block outlives its thread (the counts stay); more
// than VKN_TC_THREADS threads share one atomic block (counted the old way). Header only: every .c that includes it has its own registry.
//   static vkn_tc_reg g_tc = VKN_TC_REG_INIT; static __thread uint64_t *t_tc;
//   vkn_tc_add(&g_tc, &t_tc, id, 1);   ...   vkn_tc_sum(&g_tc, id)
#ifndef DM_VKN_TCNT_H
#define DM_VKN_TCNT_H
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>

enum { VKN_TC_THREADS = 64, VKN_TC_IDS = 32 };
typedef struct vkn_tc_reg {
    pthread_mutex_t mu;
    uint32_t n;                          // blocks handed out (under mu; read with acquire)
    uint64_t *blk[VKN_TC_THREADS];       // each VKN_TC_IDS wide, 64-byte aligned
    uint64_t shared[VKN_TC_IDS];         // (atomic) the threads beyond VKN_TC_THREADS
} vkn_tc_reg;
#define VKN_TC_REG_INIT {PTHREAD_MUTEX_INITIALIZER, 0, {0}, {0}}
static uint64_t vkn_tc_spill __attribute__((unused));   // (a marker address: "this thread uses the shared block")
static inline uint64_t *vkn_tc_take(vkn_tc_reg *r) {
    uint64_t *b = NULL;
    pthread_mutex_lock(&r->mu);
    if (r->n < VKN_TC_THREADS) {
        void *p = NULL;
        if (!posix_memalign(&p, 64, sizeof(uint64_t) * VKN_TC_IDS)) {
            b = (uint64_t *)p; for (int i = 0; i < VKN_TC_IDS; i++) b[i] = 0;
            r->blk[r->n] = b; __atomic_store_n(&r->n, r->n + 1, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&r->mu);
    return b ? b : &vkn_tc_spill;
}
static inline void vkn_tc_add(vkn_tc_reg *r, uint64_t **tp, int id, uint64_t v) {
    uint64_t *b = *tp;
    if (__builtin_expect(!b, 0)) b = *tp = vkn_tc_take(r);
    if ((unsigned)id >= VKN_TC_IDS) return;
    if (__builtin_expect(b == &vkn_tc_spill, 0)) { __atomic_add_fetch(&r->shared[id], v, __ATOMIC_RELAXED); return; }
    __atomic_store_n(&b[id], __atomic_load_n(&b[id], __ATOMIC_RELAXED) + v, __ATOMIC_RELAXED);   // (one writer: no read-modify-write)
}
static inline uint64_t vkn_tc_sum(vkn_tc_reg *r, int id) {
    if ((unsigned)id >= VKN_TC_IDS) return 0;
    uint64_t s = __atomic_load_n(&r->shared[id], __ATOMIC_RELAXED);
    const uint32_t n = __atomic_load_n(&r->n, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) s += __atomic_load_n(&r->blk[i][id], __ATOMIC_RELAXED);
    return s;
}
#endif
