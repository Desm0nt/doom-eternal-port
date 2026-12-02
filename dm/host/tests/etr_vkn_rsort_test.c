// [ETERNAL route B, Р8 2.12] Host test of hle_etr_vkn_rsort.h: the radix sort of the address indexes against a stable reference (insertion by
// key, then input order) on 16- and 24-byte records: sizes 0..200 and 25 000, keys as addresses (shared high bytes), duplicates, sorted /
// reversed input, keys over all 8 bytes. Then the time of qsort and of the radix sort on 25 000 texture spans (printed, not checked).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../hle_etr_vkn_rsort.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct { uint64_t lo, hi; const void *obj; } span24;   // as hle_etr_vkn_tex.c's tspan
typedef struct { uint64_t lo, hi; } span16;                    // as hle_etr_vkn_shcache.c's rng
static uint64_t g_s = 88172645463325252ull;
static uint64_t rnd(void) { g_s ^= g_s << 13; g_s ^= g_s >> 7; g_s ^= g_s << 17; return g_s; }
static int cmp24(const void *a, const void *b) { const span24 *x = a, *y = b; return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : x->hi < y->hi ? -1 : x->hi > y->hi; }

// keys by kind: 0 addresses (0x11_xxxx_xxxx, 4 KiB aligned), 1 few distinct values, 2 any 64-bit, 3 ascending, 4 descending
static uint64_t key_of(int kind, uint32_t i, uint32_t n) {
    switch (kind) {
    case 0: return 0x1100000000ull + (rnd() & 0xffffffull) * 4096;
    case 1: return 0x1100000000ull + (rnd() % 5) * 64;
    case 2: return rnd();
    case 3: return 0x7000000000ull + (uint64_t)i * 256;
    default: return 0x7000000000ull + (uint64_t)(n - i) * 256;
    }
}
// the records carry their input position in hi: sorted = keys ascending, equal keys in input order (stable), every record once
static int check24(const span24 *s, uint32_t n, const span24 *in) {
    static uint8_t seen[30000]; memset(seen, 0, n);
    for (uint32_t i = 0; i < n; i++) {
        if (i && (s[i - 1].lo > s[i].lo || (s[i - 1].lo == s[i].lo && s[i - 1].hi >= s[i].hi))) return 0;
        if (s[i].hi >= n || seen[s[i].hi] || in[s[i].hi].lo != s[i].lo || s[i].obj != in[s[i].hi].obj) return 0;
        seen[s[i].hi] = 1;
    }
    return 1;
}
static int check16(const span16 *s, uint32_t n, const span16 *in) {
    static uint8_t seen[30000]; memset(seen, 0, n);
    for (uint32_t i = 0; i < n; i++) {
        if (i && (s[i - 1].lo > s[i].lo || (s[i - 1].lo == s[i].lo && s[i - 1].hi >= s[i].hi))) return 0;
        if (s[i].hi >= n || seen[s[i].hi] || in[s[i].hi].lo != s[i].lo) return 0;
        seen[s[i].hi] = 1;
    }
    return 1;
}
static uint32_t cnt[8][256];
static void one(int kind, uint32_t n) {
    static span24 a[30000], b[30000], in[30000]; static span16 c[30000], d[30000], in16[30000];
    for (uint32_t i = 0; i < n; i++) { in[i] = (span24){key_of(kind, i, n), i, (const void *)(uintptr_t)(rnd() | 1)}; in16[i] = (span16){in[i].lo, i}; }
    memcpy(a, in, sizeof *a * n); memcpy(c, in16, sizeof *c * n);
    const span24 *r = etr_rsort_u64(a, b, n, sizeof *a, cnt);
    CHECK(r == a || r == b);
    CHECK(check24(r, n, in));
    const span16 *r16 = etr_rsort_u64(c, d, n, sizeof *c, cnt);
    CHECK(check16(r16, n, in16));
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(void) {
    for (int kind = 0; kind < 5; kind++) {
        for (uint32_t n = 0; n <= 200; n++) one(kind, n);
        one(kind, 25000);
    }
    {   // the time on 25 000 texture spans (addresses), 50 rounds each
        static span24 in[25000], a[25000], b[25000]; const uint32_t n = 25000;
        for (uint32_t i = 0; i < n; i++) in[i] = (span24){key_of(0, i, n), i, NULL};
        double tq = 0, tr = 0;
        for (int k = 0; k < 50; k++) {
            memcpy(a, in, sizeof a); double t0 = now_ms(); qsort(a, n, sizeof *a, cmp24); tq += now_ms() - t0;
            memcpy(a, in, sizeof a); t0 = now_ms(); const span24 *r = etr_rsort_u64(a, b, n, sizeof *a, cnt); tr += now_ms() - t0;
            if (!k) CHECK(check24(r, n, in));
        }
        printf("25000 spans: qsort %.3f ms, radix %.3f ms (x%.1f)\n", tq / 50, tr / 50, tq / (tr > 0 ? tr : 1e-9));
    }
    printf("etr_vkn_rsort_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
