// [ETERNAL route B, lod 29.11] Census of the engine's level-of-detail (LOD) choice. The owner saw r_lodForce 3 / r_lodScale 0.56 change
// nothing (work/gpu-breakdown-2026-11-29.md) and asked whether our renderer broke the LOD choice. What the image does (main.raw of the
// update, capstone + Ghidra, work/lod-study/NOTES.md):
//   - r_lodForce / r_lodRender are copied by 0x329c830 into the view record (+0x1eb0 / +0x1eb4) and never read again: dead in this build.
//   - the LOD is chosen on the CPU, per entity, by the jobs 0x33223f0 and 0x3322e10 (the latter with the contribution cull): world =
//     *(*P + 0x30), P = the job parameter block (x1). For a visible entity i (bitset P[1]): mask of the existing levels = *(*(world + 0x120))[i]
//     (null pointer = 1 = LOD0 only), thresholds = world+0x138 rows of 0x34 bytes, floats +0x14..+0x20, times k = r_lodScale *
//     r_lodModeWidth / 2 / tan(fov / 2); the level 0..4 is the nearest existing one -> byte (*(world + 0x48))[i]; 5 = none (dropped).
//     The kept entities are appended to the uint list P[2], count (int)P[4].
//   - everything after (surface lists, our loops 2.3 / 2.4, the wrappers 2.1, fwd_direct, the cull) draws what this chose: we replace
//     nothing upstream of it.
// What we do: a 4-instruction entry patch of both jobs jumps to a trampoline that stores x1 (P) into a slot, runs the displaced prologue
// and jumps back (no call, no state). Every 10 s the census reads the last P of each job: the visible list, their LOD bytes, their masks.
// DM_VK_NATIVE_LODCENSUS: 0 (default since 3.12, Р20; on by itself when DM_VK_NATIVE_TPP >= 1), 1 the line; 2 + the first multi-level entities (mask, level, thresholds); 0 = no patch, no line.
#include "hle.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "hle_etr_vkn_lod.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { F_A = 0x33223f0, F_B = 0x3322e10, NF = 2, LIST_MAX = 0x4000 };
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
static const uint32_t k_orig[NF][4] = {
    {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd},   // 0x33223f0: stp d11,d10,[sp,#-0x80]!; stp d9,d8,[sp,#0x10]; stp x29,x30,[sp,#0x20]; add x29,sp,#0x20
    {0x6db63bef, 0x6d0133ed, 0x6d022beb, 0x6d0323e9},   // 0x3322e10: stp d15,d14,[sp,#-0xa0]!; stp d13,d12; stp d11,d10; stp d9,d8
};
static const uint64_t k_fn[NF] = {F_A, F_B};
#endif
static int g_mode;
// written by the trampolines (plain str; read-only census): [0] the last parameter block, [1] runs (a racy +1 a call: "has it run since")
static _Atomic uint64_t g_slot[NF][2];

// ---- the census of one parameter block ----
int etr_vkn_lod_scan(uint64_t param, int detail, char *out, unsigned cap) {
    out[0] = 0;
    if (!param) return -1;
    const uint64_t *P = (const uint64_t *)(uintptr_t)param;
    const uint64_t vp = P[0], lst = P[2];
    const int n = *(const int *)(uintptr_t)(param + 0x20);
    if (!vp || !lst) { snprintf(out, cap, "no view / list"); return -1; }
    const uint64_t world = *(const uint64_t *)(uintptr_t)(vp + 0x30);
    if (!world) { snprintf(out, cap, "no world"); return -1; }
    const uint8_t *lod = (const uint8_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(world + 0x48);
    const uint8_t *const *mask = (const uint8_t *const *)(uintptr_t)*(const uint64_t *)(uintptr_t)(world + 0x120);
    const uint8_t *thr = (const uint8_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(world + 0x138);
    if (n <= 0 || n > LIST_MAX || !lod || !mask) { snprintf(out, cap, "list %d (between frames)", n); return n > 0 && n <= LIST_MAX ? n : 0; }
    const uint32_t *L = (const uint32_t *)(uintptr_t)lst;
    unsigned hl[6] = {0}, hm[6] = {0}, nomask = 0, multi = 0, multi_not0 = 0, multi_thr0 = 0;
    char det[600]; int od = 0; det[0] = 0;
    for (int k = 0; k < n; k++) {
        const uint32_t i = L[k];
        const unsigned l = lod[i] < 5 ? lod[i] : 5; hl[l]++;
        const unsigned m = mask[i] ? *mask[i] : 1u;
        if (!mask[i]) nomask++;
        const unsigned levels = (unsigned)__builtin_popcount(m & 0x1f); hm[levels < 6 ? levels : 5]++;
        if (levels > 1) {
            multi++; if (l) multi_not0++;
            float t[4] = {0, 0, 0, 0};
            if (thr) memcpy(t, thr + (uint64_t)i * 0x34 + 0x14, sizeof t);
            if (t[0] <= 0 && t[1] <= 0 && t[2] <= 0 && t[3] <= 0) multi_thr0++;
            if (detail && od < (int)sizeof det - 80 && multi <= 8)
                od += snprintf(det + od, sizeof det - (size_t)od, " #%u m%02x l%u t%.0f/%.0f/%.0f/%.0f", i, m, l, (double)t[0], (double)t[1], (double)t[2], (double)t[3]);
        }
    }
    snprintf(out, cap, "visible %d: level 0/1/2/3/4 = %u/%u/%u/%u/%u (other %u); levels per entity 1/2/3/4/5 = %u/%u/%u/%u/%u (no mask = LOD0 only %u); "
             "with levels %u, of them not at LOD0 %u, all thresholds 0 %u%s%s",
             n, hl[0], hl[1], hl[2], hl[3], hl[4], hl[5], hm[1], hm[2], hm[3], hm[4], hm[5], nomask, multi, multi_not0, multi_thr0, od ? "; first:" : "", det);
    return n;
}

uint64_t etr_vkn_lod_param(int f) { return f >= 0 && f < NF ? atomic_load(&g_slot[f][0]) : 0; }   // [5.4а 30.11] hle_etr_vkn_smerge.c walks it
uint64_t etr_vkn_lod_runs(int f) { return f >= 0 && f < NF ? atomic_load(&g_slot[f][1]) : 0; }    // [5.9 2.12] hle_etr_vkn_tpp.c: walk only a live block

void etr_vkn_lod_census(void) {
    if (!g_mode) return;
    static const char *const kn[NF] = {"job 33223f0", "job 3322e10 (contribution cull)"};
    for (int f = 0; f < NF; f++) {
        const uint64_t p = atomic_load(&g_slot[f][0]);
        if (!p) { LOG("[vkn] lod [29.11] %s: not run since the start", kn[f]); continue; }
        char b[1100];
        etr_vkn_lod_scan(p, g_mode == 2, b, sizeof b);
        LOG("[vkn] lod [29.11] %s: %s", kn[f], b);
    }
}

// ---- install: the entry patches ----
int etr_vkn_lod_install(uint8_t *base, uint64_t size) {
    const char *e = getenv("DM_VK_NATIVE_LODCENSUS");
    const char *tp = getenv("DM_VK_NATIVE_TPP");
    g_mode = e && *e ? atoi(e) : (tp && *tp && atoi(tp) > 0 ? 1 : 0);   // [Р20 release 3.12] default 0 (3.12 crash: the 10 s census read a freed job block after a checkpoint load), on with TPP >= 1
    if (g_mode < 0 || g_mode > 2) g_mode = 1;
    if (!g_mode) { LOG("[vkn] lod [29.11]: DM_VK_NATIVE_LODCENSUS=0: no LOD census"); return 0; }
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
    if (!base || size < F_A + 16 || size < F_B + 16) { g_mode = 0; return -1; }
    for (int f = 0; f < NF; f++)
        if (memcmp(base + k_fn[f], k_orig[f], 16)) { LOG(RED "[vkn] lod [29.11]: main+%#llx is not the expected build: no census", (unsigned long long)k_fn[f]); g_mode = 0; return -1; }
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) { g_mode = 0; return -1; }
    for (int f = 0; f < NF; f++) {
        uint32_t *w = t + f * 16;   // 64 bytes each, the literals 8-aligned
        const uint64_t slot = (uint64_t)(uintptr_t)&g_slot[f][0], ret = (uint64_t)(uintptr_t)(base + k_fn[f] + 16);
        w[0] = 0x58000191;   // ldr x17, #48 (slot)
        w[1] = 0xf9000221;   // str x1, [x17]
        w[2] = 0xf9400630;   // ldr x16, [x17, #8]   [5.9 2.12] runs + 1 (x16 / x17: scratch at a call)
        w[3] = 0x91000610;   // add x16, x16, #1
        w[4] = 0xf9000630;   // str x16, [x17, #8]
        memcpy(w + 5, k_orig[f], 16);   // the displaced prologue (PC-independent)
        w[9] = 0x580000b0;   // ldr x16, #20 (ret)
        w[10] = 0xd61f0200;  // br x16
        w[11] = 0xd503201f;  // nop (the literals 8-aligned)
        w[12] = (uint32_t)slot; w[13] = (uint32_t)(slot >> 32);
        w[14] = (uint32_t)ret; w[15] = (uint32_t)(ret >> 32);
    }
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { g_mode = 0; return -1; }
    __builtin___clear_cache((char *)t, (char *)(t + 16 * NF));
    const uintptr_t pg = (uintptr_t)getpagesize();
    for (int f = 0; f < NF; f++) {
        const uint64_t tr = (uint64_t)(uintptr_t)(t + f * 16);
        const uint32_t p[4] = {0x58000050, 0xd61f0200, (uint32_t)tr, (uint32_t)(tr >> 32)};   // ldr x16, #8; br x16; .quad trampoline
        uint8_t *at = base + k_fn[f];
        const uintptr_t lo = (uintptr_t)at & ~(pg - 1), hi = ((uintptr_t)at + 16 + pg - 1) & ~(pg - 1);
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] lod [29.11]: mprotect RW failed: no census"); g_mode = 0; return -1; }
        memcpy(at, p, 16);
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] lod: cannot restore RX of patched game text");
        __builtin___clear_cache((char *)at, (char *)at + 16);
    }
#else
    (void)base; (void)size;
#endif
    LOG("[vkn] lod [29.11]: DM_VK_NATIVE_LODCENSUS=%d: the LOD jobs main+%#x / +%#x note their parameter block; a line every 10 s "
        "(visible entities by level, levels per entity)%s", g_mode, F_A, F_B, g_mode == 2 ? " + the first multi-level entities" : "");
    return 0;
}
