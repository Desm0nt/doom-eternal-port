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
//   tramp    the trampoline words (etr_vkn_lpre_build) for a disassembly check (`dump`);
//   preorder [5.14 30.11] DM_VK_NATIVE_PREORDER=1 on every fixture against the same fixture at 0: the same draw units (reset, W_Draw_C with
//            the context's 0x6b8 / 0x6bc and the binding in force at it, report) as a permutation, each group contiguous, the engine's
//            order inside a group, no more binds than groups + 1, the context after the call the same (0x410 may be marked -1), the
//            binding in force after the call the same; probation (the first calls in the engine's order), a draw of another class turns
//            the kind off (the engine's order again), =2 the engine's order with the grouping counted; TSan with the threads.
//            [5.5f.12 2.12] (review 14) the class decided before recording: etr_vkn_sort_class here is the test's model (by the state
//            word of the binding: g_cls, or a "keep" word); the FIRST call with a draw the model calls "keep" (every draw, or one program's)
//            is recorded in the engine's order - that very call's journal = the game's (the old code grouped it and only turned the kind off
//            for the next calls) - and the kind stays on; a draw the model calls fine that reports "keep" turns the kind off as before
//            (mispredicted, counted); 16 calls predicted bad whose draws all report fine switch the prediction of the kind off.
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
#define CHECK_EQ_I(a, b) do { checks++; const long long a_ = (a), b_ = (b); if (a_ != b_) FAIL("%s:%d: %s = %lld, want %lld", __FILE__, __LINE__, #a, a_, b_); } while (0)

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
typedef struct { lp_fje e[1024]; int n; const uint8_t *ctx; uint64_t x[1024][4], bp, bf; } jr;   // [5.14] x: per W_Draw_C ctx+0x6b8, +0x6bc, the bound P / fmt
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
static int g_cls = 1;   // [5.14] the class the stand-in draw path reports (1 = depth "min")
// [5.5f.12] the test's class model (the draw path's etr_vkn_sort_class): by the state word - g_bad_word "keep", else g_cls (3: by a bit of
// the word); g_lie 1: the draws report "keep" where the model says g_cls, 2: the model says "keep", the draws g_cls
static uint64_t g_bad_word; static int g_lie;
static int cls_of_word(uint64_t word) { if (g_bad_word && word == g_bad_word) return 0; return g_cls == 3 ? 1 + (int)(word >> 3 & 1) : g_cls; }
int etr_vkn_sort_class(uint64_t word, uint32_t nrt, int writer, int fs_storage, int mode) { (void)nrt; (void)writer; (void)fs_storage; (void)mode; return g_lie == 2 ? 0 : cls_of_word(word); }
static void t_drawc(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base) {
    const uint64_t a[10] = {P2U(st), P2U(rec), P2U(P), (uint64_t)(uint32_t)n << 32, P2U(geo), x7, 0, 0, (uint64_t)base << 32, fnv(par, 16)};
    if (tj && tj->n < 1024) { const uint8_t *cx = st - 0x110; uint32_t a6, a7; memcpy(&a6, cx + 0x6b8, 4); memcpy(&a7, cx + 0x6bc, 4);
                              tj->x[tj->n][0] = a6; tj->x[tj->n][1] = a7; tj->x[tj->n][2] = tj->bp; tj->x[tj->n][3] = tj->bf; }
    jl(1, a, 10, 0xf7);
    if (etr_vkn_lpre_po_on()) etr_vkn_lpre_po_class(g_lie == 1 ? 0 : g_cls == 3 ? 1 + (tj ? tj->n & 1 : 0) : g_bad_word ? cls_of_word(x7) : g_cls);   // ([5.5f.12] x7: the record's program word = the bind's)
}
static void t_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { const uint64_t a[4] = {P2U(st), P2U(P), P2U(fmt), x3}; if (tj) { tj->bp = nrm(P2U(P)); tj->bf = nrm(P2U(fmt)); } jl(2, a, 4, 0xf); }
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

// ---------------------------------------------------------------- [5.14] the grouped order against the engine's
typedef struct { int reset; lp_fje d; uint64_t x[4]; int rep; uint64_t raddr; uint32_t key; } unit;
static int units(const jr *j, unit *u) {
    int n = 0;
    for (int i = 0; i < j->n && i < 1024; i++) {
        if (j->e[i].kind != 1) continue;
        unit *x = &u[n++]; memset(x, 0, sizeof *x);
        x->reset = i > 0 && j->e[i - 1].kind == 3; x->d = j->e[i]; memcpy(x->x, j->x[i], sizeof x->x);
        if (i + 1 < j->n && j->e[i + 1].kind == 4) { x->rep = 1; x->raddr = j->e[i + 1].a[2]; }
        const uint32_t slot = (uint32_t)(x->d.a[8] >> 32) & 0x3fff;
        x->key = (uint32_t)(fnv(&x->x[2], 16) & 0xfffffff) ^ ((uint32_t)(x->x[1] != 0xffffffffu) << 28) ^ ((uint32_t)(slot != 0) << 29);
    }
    return n;
}
static int same_unit(const unit *a, const unit *b) { return a->reset == b->reset && a->rep == b->rep && a->raddr == b->raddr && a->d.kind == b->d.kind && !memcmp(a->d.a, b->d.a, sizeof a->d.a) && !memcmp(a->x, b->x, sizeof a->x); }
static jr g_j0;
static int g_po_moved;   // fixtures whose order changed
// fixture f at PREORDER=1 against itself at 0 (the image is the fixture's; the context its copy). quiet: the bad-class probe
static int po_cmp(const lp_fix *f) {
    static unit u0[1024], u1[1024]; static uint8_t c0[CTXB], c1[CTXB], cin[CTXB];
    build(f); memcpy(cin, g_img + CTX, CTXB);
    etr_vkn_lpre_test_preorder(0, 0);
    tj->n = 0; tj->ctx = NULL; tj->bp = tj->bf = 0;
    etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, (uint32_t)f->w);
    g_j0 = *tj; memcpy(c0, g_img + CTX, CTXB);
    const int ok0 = same(f, g_img + CTX, cin, 0);   // (=0 is the game's loop)
    build(f);
    etr_vkn_lpre_test_preorder(1, 0);
    tj->n = 0; tj->ctx = NULL; tj->bp = tj->bf = 0;
    etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, (uint32_t)f->w);
    memcpy(c1, g_img + CTX, CTXB);
    const int n0 = units(&g_j0, u0), n1 = units(tj, u1);
    int ok = ok0 && n0 == n1;
    if (n0 != n1) FAIL("preorder %c %#llx: %d draws, the engine's order %d", "ABC"[f->w], (unsigned long long)f->seed, n1, n0);
    int map[1024], used[1024] = {0}, moved = 0;
    for (int i = 0; ok && i < n1; i++) {
        int m = -1; for (int k = 0; k < n0 && m < 0; k++) if (!used[k] && same_unit(&u1[i], &u0[k])) m = k;
        if (m < 0) { ok = 0; FAIL("preorder %c %#llx: draw %d of the grouped order (key %#x, 6b8 %llx 6bc %llx) has no equal in the engine's order", "ABC"[f->w], (unsigned long long)f->seed, i,
                                  u1[i].key, (unsigned long long)u1[i].x[0], (unsigned long long)u1[i].x[1]); break; }
        used[m] = 1; map[i] = m; moved |= m != i;
    }
    for (int i = 0; ok && i < n1; i++) for (int k = i + 1; k < n1; k++) {
        if (u1[k].key == u1[i].key && map[k] < map[i]) { ok = 0; FAIL("preorder %c %#llx: group %#x not in the engine's order (%d before %d)", "ABC"[f->w], (unsigned long long)f->seed, u1[i].key, map[i], map[k]); break; }
        if (k > i + 1 && u1[k].key == u1[i].key && u1[k - 1].key != u1[i].key) { ok = 0; FAIL("preorder %c %#llx: group %#x split", "ABC"[f->w], (unsigned long long)f->seed, u1[i].key); break; }
    }
    int ng = 0, np0 = 0, np1 = 0;
    for (int i = 0; i < n1; i++) { int seen = 0; for (int k = 0; k < i; k++) seen |= u1[k].key == u1[i].key; ng += !seen; }
    for (int i = 0; i < g_j0.n; i++) np0 += g_j0.e[i].kind == 2;
    for (int i = 0; i < tj->n; i++) np1 += tj->e[i].kind == 2;
    if (np1 > ng + 1 && np1 > np0) { ok = 0; FAIL("preorder %c %#llx: %d binds for %d groups (the engine's order %d)", "ABC"[f->w], (unsigned long long)f->seed, np1, ng, np0); }
    if (tj->bp != g_j0.bp || tj->bf != g_j0.bf) { ok = 0; FAIL("preorder %c %#llx: the binding after the call differs", "ABC"[f->w], (unsigned long long)f->seed); }
    for (int k = 0; ok && k < CTXB; k++) if (c1[k] != c0[k] && !(k >= 0x410 && k < 0x414 && c1[k] == 0xff)) { ok = 0; FAIL("preorder %c %#llx: ctx+%#x grouped %02x, the engine's order %02x", "ABC"[f->w], (unsigned long long)f->seed, k, c1[k], c0[k]); }
    g_po_moved += ok && moved;
    CHECK(ok);
    return ok;
}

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
    // [5.14 30.11] preorder
    etr_vkn_lpre_test_set(g_img, 1, &k_tops);
    uint64_t p0[ETR_PO_N], p1[ETR_PO_N]; etr_vkn_lpre_po_stats(p0);
    int pok = 0;
    for (int i = 0; i < NFIX; i++) pok += po_cmp(&k_fix[i]);
    etr_vkn_lpre_po_stats(p1);
    CHECK(pok == NFIX); CHECK(g_po_moved >= 10); CHECK(p1[ETR_PO_BAD] == p0[ETR_PO_BAD]); CHECK(p1[ETR_PO_GROUPED] > p0[ETR_PO_GROUPED]);
    CHECK(p1[ETR_PO_CH_GRP] - p0[ETR_PO_CH_GRP] <= p1[ETR_PO_CH_ENG] - p0[ETR_PO_CH_ENG]);
    printf("preorder: %d of %d fixtures = the engine's order as a permutation (order changed in %d), calls grouped %llu, key changes engine %llu -> grouped %llu, end rebinds %llu\n",
           pok, NFIX, g_po_moved, (unsigned long long)(p1[ETR_PO_GROUPED] - p0[ETR_PO_GROUPED]), (unsigned long long)(p1[ETR_PO_CH_ENG] - p0[ETR_PO_CH_ENG]),
           (unsigned long long)(p1[ETR_PO_CH_GRP] - p0[ETR_PO_CH_GRP]), (unsigned long long)(p1[ETR_PO_REBIND] - p0[ETR_PO_REBIND]));
    // probation, the bad class, =2: a loop A fixture whose grouped order differs
    int fa = -1;
    for (int i = 0; i < NFIX && fa < 0; i++) { if (k_fix[i].w != 0) continue; const int m0 = g_po_moved; po_cmp(&k_fix[i]); if (g_po_moved > m0) fa = i; }
    CHECK(fa >= 0);
    if (fa >= 0) {
        const lp_fix *f = &k_fix[fa];
        etr_vkn_lpre_test_preorder(1, 2);
        int eng = 0;
        for (int c = 0; c < 3; c++) { build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0; tj->ctx = NULL;
            etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0); eng += same(f, g_img + CTX, ci, 1); }
        CHECK_EQ_I(eng, 2);   // two probation calls in the engine's order, the third grouped
        // [5.5f.12] every draw "keep" (the model knows it): THIS call in the engine's order, the kind stays on (the old code grouped it)
        g_cls = 0;
        uint64_t b0[ETR_PO_N], b1[ETR_PO_N]; etr_vkn_lpre_po_stats(b0);
        { build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0; etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
          CHECK(same(f, g_img + CTX, ci, 0)); }
        g_cls = 1;
        etr_vkn_lpre_po_stats(b1); CHECK(b1[ETR_PO_BAD] > b0[ETR_PO_BAD]); CHECK_EQ_I(b1[ETR_PO_PRED] - b0[ETR_PO_PRED], 1); CHECK_EQ_I(b1[ETR_PO_MISPRED] - b0[ETR_PO_MISPRED], 0);
        int after = 0;
        for (int c = 0; c < 3; c++) { build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0;
            etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0); after += same(f, g_img + CTX, ci, 1); }
        CHECK_EQ_I(after, 0);   // grouped again
        // one program's draws "keep", first seen in this call (its state word): this call in the engine's order
        int nbad = 0;
        { build(f); tj->n = 0; etr_vkn_lpre_test_preorder(0, 0); etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0); etr_vkn_lpre_test_preorder(1, 0);
          uint64_t first = 0; int seen = 0;
          for (int k = 0; k < tj->n && k < 1024; k++) if (tj->e[k].kind == 1 && !seen) { first = tj->e[k].a[5]; seen = 1; }
          for (int k = 0; k < tj->n && k < 1024; k++) if (tj->e[k].kind == 2 && tj->e[k].a[3] != first) g_bad_word = tj->e[k].a[3];   // the last bind of another program than the first draw's
          for (int k = 0; k < tj->n && k < 1024; k++) nbad += tj->e[k].kind == 1 && tj->e[k].a[5] == g_bad_word; }
        CHECK(g_bad_word != 0 && nbad > 0);
        { uint64_t k0[ETR_PO_N], k1[ETR_PO_N]; etr_vkn_lpre_po_stats(k0);
          build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0; etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
          CHECK(same(f, g_img + CTX, ci, 0));   // the call where the "keep" draw first appears: the engine's order
          etr_vkn_lpre_po_stats(k1); CHECK_EQ_I(k1[ETR_PO_BAD] - k0[ETR_PO_BAD], nbad); CHECK_EQ_I(k1[ETR_PO_PRED] - k0[ETR_PO_PRED], 1); CHECK_EQ_I(k1[ETR_PO_MISPRED] - k0[ETR_PO_MISPRED], 0); }
        g_bad_word = 0;
        // the model wrong the dangerous way (a draw reports "keep" where it said fine): the kind off for good, as 5.14 (mispredicted)
        g_lie = 1;
        { uint64_t l0[ETR_PO_N], l1[ETR_PO_N]; etr_vkn_lpre_po_stats(l0); build(f); tj->n = 0; etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
          etr_vkn_lpre_po_stats(l1); CHECK(l1[ETR_PO_MISPRED] > l0[ETR_PO_MISPRED]); CHECK(l1[ETR_PO_BAD] > l0[ETR_PO_BAD]); }
        g_lie = 0;
        int after2 = 0;
        for (int c = 0; c < 3; c++) { build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0;
            etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0); after2 += same(f, g_img + CTX, ci, 1); }
        CHECK_EQ_I(after2, 3);
        // the model wrong the safe way (says "keep", the draws report fine): 16 calls in the engine's order, then its prediction off (grouped)
        etr_vkn_lpre_test_preorder(1, 0); g_lie = 2;
        int safe = 0;
        for (int c = 0; c < 17; c++) { build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0;
            etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0); const int sm = same(f, g_img + CTX, ci, 1); safe += sm; if (c == 16) CHECK(!sm); }
        CHECK_EQ_I(safe, 16);
        g_lie = 0;
        printf("preorder [5.5f.12]: a call whose draws the model calls \"keep\" (all / one program's, first seen) recorded in the engine's order, the kind on (grouped after: %d of 3); "
               "mispredicted -> the kind off (%d of 3 in the engine's order); the model wrong the safe way: %d calls, then its prediction off\n", 3 - after, after2, safe);
        etr_vkn_lpre_test_preorder(1, 0); g_cls = 3;   // "min" and "max" draws in one call: bad too (min after max is not max after min)
        { uint64_t m0[ETR_PO_N], m1[ETR_PO_N]; etr_vkn_lpre_po_stats(m0); build(f); tj->n = 0; etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
          etr_vkn_lpre_po_stats(m1); CHECK(m1[ETR_PO_BAD] > m0[ETR_PO_BAD]); }
        etr_vkn_lpre_test_preorder(2, 0);   // =2: the engine's order, counted
        uint64_t v0[ETR_PO_N], v1[ETR_PO_N]; etr_vkn_lpre_po_stats(v0);
        g_cls = 1; build(f); uint8_t ci[CTXB]; memcpy(ci, g_img + CTX, CTXB); tj->n = 0;
        etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
        CHECK(same(f, g_img + CTX, ci, 0));
        etr_vkn_lpre_po_stats(v1);
        CHECK(v1[ETR_PO_CALLS] == v0[ETR_PO_CALLS] + 1 && v1[ETR_PO_GROUPED] == v0[ETR_PO_GROUPED] && v1[ETR_PO_CHECKED] > v0[ETR_PO_CHECKED]);
        CHECK(v1[ETR_PO_CH_GRP] - v0[ETR_PO_CH_GRP] < v1[ETR_PO_CH_ENG] - v0[ETR_PO_CH_ENG]);
        printf("preorder: probation %d calls in the engine's order, a bad class -> grouped again %d of 3, =2 the engine's order (key changes %llu -> %llu)\n", eng, 3 - after,
               (unsigned long long)(v1[ETR_PO_CH_ENG] - v0[ETR_PO_CH_ENG]), (unsigned long long)(v1[ETR_PO_CH_GRP] - v0[ETR_PO_CH_GRP]));
    }
    // a shared occlusion slot: every record of a loop A fixture gets slot 0x123 - the record the engine's order reports last stays last
    // (the call is left in the engine's order where grouping would move it)
    { static unit u0[1024], u1[1024]; static jr J0; int tried = 0, lastok = 0;
      uint64_t z0[ETR_PO_N], z1[ETR_PO_N]; etr_vkn_lpre_po_stats(z0);
      for (int i = 0; i < NFIX; i++) {
        const lp_fix *f = &k_fix[i]; if (f->w != 0) continue;
        for (int mode = 0; mode <= 1; mode++) {
            build(f); int32_t n; memcpy(&n, g_img + DATA + 0x300028, 4);
            for (int j = 0; j < n; j++) { uint64_t q1; memcpy(&q1, g_img + DATA + 0x280030 + 32 * j + 8, 8); q1 = (q1 & ~(0xffffull << 14)) | 0x123ull << 14; memcpy(g_img + DATA + 0x280030 + 32 * j + 8, &q1, 8); }
            etr_vkn_lpre_test_preorder(mode, 0); g_cls = 1;
            tj->n = 0; tj->ctx = NULL; tj->bp = tj->bf = 0;
            etr_vkn_lpre_entry(g_img + JOB, g_img + ARG, g_img + CTX, (uint32_t)f->chunk, 0);
            if (!mode) J0 = *tj;
        }
        const int n0 = units(&J0, u0), n1 = units(tj, u1);
        if (n0 < 2) continue;
        tried++; CHECK(n0 == n1);
        const int ok = n0 == n1 && same_unit(&u0[n0 - 1], &u1[n1 - 1]) && u1[n1 - 1].rep; CHECK(ok); lastok += ok;
      }
      etr_vkn_lpre_po_stats(z1);
      CHECK(z1[ETR_PO_SLOT] > z0[ETR_PO_SLOT]);
      printf("preorder: one slot shared by every draw of %d loop A fixtures: the engine's last bracket stays last in %d, calls left in the engine's order for it %llu\n",
             tried, lastok, (unsigned long long)(z1[ETR_PO_SLOT] - z0[ETR_PO_SLOT])); }
    // threads at =1 grouped (TSan: the buffers and the check state are per thread)
    build(&k_fix[t0]);
    etr_vkn_lpre_test_preorder(1, 0); g_cls = 1;
    { pthread_t th[4]; thr T[4];
      for (int t = 0; t < 4; t++) { T[t] = (thr){t, 1, 0}; pthread_create(&th[t], NULL, thread_main, &T[t]); }
      for (int t = 0; t < 4; t++) pthread_join(th[t], NULL); }
    etr_vkn_lpre_test_preorder(0, 0);
    etr_vkn_lpre_census();
    if (fails) { printf("etr_vkn_loop_pre_test: %d of %d checks FAILED\n", fails, checks); return 1; }
    printf("etr_vkn_loop_pre_test: %d checks passed\n", checks);
    return 0;
}
