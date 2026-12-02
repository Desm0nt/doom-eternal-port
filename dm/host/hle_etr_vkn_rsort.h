// [ETERNAL route B, Р8 2.12] A sort of fixed-size records by their first 8 bytes (an unsigned 64-bit key: an address), for the address
// indexes rebuilt on the recording threads (hle_etr_vkn_tex.c ix_build: ~25 000 texture spans each time a texture is made or finalized;
// hle_etr_vkn_shcache.c: the GPU-write registry every frame). libc qsort there was ~0.9 ms of CPU a frame in combat (bionic local_qsort
// on the engine threads g1006..g1008, under the texture lock the other recording threads wait on). This one is a stable LSD radix sort
// by bytes: one pass counts all 8 bytes, a byte every record shares (the high bytes of an address) is skipped, the rest are
// one scatter each - O(n), no comparator calls. Short arrays: insertion sort. The order of equal keys is the input order (qsort
// left it unspecified; every caller treats equal keys alike).
#ifndef DM_HLE_ETR_VKN_RSORT_H
#define DM_HLE_ETR_VKN_RSORT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint64_t etr_rsort_key(const uint8_t *p) { uint64_t k; memcpy(&k, p, 8); return k; }
// Sorts n records of sz bytes (sz >= 8; the key = the record's first 8 bytes, native order) at a; buf: room for n records; cnt: the
// caller's 8 x 256 counters (scratch, not kept: a static under the caller's lock or a stack array). Returns where the sorted records
// are: a or buf (the other one holds garbage).
static inline void *etr_rsort_u64(void *a, void *buf, uint32_t n, size_t sz, uint32_t cnt[8][256]) {
    uint8_t *const pa = (uint8_t *)a;
    if (n < 2) return a;
    if (n <= 32) {   // insertion sort (stable); one record of room in buf
        uint8_t *const tmp = (uint8_t *)buf;
        for (uint32_t i = 1; i < n; i++) {
            const uint64_t k = etr_rsort_key(pa + (size_t)i * sz);
            uint32_t j = i;
            while (j > 0 && etr_rsort_key(pa + (size_t)(j - 1) * sz) > k) j--;
            if (j == i) continue;
            memcpy(tmp, pa + (size_t)i * sz, sz);
            memmove(pa + (size_t)(j + 1) * sz, pa + (size_t)j * sz, (size_t)(i - j) * sz);
            memcpy(pa + (size_t)j * sz, tmp, sz);
        }
        return a;
    }
    memset(cnt, 0, sizeof(uint32_t) * 8 * 256);
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t k = etr_rsort_key(pa + (size_t)i * sz);
        for (int b = 0; b < 8; b++) cnt[b][(k >> (8 * b)) & 255]++;
    }
    const uint64_t k0 = etr_rsort_key(pa);
    uint8_t *src = pa, *dst = (uint8_t *)buf;
    for (int b = 0; b < 8; b++) {
        uint32_t *const c = cnt[b];
        if (c[(k0 >> (8 * b)) & 255] == n) continue;   // every record has this byte: the order stays
        uint32_t s = 0;
        for (int d = 0; d < 256; d++) { const uint32_t v = c[d]; c[d] = s; s += v; }
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *const r = src + (size_t)i * sz;
            const uint32_t d = (uint32_t)(etr_rsort_key(r) >> (8 * b)) & 255;
            memcpy(dst + (size_t)c[d]++ * sz, r, sz);
        }
        uint8_t *const t = src; src = dst; dst = t;
    }
    return src;
}
#endif
