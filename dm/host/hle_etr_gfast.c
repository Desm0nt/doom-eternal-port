// [ETERNAL 6.8 3.12] DM_GAME_FAST: the game's hot functions -> ours, switchable on the fly (what and how: hle_etr_gfast.h).
// The stub (24 words, one per entry, in one RX page of ours):
//    0 ldr x16, mode_lit      1 ldr w16, [x16]      2 cbz w16, orig      3 cmp w16, #2      4 b.eq chk   (words checked with llvm-objdump)
//    5 ldr x16, ours_lit      6 br x16
//    7 chk: ldr x16, chk_lit  8 br x16
//    9 orig: 4 displaced words of the game function     13 ldr x16, ret_lit     14 br x16     15 nop
//   16 mode_lit  18 ours_lit  20 chk_lit  22 ret_lit (8 bytes each)
// x16 / x17 are the call scratch registers (AAPCS64 IP0 / IP1): a caller cannot keep anything there across a call, so the stub may use x16.
// The table is filled as functions are done (tools/game_hot.py on a DM_GAME_PCPROF game names them); each entry brings its PC test.
#include "dm.h"
#include "hle_etr_gfast.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <sys/mman.h>
#include <unistd.h>
#endif

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

// The table. Empty until the combat profile (DM_GAME_PCPROF) names the functions - see docs/NATIVE_ROADMAP "3.12 волна: s68".
static const etr_gfast_def k_fns[] = {
    {NULL, 0, {0, 0, 0, 0}, NULL, NULL, 0, NULL},   // (placeholder: C forbids an empty initializer list)
};
static const int k_nfns = 0;

// ---- pure parts ----
int etr_gfast_pcrel(uint32_t w) {
    return (w & 0x1f000000u) == 0x10000000u      // adr / adrp
        || (w & 0x7c000000u) == 0x14000000u      // b / bl
        || (w & 0xff000010u) == 0x54000000u      // b.cond
        || (w & 0x7e000000u) == 0x34000000u      // cbz / cbnz
        || (w & 0x7e000000u) == 0x36000000u      // tbz / tbnz
        || (w & 0x3b000000u) == 0x18000000u;     // ldr (literal), ldrsw (literal), prfm (literal), SIMD ldr (literal)
}
static uint32_t ldr_lit_x16(int from, int to) { return 0x58000010u | ((uint32_t)(to - from) & 0x7ffffu) << 5; }   // word indices
void etr_gfast_stub(uint32_t *w, uint64_t at, uint64_t mode_addr, uint64_t ours, uint64_t check, const uint32_t disp[4], uint64_t ret) {
    (void)at;   // position-independent: every target is a literal of the stub
    w[0] = ldr_lit_x16(0, 16);
    w[1] = 0xb9400210u;                                  // ldr w16, [x16]
    w[2] = 0x34000010u | (uint32_t)(ETR_GF_ORIG_AT - 2) << 5;   // cbz w16, orig
    w[3] = 0x71000a1fu;                                  // cmp w16, #2 (subs wzr, w16, #2)
    w[4] = 0x54000000u | (uint32_t)(7 - 4) << 5;         // b.eq chk
    w[5] = ldr_lit_x16(5, 18); w[6] = 0xd61f0200u;       // ldr x16, ours; br x16
    w[7] = ldr_lit_x16(7, 20); w[8] = 0xd61f0200u;       // chk: ldr x16, check; br x16
    memcpy(w + ETR_GF_ORIG_AT, disp, 16);                // orig: the displaced words
    w[13] = ldr_lit_x16(13, 22); w[14] = 0xd61f0200u; w[15] = 0xd503201fu;   // ldr x16, ret; br x16; nop
    const uint64_t lit[4] = {mode_addr, ours, check, ret};
    for (int k = 0; k < 4; k++) { w[16 + 2 * k] = (uint32_t)lit[k]; w[17 + 2 * k] = (uint32_t)(lit[k] >> 32); }
}
void etr_gfast_entry(uint32_t o[4], uint64_t stub) { o[0] = 0x58000050u; o[1] = 0xd61f0200u; o[2] = (uint32_t)stub; o[3] = (uint32_t)(stub >> 32); }
int etr_gfast_mode_of(const char *all, const char *own, int def) {
    if (all && *all && atoi(all) == 0) return 0;
    if (own && *own) { const int m = atoi(own); return m >= 0 && m <= 2 ? m : def; }
    return def;
}
int etr_gfast_ab_phase(uint64_t ms, unsigned period_s) { return period_s ? (int)((ms / (period_s * 1000ull) + 1) & 1) : 1; }

// ---- run time ----
typedef struct { _Atomic int mode; int cfg, ok; void *orig; _Atomic uint64_t calls, diffs; _Atomic uint64_t worst_bits; const etr_gfast_def *d; } gf_t;
static gf_t g_f[ETR_GF_MAX];
static int g_n;
static _Atomic int g_ab_s, g_ab_started;
static _Atomic int g_phase = 1;

void *etr_gfast_orig(int i) { return i >= 0 && i < g_n ? g_f[i].orig : NULL; }
int etr_gfast_mode(int i) { return i >= 0 && i < g_n ? atomic_load_explicit(&g_f[i].mode, memory_order_relaxed) : 0; }
int etr_gfast_phase(void) { return atomic_load(&g_phase); }
void etr_gfast_note(int i, uint64_t calls, uint64_t diffs, double worst) {
    if (i < 0 || i >= g_n) return;
    atomic_fetch_add_explicit(&g_f[i].calls, calls, memory_order_relaxed); atomic_fetch_add_explicit(&g_f[i].diffs, diffs, memory_order_relaxed);
    uint64_t cur = atomic_load(&g_f[i].worst_bits), nb; double c; memcpy(&c, &cur, 8);
    while (worst > c) { memcpy(&nb, &worst, 8); if (atomic_compare_exchange_weak(&g_f[i].worst_bits, &cur, nb)) break; memcpy(&c, &cur, 8); }
}
void etr_gfast_set_phase(int ph) {
    atomic_store(&g_phase, ph ? 1 : 0);
    for (int i = 0; i < g_n; i++) if (g_f[i].ok) atomic_store(&g_f[i].mode, ph ? g_f[i].cfg : 0);
}
void etr_gfast_census(char *out, unsigned cap) {
    int o = snprintf(out, cap, "[gfast] 6.8/10s: phase %s", atomic_load(&g_phase) ? "ours" : "originals");
    for (int i = 0; i < g_n && o < (int)cap - 120; i++) {
        double w; const uint64_t wb = atomic_load(&g_f[i].worst_bits); memcpy(&w, &wb, 8);
        o += snprintf(out + o, cap - (unsigned)o, "; %s mode %d%s, checked %llu, differ %llu (worst %.3g)", g_f[i].d->name, atomic_load(&g_f[i].mode),
                      g_f[i].ok ? "" : " (not patched)", (unsigned long long)atomic_load(&g_f[i].calls), (unsigned long long)atomic_load(&g_f[i].diffs), w);
    }
}

static void *ab_thread(void *arg) {
    (void)arg; struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    int last = -1; uint64_t last_line = 0;
    for (;;) {
        struct timespec ts = {0, 50000000L}; nanosleep(&ts, NULL);
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        const uint64_t ms = (uint64_t)(t.tv_sec - t0.tv_sec) * 1000ull + (uint64_t)((t.tv_nsec - t0.tv_nsec) / 1000000L);
        const int ph = etr_gfast_ab_phase(ms, (unsigned)g_ab_s);
        if (g_ab_s && ph != last) { etr_gfast_set_phase(ph); LOG("[gfast] A/B %s at %.1f s (every %d s)", ph ? "ours" : "originals", ms / 1000.0, g_ab_s); last = ph; }
        if (ms - last_line >= 10000) { char b[1200]; etr_gfast_census(b, sizeof b); LOG("%s", b); last_line = ms; }
    }
    return NULL;
}

int etr_gfast_install_table(uint8_t *base, uint64_t size, uint64_t text_end, const etr_gfast_def *defs, int n) {
    const char *all = getenv("DM_GAME_FAST");
    g_n = 0;
    if (n > ETR_GF_MAX) n = ETR_GF_MAX;
    for (int i = 0; i < n; i++) {
        gf_t *f = &g_f[g_n++]; memset(f, 0, sizeof *f); f->d = &defs[i];
        char key[96]; snprintf(key, sizeof key, "DM_GAME_FAST_%s", defs[i].name);
        f->cfg = etr_gfast_mode_of(all, getenv(key), defs[i].def);
        if (!f->cfg) continue;
        if (!base || defs[i].off + 16 > (text_end ? text_end : size) || memcmp(base + defs[i].off, defs[i].orig, 16)) {
            LOG(RED "[gfast] %s: main+%#x is not the expected build: original kept", defs[i].name, defs[i].off); f->cfg = 0; continue;
        }
        int pcrel = 0; for (int k = 0; k < 4; k++) pcrel |= etr_gfast_pcrel(defs[i].orig[k]);
        if (pcrel) { LOG(RED "[gfast] %s: its first words are PC-relative: original kept", defs[i].name); f->cfg = 0; continue; }
        f->ok = 1;
    }
    int nok = 0; for (int i = 0; i < g_n; i++) nok += g_f[i].ok;
    if (!nok) { LOG("[gfast] 6.8: no game function replaced (%d in the table%s)", n, all && *all && !atoi(all) ? ", DM_GAME_FAST=0" : ""); return 0; }
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
    const size_t pg = (size_t)getpagesize(), bytes = ((size_t)g_n * ETR_GF_STUB_WORDS * 4 + pg - 1) & ~(pg - 1);
    uint32_t *st = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (st == MAP_FAILED) { LOG(RED "[gfast] mmap errno %d: originals kept", errno); for (int i = 0; i < g_n; i++) g_f[i].ok = 0; return -1; }
    for (int i = 0; i < g_n; i++) {
        if (!g_f[i].ok) continue;
        uint32_t *w = st + i * ETR_GF_STUB_WORDS;
        atomic_store(&g_f[i].mode, g_f[i].cfg);
        g_f[i].orig = w + ETR_GF_ORIG_AT;
        etr_gfast_stub(w, (uint64_t)(uintptr_t)w, (uint64_t)(uintptr_t)&g_f[i].mode, (uint64_t)(uintptr_t)defs[i].ours,
                       (uint64_t)(uintptr_t)(defs[i].check ? defs[i].check : (void *)(w + ETR_GF_ORIG_AT)), defs[i].orig, (uint64_t)(uintptr_t)(base + defs[i].off + 16));
    }
    if (mprotect(st, bytes, PROT_READ | PROT_EXEC)) { LOG(RED "[gfast] mprotect RX errno %d: originals kept", errno); for (int i = 0; i < g_n; i++) g_f[i].ok = 0; return -1; }
    __builtin___clear_cache((char *)st, (char *)st + bytes);
    for (int i = 0; i < g_n; i++) {
        if (!g_f[i].ok) continue;
        uint8_t *at = base + defs[i].off; uint32_t p[4]; etr_gfast_entry(p, (uint64_t)(uintptr_t)(st + i * ETR_GF_STUB_WORDS));
        const uintptr_t lo = (uintptr_t)at & ~(pg - 1), hi = ((uintptr_t)at + 16 + pg - 1) & ~(pg - 1);
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[gfast] %s: mprotect RW errno %d: original kept", defs[i].name, errno); g_f[i].ok = 0; continue; }
        memcpy(at, p, 16);
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[gfast] cannot restore RX of patched game text");
        __builtin___clear_cache((char *)at, (char *)at + 16);
        LOG("[gfast] 6.8: %s (main+%#x, %s): DM_GAME_FAST_%s=%d (0 original, 1 ours, 2 check)", defs[i].name, defs[i].off, defs[i].what ? defs[i].what : "", defs[i].name, g_f[i].cfg);
    }
#else
    (void)size;
    for (int i = 0; i < g_n; i++) if (g_f[i].ok) { atomic_store(&g_f[i].mode, g_f[i].cfg); g_f[i].orig = defs[i].ours; }   // the host test: no patch
#endif
    const char *ab = getenv("DM_GAME_FAST_AB");
    g_ab_s = ab && *ab ? atoi(ab) : 0;
    if (g_ab_s < 0) g_ab_s = 0;
    pthread_t th;   // one thread for the census and the A/B (a second install - the host test - reuses it)
    if (!atomic_exchange(&g_ab_started, 1)) {
        if (pthread_create(&th, NULL, ab_thread, NULL) == 0) pthread_detach(th);
        else { LOG(RED "[gfast] no A/B / census thread: DM_GAME_FAST_AB off"); g_ab_s = 0; atomic_store(&g_ab_started, 0); }
    }
    if (g_ab_s) LOG("[gfast] 6.8: DM_GAME_FAST_AB=%d: ours / originals flip every %d s", g_ab_s, g_ab_s);
    return nok;
}

int etr_gfast_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    (void)k_fns;
    return etr_gfast_install_table(base, size, text_end, k_fns, k_nfns);
}
