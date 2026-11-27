// [ETERNAL route B 2.3 27.11] Host test of dm/host/hle_etr_vkn_loop_pre.c: our own surface loop of the pre-pass against the GAME'S OWN
// CODE. etr_vkn_loop_pre_fix.inc (made by etr_vkn_loop_pre_ref.py: unicorn runs the three loops A / B / C of RB_Draw_3313f20 in main.raw
// on generated lists) holds, per fixture, the memory (xorshift fills + overrides), the journal of the loop's callees (W_Draw_C with its
// stack slots and a hash of the 16 bytes, the bind 0x328a7fc, ResetCounter, ReportCounter; pointers into the fake image as offsets) and
// every context byte the original changed. Here the same memory is built in a fake image and:
//   image    DM_VK_NATIVE_OWNLOOP_PRE=1 through etr_vkn_lpre_entry (the range of the image for A, the whole list for B / C): journal +
//            context bytes equal the original's, all 90 fixtures;
//   verify   =2: the entry runs ours on a copy and hands the block for the game's loop (copy, range, list, tables); a stand-in "game's
//            loop" (ours through the capture points, W_Draw_C the hook's way with garbage in the 32-bit stack slots) is compared at the
//            exit: 0 apart, then ours for real = the fixture; a stand-in with one byte more (context apart) and one call more (journal
//            apart) is caught;
//   parrec   PARREC on: loop A takes its range from etr_vkn_parrec_range (the test's), B / C do not ask it;
//   threads  4 threads x the fixtures at =1 and =2 on their own contexts (TSan: the journal / verify state is per thread);
//   tramp    the trampoline words (etr_vkn_lpre_build) for a disassembly check (`dump`).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../hle_etr_vkn_loop_pre.h"

typedef struct { uint32_t off, size; uint64_t seed; } lp_ffl;
typedef struct { uint32_t off, size; uint64_t val; int isptr; } lp_fov;
typedef struct { int kind; uint64_t a[10]; } lp_fje;
typedef struct { uint32_t off; uint8_t b; } lp_fmd;
typedef struct { int w; uint64_t seed; int chunk, f0, fn, o0, on, j0, jn, m0, mn; } lp_fix;
#include "etr_vkn_loop_pre_fix.inc"

enum { SIZE = 0x8400000, DATA = 0x7a00000, ARG = DATA + 0x390000, JOB = DATA + 0x390200, CTX = DATA + 0x391000, CTXB = 0x9a0, C_RESET = 0x76b0000, C_REPORT = 0x76afff8 };
enum { NFIX = sizeof k_fix / sizeof k_fix[0] };
static uint8_t *g_img;
static _Atomic int fails, checks;   // (the threads check too)
#define FAIL(...) do { fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } while (0)
#define CHECK(c) do { checks++; if (!(c)) FAIL("%s:%d: %s", __FILE__, __LINE__, #c); } while (0)

static uint64_t xs(uint64_t *s) { uint64_t x = *s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }
static void build(const lp_fix *f) {
    memset(g_img + DATA, 0, 0x3b0000);
    for (int k = 0; k < f->fn; k++) {
        const lp_ffl *l = &k_ffl[f->f0 + k]; uint64_t s = l->seed;
        for (uint32_t o = 0; o < l->size; o += 8) { const uint64_t v = xs(&s); memcpy(g_img + l->off + o, &v, l->size - o < 8 ? l->size - o : 8); }
    }
    for (int k = 0; k < f->on; k++) {
        const lp_fov *o = &k_fov[f->o0 + k];
        const uint64_t v = o->isptr ? (uint64_t)(uintptr_t)g_img + o->val : o->val;
        memcpy(g_img + o->off, &v, o->size);
    }
}

// ---------------------------------------------------------------- the test's callees: a journal (per thread)
typedef struct { lp_fje e[1024]; int n; const uint8_t *ctx; } jr;
static __thread jr *tj;
static uint64_t fnv(const void *p, uint64_t n) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static uint64_t nrm(uint64_t v) {
    if (tj && tj->ctx && v >= (uint64_t)(uintptr_t)tj->ctx && v < (uint64_t)(uintptr_t)tj->ctx + CTXB) return 0xF000000000000000ull | (CTX + (v - (uint64_t)(uintptr_t)tj->ctx));   // (a thread's own context: as the fixture's)
    return v >= (uint64_t)(uintptr_t)g_img && v < (uint64_t)(uintptr_t)g_img + SIZE ? 0xF000000000000000ull | (v - (uint64_t)(uintptr_t)g_img) : v;
}
static void jl(int k, const uint64_t *a, int na, unsigned pm) {
    if (!tj) return;
    if (tj->n < 1024) { lp_fje *e = &tj->e[tj->n]; memset(e, 0, sizeof *e); e->kind = k; for (int i = 0; i < na; i++) e->a[i] = pm >> i & 1 ? nrm(a[i]) : a[i]; }
    tj->n++;
}
#define P2U(p) ((uint64_t)(uintptr_t)(p))
static void t_drawc(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    const uint64_t a[10] = {P2U(st), P2U(rec), P2U(P), (uint64_t)(uint32_t)n << 32, P2U(geo), x7, 0, 0, (uint64_t)base << 32, fnv(par, 16)};
    jl(1, a, 10, 0xf7);
}
static void t_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { const uint64_t a[4] = {P2U(st), P2U(P), P2U(fmt), x3}; jl(2, a, 4, 0xf); }
static void t_reset(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; jl(3, a, 2, 1); }
static void t_report(void *cb, int k, uint64_t ad) { const uint64_t a[3] = {P2U(cb), (uint32_t)k, ad}; jl(4, a, 3, 5); }
static const etr_lpre_ops k_tops = {t_drawc, t_prog, t_reset, t_report};

// compare the journal and the context with fixture f; ctx = where the loop ran
static int same(const lp_fix *f, const uint8_t *ctx, const uint8_t *ctx0, int quiet) {
    int ok = tj->n == f->jn;
    if (!ok && !quiet) FAIL("fixture %c %#llx: %d calls, the game's %d", "ABC"[f->w], (unsigned long long)f->seed, tj->n, f->jn);
    for (int i = 0; ok && i < f->jn; i++) {
        const lp_fje *x = &tj->e[i], *y = &k_fje[f->j0 + i];
        if (x->kind != y->kind || memcmp(x->a, y->a, sizeof x->a)) {
            ok = 0;
            if (!quiet) FAIL("fixture %c %#llx call %d: ours kind %d %llx %llx %llx %llx %llx %llx, the game's kind %d %llx %llx %llx %llx %llx %llx", "ABC"[f->w], (unsigned long long)f->seed, i,
                             x->kind, (unsigned long long)x->a[0], (unsigned long long)x->a[1], (unsigned long long)x->a[2], (unsigned long long)x->a[3], (unsigned long long)x->a[8], (unsigned long long)x->a[9],
                             y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1], (unsigned long long)y->a[2], (unsigned long long)y->a[3], (unsigned long long)y->a[8], (unsigned long long)y->a[9]);
        }
    }
    uint8_t want[CTXB]; memcpy(want, ctx0, CTXB);
    for (int k = 0; k < f->mn; k++) want[k_fmd[f->m0 + k].off - CTX] = k_fmd[f->m0 + k].b;
    for (int k = 0; ok && k < CTXB; k++) if (ctx[k] != want[k]) { ok = 0; if (!quiet) FAIL("fixture %c %#llx: ctx+%#x ours %02x the game's %02x", "ABC"[f->w], (unsigned long long)f->seed, k, ctx[k], want[k]); }
    return ok;
}

// the 1.1b caller scope (hle_etr_vkn_stack.c): stand-ins
uint64_t etr_vkn_caller_enter(uint64_t ra) { return ra; }
void etr_vkn_caller_leave(uint64_t *prev) { (void)prev; }
// ---------------------------------------------------------------- the test's PARREC
static _Atomic int g_pr_on, g_pr_calls;
int etr_vkn_parrec_mode(void) { return atomic_load(&g_pr_on); }
uint64_t etr_vkn_parrec_range(uint8_t *job, uint8_t *arg, const uint8_t *list, uint32_t i, uint32_t w) {
    (void)job; (void)arg; (void)i; atomic_fetch_add(&g_pr_calls, 1);
    int32_t n; memcpy(&n, list + 0x300028, 4);
    return w ? 0 : n > 5 ? 2u | (uint64_t)5u << 32 : 0;   // [2, 5) of a list longer than 5, else nothing
}

static void stand_in_hookway(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    // as wrap.c's hook passes it: x4 = 0, the stack slots of 32-bit stores with old upper halves
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), 0, (uint64_t)(uint32_t)n, P2U(geo), x7, 0, 0xdead00000000ull, 0, 0xbeef00000000ull | base};
    CHECK(etr_vkn_lpre_cap_drawc(a) == 1);
}
static int g_extra;   // 1: one context byte more, 2: one call more
static void run_ref(int w, uint8_t *c2, const uint8_t *arg, int64_t s, int64_t e) {
    const etr_lpre_ops *cap = etr_vkn_lpre_cap_ops();
    etr_lpre_ops o = *cap; o.drawc = stand_in_hookway;
    etr_vkn_lpre_run(&o, w, c2, arg, s, e);
    if (g_extra == 1) c2[0x20] ^= 1;
    if (g_extra == 2) cap->reset(NULL, 1);
}
typedef struct { uint64_t x22, fw, s, e, list, L; } blk;
// one fixture through the entry (and at =2 the game's loop + the exit); ctx = the context to run on (a copy of the fixture's)
static int one(const lp_fix *f, uint8_t *ctx, int mode, int quiet) {
    uint8_t ctx0[CTXB]; memcpy(ctx0, ctx, CTXB);
    tj->n = 0; tj->ctx = ctx == g_img + CTX ? NULL : ctx;
    const uint64_t r = etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, ctx, (uint32_t)f->chunk, (uint32_t)f->w);
    if (mode == 2 && r) {
        const blk *b = (const blk *)(uintptr_t)r;
        uint8_t *c2 = (uint8_t *)(uintptr_t)b->x22;
        if (!quiet) { CHECK(c2 != ctx); CHECK(!memcmp(c2, ctx0, 0x998)); /* (the module copies 0x998 bytes) */ CHECK(b->list == P2U(g_img + DATA)); CHECK(b->L == P2U(g_img + DATA + 0x392000)); }
        CHECK(tj->n == 0);   // (ours on the copy journals elsewhere)
        run_ref(f->w, c2, g_img + ARG, (int32_t)(uint32_t)b->s, (int32_t)(uint32_t)b->e);
        CHECK(etr_vkn_lpre_exit(c2, (uint32_t)f->w) == P2U(ctx));
    }
    CHECK(etr_vkn_lpre_exit(ctx, (uint32_t)f->w) == P2U(ctx));   // (an exit without a reference run: x22 as it was)
    return same(f, ctx, ctx0, quiet);
}
static void cells(void) { void *r = (void *)t_reset, *p = (void *)t_report; memcpy(g_img + C_RESET, &r, 8); memcpy(g_img + C_REPORT, &p, 8); }

typedef struct { int t, mode, bad; } thr;
static void *thread_main(void *a) {
    thr *T = a; static __thread jr J; tj = &J;
    uint8_t *ctx = aligned_alloc(16, CTXB + 16);
    for (int rep = 0; rep < 20; rep++)
        for (int i = T->t; i < NFIX; i += 4) {
            if (k_fix[i].w != 0 || k_fix[i].chunk) continue;   // (loop A, chunk 0; the image is read-only here)
            memcpy(ctx, g_img + CTX, CTXB);   // (the fixture's context as last built: the same for all)
            uint8_t c0[CTXB]; memcpy(c0, ctx, CTXB);
            tj->n = 0; tj->ctx = ctx;
            const uint64_t r = etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, ctx, 0, 0);
            if (r) { const blk *b = (const blk *)(uintptr_t)r; run_ref(0, (uint8_t *)(uintptr_t)b->x22, g_img + ARG, (int32_t)(uint32_t)b->s, (int32_t)(uint32_t)b->e);
                     if (etr_vkn_lpre_exit((uint8_t *)(uintptr_t)b->x22, 0) != P2U(ctx)) T->bad++; }
            (void)c0;
            break;
        }
    free(ctx);
    return NULL;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    g_img = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_img == MAP_FAILED) { printf("no image\n"); return 2; }
    if (argc > 1 && !strcmp(argv[1], "dump")) {   // the trampoline words at a pretend page 0x7f00000000, image base 0x7100000000
        uint32_t w[256] = {0}, off[6];
        etr_vkn_lpre_build(w, 0x7f00000000ull, 0x7100000000ull, 0x7e00001000ull, 0x7e00002000ull, off);
        for (int i = 0; i < 192; i++) printf("%08x%s", w[i], i % 8 == 7 ? "\n" : " ");
        return 0;
    }
    static jr J; tj = &J;
    // image: =1
    etr_vkn_lpre_test_set(g_img, 1, &k_tops);
    int okn = 0, kinds[3] = {0};
    for (int i = 0; i < NFIX; i++) { build(&k_fix[i]); const int ok = one(&k_fix[i], g_img + CTX, 1, 0); okn += ok; kinds[k_fix[i].w] += ok; CHECK(ok); }
    printf("image: %d of %d fixtures equal to the game's loop (A %d, B %d, C %d)\n", okn, NFIX, kinds[0], kinds[1], kinds[2]);
    uint64_t s0[ETR_LP_N], s1[ETR_LP_N]; etr_vkn_lpre_stats(s0);
    // verify: =2 with an honest stand-in, then with one byte / one call more
    cells();
    etr_vkn_lpre_test_set(g_img, 2, &k_tops);
    int vok = 0, armed = 0;
    for (int i = 0; i < NFIX; i++) { build(&k_fix[i]); vok += one(&k_fix[i], g_img + CTX, 2, 0); }
    etr_vkn_lpre_stats(s1);
    armed = (int)(s1[ETR_LP_CMP] - s0[ETR_LP_CMP]);
    CHECK(vok == NFIX); CHECK(armed > NFIX / 2); CHECK(s1[ETR_LP_JBAD] == s0[ETR_LP_JBAD]); CHECK(s1[ETR_LP_CBAD] == s0[ETR_LP_CBAD]); CHECK(s1[ETR_LP_SKIP] == s0[ETR_LP_SKIP]);
    void *cr; memcpy(&cr, g_img + C_RESET, 8); CHECK(cr != (void *)t_reset);   // (the shim took the cell)
    printf("verify: %d fixtures, %d compared, journal apart %llu, context apart %llu\n", vok, armed, (unsigned long long)(s1[ETR_LP_JBAD] - s0[ETR_LP_JBAD]), (unsigned long long)(s1[ETR_LP_CBAD] - s0[ETR_LP_CBAD]));
    int caught[3] = {0};
    for (g_extra = 1; g_extra <= 2; g_extra++) {
        uint64_t a[ETR_LP_N], b[ETR_LP_N]; etr_vkn_lpre_stats(a);
        int k = 0; while (k_fix[k].w != 1 || !k_fix[k].jn) k++;   // a loop B fixture with calls
        build(&k_fix[k]); one(&k_fix[k], g_img + CTX, 2, 1);
        etr_vkn_lpre_stats(b);
        caught[g_extra] = g_extra == 1 ? (int)(b[ETR_LP_CBAD] - a[ETR_LP_CBAD]) : (int)(b[ETR_LP_JBAD] - a[ETR_LP_JBAD]);
        CHECK(caught[g_extra] == 1);
    }
    g_extra = 0;
    printf("verify: a byte more caught %d, a call more caught %d\n", caught[1], caught[2]);
    // parrec: A asks it, B / C do not
    etr_vkn_lpre_test_set(g_img, 1, &k_tops);
    atomic_store(&g_pr_on, 1);
    int pa = 0, pb = 0;
    for (int i = 0; i < NFIX; i++) {
        const lp_fix *f = &k_fix[i]; build(f); int32_t n; memcpy(&n, g_img + DATA + 0x300028, 4);
        const int before = g_pr_calls; tj->n = 0; tj->ctx = NULL;
        etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, (uint32_t)f->w);
        if (f->w == 0) { pa++; CHECK(g_pr_calls == before + 1); int d = 0; for (int k = 0; k < tj->n; k++) d += tj->e[k].kind == 1; CHECK(d == (n > 5 ? 3 : 0)); }
        else { pb++; CHECK(g_pr_calls == before); }
    }
    atomic_store(&g_pr_on, 0);
    printf("parrec: loop A asked %d times (draws = its range), B / C %d times not\n", pa, pb);
    // threads
    int t0 = 0; while (k_fix[t0].w != 0 || k_fix[t0].chunk || k_fix[t0].jn < 4) t0++;
    build(&k_fix[t0]); cells();
    for (int mode = 1; mode <= 2; mode++) {
        etr_vkn_lpre_test_set(g_img, mode, &k_tops);
        pthread_t th[4]; thr T[4];
        for (int t = 0; t < 4; t++) { T[t] = (thr){t, mode, 0}; pthread_create(&th[t], NULL, thread_main, &T[t]); }
        int bad = 0; for (int t = 0; t < 4; t++) { pthread_join(th[t], NULL); bad += T[t].bad; }
        CHECK(bad == 0);
    }
    uint64_t s2[ETR_LP_N]; etr_vkn_lpre_stats(s2);
    CHECK(s2[ETR_LP_JBAD] == s1[ETR_LP_JBAD] + 1 && s2[ETR_LP_CBAD] == s1[ETR_LP_CBAD] + 1);   // (only the two planted ones)
    printf("threads: 4 x fixtures at =1 and =2, verify apart %llu (the planted ones only)\n", (unsigned long long)(s2[ETR_LP_JBAD] + s2[ETR_LP_CBAD] - s1[ETR_LP_JBAD] - s1[ETR_LP_CBAD]));
    etr_vkn_lpre_census();
    if (fails) { printf("etr_vkn_loop_pre_test: %d of %d checks FAILED\n", fails, checks); return 1; }
    printf("etr_vkn_loop_pre_test: %d checks passed\n", checks);
    return 0;
}
