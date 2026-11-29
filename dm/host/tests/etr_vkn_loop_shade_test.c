// [ETERNAL route B 2.4 28.11] Host test of dm/host/hle_etr_vkn_loop_shade.c: our own surface loops of the shading pass against the GAME'S
// OWN CODE. etr_vkn_loop_shade_fix.inc (made by etr_vkn_loop_shade_ref.py: unicorn runs the six loops L1 / L2 / L3 x Q / N of
// RB_DrawModelSurfaces in main.raw on generated lists) holds, per fixture, the memory (xorshift fills + overrides), the journal of the
// loop's callees (W_Draw_B / W_DrawInd with their stack slots and a hash of the 16 bytes, the bind 0x328a7fc, the query end 0x3302870,
// ResetCounter, SetRenderEnable, SetRenderEnableConditional; pointers into the fake image as offsets) and every byte the original
// changed in the context, the ring owners, the model table and the ring counter. Here the same memory is built in a fake image and:
//   image    DM_VK_NATIVE_OWNLOOP_SHADE=1 through etr_vkn_lshd_entry: journal + bytes equal the original's, all fixtures;
//   verify   =2: the entry runs ours on a copy and hands the copy for the game's loop with the frame's st / command-buffer slots on it; a
//            stand-in "game's loop" (ours through the capture points, real ring slots and table writes, its exit block left to the exit
//            stub) is compared at the exit: 0 apart, then ours for real = the fixture's journal and context; a stand-in with one byte
//            more, one call more, one table entry off is caught;
//   debug    the engine's debug cvar on: the Q loops hand back to the game's loop, the N loops do not;
//   threads  4 threads x a fixture at =1 and =2 on their own contexts (TSan: the journal / verify state is per thread);
//   tramp    the trampoline words (etr_vkn_lshd_build) for a disassembly check (`dump`).
// Build + run: dm/host/tests/etr_vkn_loop_shade_test.sh (or the block in etr_vkn_test.sh).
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
#include "../hle_etr_vkn_loop_shade.h"

typedef struct { uint32_t off, size; uint64_t seed; } ls_ffl;
typedef struct { uint32_t off, size; uint64_t val; int isptr; } ls_fov;
typedef struct { int kind; uint64_t a[10]; } ls_fje;
typedef struct { uint32_t off; uint8_t b; } ls_fmd;
typedef struct { int w; uint64_t seed; int s, e, fwd, f0, fn, o0, on, j0, jn, m0, mn; } ls_fix;   // fwd: the loader's fwd_direct on (the phone)
#include "etr_vkn_loop_shade_fix.inc"

enum { SIZE = 0x8400000, DATA = 0x7a00000, ARG = DATA + 0x390000, CTX = DATA + 0x391000, CTXB = 0x9a0, OWN = DATA + 0x1b0000, TAB = DATA + 0x1c0000,
       G_CNT = 0x788a888, G_DBG = 0x78d07c0, DBG = DATA + 0x39b000, C_RESET = 0x76b0000, C_REN = 0x76b0010, C_RENC = 0x76b0018 };
enum { NFIX = sizeof k_fix / sizeof k_fix[0] };
static const struct { uint32_t a, n; } k_track[4] = {{CTX, CTXB}, {OWN, 16 * 20}, {TAB, 8 * 4}, {G_CNT, 8}};
static const uint32_t k_pend[3] = {0x50, 0x58, 0x58};
static const char *const k_wn[6] = {"L1Q", "L2Q", "L3Q", "L1N", "L2N", "L3N"};
static uint8_t *g_img;
static _Atomic int fails, checks;   // (the threads check too)
#define FAIL(...) do { fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } while (0)
#define CHECK(c) do { checks++; if (!(c)) FAIL("%s:%d: %s", __FILE__, __LINE__, #c); } while (0)

static uint64_t xs(uint64_t *s) { uint64_t x = *s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }
static void build(const ls_fix *f) {
    etr_vkn_lshd_test_fwd(f->fwd);
    memset(g_img + DATA, 0, 0x3b0000);
    for (int k = 0; k < f->fn; k++) {
        const ls_ffl *l = &k_ffl[f->f0 + k]; uint64_t s = l->seed;
        for (uint32_t o = 0; o < l->size; o += 8) { const uint64_t v = xs(&s); memcpy(g_img + l->off + o, &v, l->size - o < 8 ? l->size - o : 8); }
    }
    for (int k = 0; k < f->on; k++) {
        const ls_fov *o = &k_fov[f->o0 + k];
        const uint64_t v = o->isptr ? (uint64_t)(uintptr_t)g_img + o->val : o->val;
        memcpy(g_img + o->off, &v, o->size);
    }
}

// ---------------------------------------------------------------- the test's callees: a journal (per thread)
typedef struct { ls_fje e[2048]; int n; const uint8_t *ctx; } jr;
static __thread jr *tj;
static uint64_t fnv(const void *p, uint64_t n) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static uint64_t nrm(uint64_t v) {
    if (tj && tj->ctx && v >= (uint64_t)(uintptr_t)tj->ctx && v < (uint64_t)(uintptr_t)tj->ctx + CTXB) return 0xF000000000000000ull | (CTX + (v - (uint64_t)(uintptr_t)tj->ctx));
    return v >= (uint64_t)(uintptr_t)g_img && v < (uint64_t)(uintptr_t)g_img + SIZE ? 0xF000000000000000ull | (v - (uint64_t)(uintptr_t)g_img) : v;
}
static void jl(int k, const uint64_t *a, int na, unsigned pm) {
    if (!tj) return;
    if (tj->n < 2048) { ls_fje *e = &tj->e[tj->n]; memset(e, 0, sizeof *e); e->kind = k; for (int i = 0; i < na; i++) e->a[i] = pm >> i & 1 ? nrm(a[i]) : a[i]; }
    tj->n++;
}
#define P2U(p) ((uint64_t)(uintptr_t)(p))
static void t_draw(int ind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint64_t s0, uint32_t s1, uint64_t s2) {
    const uint64_t a[10] = {P2U(st), P2U(rec), P2U(P), (uint64_t)(uint32_t)n << 32, P2U(geo), x7, s0, s1, s2, fnv(par, 16)};
    jl(ind ? 2 : 1, a, 10, 0x17);
}
static void t_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3) { const uint64_t a[4] = {P2U(st), P2U(P), P2U(fmt), x3}; jl(3, a, 4, 0xf); }
static void t_reset(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; jl(4, a, 2, 1); }
static void t_ren(void *cb, int k) { const uint64_t a[2] = {P2U(cb), (uint32_t)k}; jl(5, a, 2, 1); }
static void t_renc(void *cb, int k, uint64_t ad) { const uint64_t a[3] = {P2U(cb), (uint32_t)k, ad}; jl(6, a, 3, 1); }
static void t_flush(uint8_t *ctx, int64_t ring) { const uint64_t a[2] = {P2U(ctx), (uint64_t)ring}; jl(7, a, 2, 1); }
static const etr_lshd_ops k_tops = {t_draw, t_prog, t_reset, t_ren, t_renc, t_flush, 0};

static int same_journal(const ls_fix *f, int quiet) {
    int ok = tj->n == f->jn;
    if (!ok && !quiet) FAIL("fixture %s %#llx: %d calls, the game's %d", k_wn[f->w], (unsigned long long)f->seed, tj->n, f->jn);
    for (int i = 0; ok && i < f->jn; i++) {
        const ls_fje *x = &tj->e[i], *y = &k_fje[f->j0 + i];
        if (x->kind != y->kind || memcmp(x->a, y->a, sizeof x->a)) {
            ok = 0;
            if (!quiet) FAIL("fixture %s %#llx call %d: ours kind %d %llx %llx %llx %llx %llx %llx %llx, the game's kind %d %llx %llx %llx %llx %llx %llx %llx", k_wn[f->w],
                             (unsigned long long)f->seed, i, x->kind, (unsigned long long)x->a[0], (unsigned long long)x->a[1], (unsigned long long)x->a[2], (unsigned long long)x->a[3],
                             (unsigned long long)x->a[6], (unsigned long long)x->a[7], (unsigned long long)x->a[9], y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1],
                             (unsigned long long)y->a[2], (unsigned long long)y->a[3], (unsigned long long)y->a[6], (unsigned long long)y->a[7], (unsigned long long)y->a[9]);
        }
    }
    return ok;
}
// the bytes of the tracked regions as the original left them (k = 0: the context only); before = the image as built
static int same_bytes(const ls_fix *f, const uint8_t *ctx, uint8_t *const before[4], int nreg, int quiet) {
    int ok = 1;
    for (int r = 0; r < nreg && ok; r++) {
        uint8_t want[CTXB]; memcpy(want, before[r], k_track[r].n);
        for (int k = 0; k < f->mn; k++) { const ls_fmd *m = &k_fmd[f->m0 + k]; if (m->off >= k_track[r].a && m->off < k_track[r].a + k_track[r].n) want[m->off - k_track[r].a] = m->b; }
        const uint8_t *have = r == 0 ? ctx : g_img + k_track[r].a;
        for (uint32_t k = 0; ok && k < k_track[r].n; k++)
            if (have[k] != want[k]) { ok = 0; if (!quiet) FAIL("fixture %s %#llx: main+%#x ours %02x the game's %02x", k_wn[f->w], (unsigned long long)f->seed, k_track[r].a + k, have[k], want[k]); }
    }
    return ok;
}

// the 1.1b caller scope (hle_etr_vkn_stack.c): stand-ins
uint64_t etr_vkn_caller_enter(uint64_t ra) { return ra; }
void etr_vkn_caller_leave(uint64_t *prev) { (void)prev; }

static int g_thr;     // the threads phase: the ring counter is shared
// [cull4 28.11] the compute cull's door as our loop calls it (the module: etr_vkn_ncull_test.cpp): the record runs our W_DrawInd reads; the
// safety latch's answer (1 = full lists). (Not journalled in the threads phase.)
static int g_site_full, g_site_n; static uint64_t g_site_a[512]; static int32_t g_site_c[512];
int etr_vkn_ncull_site(uint64_t ind0, int32_t n) {
    if (g_thr) return 0;
    if (g_site_n < 512) { g_site_a[g_site_n] = ind0; g_site_c[g_site_n] = n; }
    g_site_n++;
    return g_site_full;
}
// [cullperf 29.11] DM_VK_NATIVE_CULL_MIN's bar as our loop asks it (1 = every surface below it: the pre-pass fed no packet)
static int g_small, g_small_n;
int etr_vkn_ncull_small_run(const uint8_t *geo, int32_t n) { (void)geo; if (g_thr) return 0; g_small_n += n; return g_small; }
static int g_extra;   // 1: one context byte more, 2: one call more, 3: a model table entry off
// the stand-in of the game's loop on the copy: ours through the capture points (real ring slots, real table writes), no exit block
static void run_ref(int w, uint8_t *c2, const uint8_t *arg, int32_t s, int32_t e, uint8_t *fsp, uint64_t *x27, uint64_t *x28) {
    etr_lshd_ops o = *etr_vkn_lshd_cap_ops(); o.virt = 0;
    uint64_t pend, cnt = 0; int64_t ring;
    if (!g_thr) memcpy(&cnt, g_img + G_CNT, 8);
    etr_vkn_lshd_run_body(&o, w, c2, arg, s, e, &pend, &ring);
    if (!g_thr) memcpy(g_img + G_CNT, &cnt, 8);   // (its slots given back: ours for real then takes the fixture's)
    if (w < 3) { memcpy(fsp + k_pend[w % 3], &pend, 8); if (w % 3 == 2) *x28 = (uint64_t)ring; else *x27 = (uint64_t)ring; }
    if (g_extra == 1) c2[0x20] ^= 1;
    if (g_extra == 2) o.reset(NULL, 1);
    if (g_extra == 3) { uint8_t *t; memcpy(&t, arg + 0x118, 8); for (int k = 0; k < 4; k++) t[0x201f8 + 8 * k] ^= 1; }   // (every model of the fixture)
}
static void frame(uint8_t *fsp, uint8_t *ctx) { const uint64_t a = P2U(ctx + 0x6c8), b = P2U(ctx + 0x110); memset(fsp, 0x51, 0x100); memcpy(fsp + 0x80, &a, 8); memcpy(fsp + 0x88, &b, 8); }
// one fixture through the entry (and at =2 the game's loop + the exit); ctx = the context to run on
static int one(const ls_fix *f, uint8_t *ctx, int mode, int nreg, int quiet) {
    uint8_t *before[4]; for (int r = 0; r < 4; r++) { before[r] = malloc(k_track[r].n); memcpy(before[r], r == 0 ? ctx : g_img + k_track[r].a, k_track[r].n); }
    uint8_t fsp[0x100] __attribute__((aligned(16))); frame(fsp, ctx);
    tj->n = 0; tj->ctx = ctx == g_img + CTX ? NULL : ctx;
    const uint64_t r = etr_vkn_lshd_entry(ctx, g_img + ARG, (uint32_t)f->w, f->s, f->e, fsp);
    if (mode == 2) {
        CHECK(r > 1);
        uint8_t *c2 = (uint8_t *)(uintptr_t)r;
        if (r > 1) {
            if (!quiet) { CHECK(c2 != ctx); CHECK(!memcmp(c2, before[0], 0x998)); uint64_t a; memcpy(&a, fsp + 0x80, 8); CHECK(a == P2U(c2 + 0x6c8)); memcpy(&a, fsp + 0x88, 8); CHECK(a == P2U(c2 + 0x110)); }
            CHECK(tj->n == 0);   // (ours on the copy journals elsewhere)
            uint64_t x27 = 0x2727, x28 = 0x2828;
            run_ref(f->w, c2, g_img + ARG, f->s, f->e, fsp, &x27, &x28);
            CHECK(etr_vkn_lshd_exit(c2, (uint32_t)f->w, x27, x28, fsp) == P2U(ctx));
            uint64_t a; memcpy(&a, fsp + 0x80, 8); CHECK(a == P2U(ctx + 0x6c8));
        }
    } else CHECK(r == 0);
    const int ok = same_journal(f, quiet) & same_bytes(f, ctx, before, nreg, quiet);
    for (int k = 0; k < 4; k++) free(before[k]);
    return ok;
}
static void cells(void) { void *a = (void *)t_reset, *b = (void *)t_ren, *c = (void *)t_renc; memcpy(g_img + C_RESET, &a, 8); memcpy(g_img + C_REN, &b, 8); memcpy(g_img + C_RENC, &c, 8); }

typedef struct { int t, mode, fix, bad; } thr;
static void *thread_main(void *a) {
    thr *T = a; static __thread jr J; tj = &J;
    const ls_fix *f = &k_fix[T->fix];
    uint8_t *ctx = aligned_alloc(16, CTXB + 16), *arg = aligned_alloc(16, 0x200), *tab = calloc(1, 0x20300);   // (own model table: the chunks of
    memcpy(arg, g_img + ARG, 0x200); memcpy(arg + 0x118, &tab, 8);                                          //  the game never share a model)
    for (int rep = 0; rep < 50; rep++) {
        memcpy(ctx, g_img + CTX, CTXB);
        uint8_t fsp[0x100] __attribute__((aligned(16))); frame(fsp, ctx);
        tj->n = 0; tj->ctx = ctx;
        const uint64_t r = etr_vkn_lshd_entry(ctx, arg, (uint32_t)f->w, f->s, f->e, fsp);
        if (T->mode == 2) {
            if (r <= 1) { T->bad++; continue; }
            uint64_t x27 = 0, x28 = 0;
            run_ref(f->w, (uint8_t *)(uintptr_t)r, arg, f->s, f->e, fsp, &x27, &x28);
            if (etr_vkn_lshd_exit((uint8_t *)(uintptr_t)r, (uint32_t)f->w, x27, x28, fsp) != P2U(ctx)) T->bad++;
        } else if (r) T->bad++;
        if (tj->n != f->jn) T->bad++;
    }
    free(ctx); free(arg); free(tab);
    return NULL;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    g_img = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_img == MAP_FAILED) { printf("no image\n"); return 2; }
    if (argc > 1 && !strcmp(argv[1], "dump")) {   // the trampoline words at a pretend page, image base 0x7100000000
        static uint32_t w[1024]; uint32_t off[12];
        const int n = etr_vkn_lshd_build(w, 0x7f00000000ull, 0x7100000000ull, 0x7e00001000ull, 0x7e00002000ull, off);
        for (int i = 0; i < n; i++) printf("%08x%s", w[i], i % 8 == 7 ? "\n" : " ");
        return 0;
    }
    static jr J; tj = &J;
    // image: =1
    etr_vkn_lshd_test_set(g_img, 1, &k_tops);
    int okn = 0, kinds[6] = {0}, nj = 0;
    for (int i = 0; i < NFIX; i++) { build(&k_fix[i]); const int ok = one(&k_fix[i], g_img + CTX, 1, 4, 0); okn += ok; kinds[k_fix[i].w] += ok; nj += k_fix[i].jn; CHECK(ok); }
    int nf = 0, cb_ = 0;   // [2.4b] the phone's case: fwd_direct fixtures, and their conditional draws that are W_Draw_B (slot != 0x4000)
    for (int i = 0; i < NFIX; i++) { if (!k_fix[i].fwd) continue; nf++; for (int m = 1; m < k_fix[i].jn; m++) if (k_fje[k_fix[i].j0 + m - 1].kind == 6) { CHECK(k_fje[k_fix[i].j0 + m].kind == 1); cb_++; } }
    CHECK(nf == NFIX / 2 && cb_ > 20);
    printf("fwd_direct: %d fixtures with the loader's patch, %d conditional draws in the game's journals are W_Draw_B\n", nf, cb_);
    printf("image: %d of %d fixtures equal to the game's loops (L1Q %d L2Q %d L3Q %d L1N %d L2N %d L3N %d; %d calls)\n", okn, NFIX, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], kinds[5], nj);
    uint64_t s0[ETR_LSC_N], s1[ETR_LSC_N]; etr_vkn_lshd_stats(s0);
    // verify: =2 with an honest stand-in, then with one byte / one call / one table entry off
    cells();
    etr_vkn_lshd_test_set(g_img, 2, &k_tops);
    int vok = 0;
    for (int i = 0; i < NFIX; i++) { build(&k_fix[i]); vok += one(&k_fix[i], g_img + CTX, 2, 1, 0); }
    etr_vkn_lshd_stats(s1);
    const int armed = (int)(s1[ETR_LSC_CMP] - s0[ETR_LSC_CMP]);
    CHECK(vok == NFIX); CHECK(armed == NFIX); CHECK(s1[ETR_LSC_JBAD] == s0[ETR_LSC_JBAD]); CHECK(s1[ETR_LSC_CBAD] == s0[ETR_LSC_CBAD]);
    CHECK(s1[ETR_LSC_TBAD] == s0[ETR_LSC_TBAD]); CHECK(s1[ETR_LSC_SKIP] == s0[ETR_LSC_SKIP]);
    void *cr; memcpy(&cr, g_img + C_REN, 8); CHECK(cr != (void *)t_ren);   // (the shim took the cell)
    printf("verify: %d fixtures, %d compared, journal apart %llu, context apart %llu, model table apart %llu\n", vok, armed, (unsigned long long)(s1[ETR_LSC_JBAD] - s0[ETR_LSC_JBAD]),
           (unsigned long long)(s1[ETR_LSC_CBAD] - s0[ETR_LSC_CBAD]), (unsigned long long)(s1[ETR_LSC_TBAD] - s0[ETR_LSC_TBAD]));
    int caught[4] = {0};
    for (g_extra = 1; g_extra <= 3; g_extra++) {
        uint64_t a[ETR_LSC_N], b[ETR_LSC_N]; etr_vkn_lshd_stats(a);
        int k = 0; while (k < NFIX && (k_fix[k].w != (g_extra == 3 ? 0 : 4) || k_fix[k].jn < 3 || (g_extra == 3 && !k_fix[k].mn))) k++;   // (3: a Q fixture with a query)
        int q = 0; for (int m = 0; g_extra == 3 && k < NFIX && m < k_fix[k].jn; m++) q += k_fje[k_fix[k].j0 + m].kind == 7;
        while (g_extra == 3 && k < NFIX && !q) { k++; while (k < NFIX && k_fix[k].w != 0) k++; for (int m = 0; k < NFIX && m < k_fix[k].jn; m++) q += k_fje[k_fix[k].j0 + m].kind == 7; }
        if (k >= NFIX) { FAIL("no fixture for planted case %d", g_extra); continue; }
        build(&k_fix[k]); one(&k_fix[k], g_img + CTX, 2, 1, 1);
        etr_vkn_lshd_stats(b);
        caught[g_extra] = g_extra == 1 ? (int)(b[ETR_LSC_CBAD] - a[ETR_LSC_CBAD]) : g_extra == 2 ? (int)(b[ETR_LSC_JBAD] - a[ETR_LSC_JBAD]) : (int)(b[ETR_LSC_TBAD] - a[ETR_LSC_TBAD]);
        CHECK(caught[g_extra] == 1);
    }
    g_extra = 0;
    printf("verify: a byte more caught %d, a call more caught %d, a model table entry off caught %d\n", caught[1], caught[2], caught[3]);
    // [cull4 28.11] (the phone, fast37c: "own loops + DM_VK_NATIVE_CULL=1 -> records never written") every W_DrawInd of ours tells the cull's
    // ledger which records it reads - one call per surface run, the game's own record base + slot offset and its surfaces - and with the
    // cull's safety latch on the same surfaces are drawn as W_Draw_B with zero slots (the loader's fwd_direct form: the full lists)
    {
        etr_vkn_lshd_test_set(g_img, 1, &k_tops);
        int fx = 0, ni = 0, site_ok = 1, full_ok = 1;
        for (int i = 0; i < NFIX; i++) {
            const ls_fix *f = &k_fix[i];
            int nind = 0; for (int m = 0; m < f->jn; m++) nind += k_fje[f->j0 + m].kind == 2;
            if (f->fwd || !nind) continue;
            fx++; ni += nind;
            for (int full = 0; full <= 2; full++) {   // [cullperf] 2: every surface below DM_VK_NATIVE_CULL_MIN - the full lists, the ledger not asked
                build(f); g_site_full = full == 1; g_small = full == 2; g_site_n = 0; g_small_n = 0;
                uint8_t fsp[0x100] __attribute__((aligned(16))); frame(fsp, g_img + CTX); tj->n = 0; tj->ctx = NULL;
                CHECK(etr_vkn_lshd_entry(g_img + CTX, g_img + ARG, (uint32_t)f->w, f->s, f->e, fsp) == 0);
                if (full == 2 && g_small_n < nind) { FAIL("cullperf fixture %s: the bar asked %d times for %d W_DrawInd", k_wn[f->w], g_small_n, nind); full_ok = 0; }
                if (tj->n != f->jn || g_site_n != (full == 2 ? 0 : nind)) { FAIL("cull4 fixture %s %#llx latch %d: %d calls (the game's %d), %d site calls (W_DrawInd %d)", k_wn[f->w],
                                                               (unsigned long long)f->seed, full, tj->n, f->jn, g_site_n, nind); site_ok = 0; continue; }
                int k = 0;
                for (int m = 0; m < f->jn; m++) {
                    ls_fje want = k_fje[f->j0 + m];
                    if (want.kind == 2) {
                        if (full < 2 && k < 512 && (g_site_a[k] != want.a[6] + want.a[7] || g_site_c[k] != (int32_t)(want.a[3] >> 32))) site_ok = 0;
                        k++;
                        if (full) { want.kind = 1; want.a[6] = want.a[7] = want.a[8] = 0; }   // W_Draw_B, zero slots
                    }
                    if (tj->e[m].kind != want.kind || memcmp(tj->e[m].a, want.a, sizeof want.a)) { if (full) full_ok = 0; else site_ok = 0; }
                }
            }
        }
        g_site_full = 0; g_site_n = 0; g_small = 0;
        CHECK(fx > 0 && ni > fx); CHECK(site_ok); CHECK(full_ok);
        printf("cull4: %d fixtures with %d W_DrawInd: every record run told to the cull's ledger %s; latched: all drawn as W_Draw_B with zero slots %s\n", fx, ni,
               site_ok ? "(base + slot offset, surfaces: equal)" : "DIFFERS", full_ok ? "(journals equal to the fwd_direct form; [cullperf] below DM_VK_NATIVE_CULL_MIN too)" : "DIFFERS");
    }
    // debug: the cvar on -> Q hands back to the game's loop (1), N does not
    etr_vkn_lshd_test_set(g_img, 1, &k_tops);
    int dq = 0, dn = 0;
    for (int i = 0; i < NFIX; i += 7) {
        build(&k_fix[i]); const uint32_t one_ = 1; memcpy(g_img + DBG + 8, &one_, 4);
        uint8_t fsp[0x100] __attribute__((aligned(16))); frame(fsp, g_img + CTX); tj->n = 0;
        const uint64_t r = etr_vkn_lshd_entry(g_img + CTX, g_img + ARG, (uint32_t)k_fix[i].w, k_fix[i].s, k_fix[i].e, fsp);
        if (k_fix[i].w < 3) { dq++; CHECK(r == 1 && tj->n == 0); } else { dn++; CHECK(r == 0 && same_journal(&k_fix[i], 0)); }
        // the exit stub after the game's loop ran for real (not under verify): the exit block's calls on the real context
        tj->n = 0; uint64_t pend = 1; memcpy(fsp + k_pend[k_fix[i].w % 3], &pend, 8);
        CHECK(etr_vkn_lshd_exit(g_img + CTX, (uint32_t)k_fix[i].w, 77, 88, fsp) == P2U(g_img + CTX));
    }
    printf("debug: Q loops handed back %d, N loops ran ours %d\n", dq, dn);
    // threads
    int t0 = 0; while (k_fix[t0].w != 2 || k_fix[t0].jn < 6) t0++;
    build(&k_fix[t0]); cells();
    uint64_t s2a[ETR_LSC_N]; etr_vkn_lshd_stats(s2a); g_thr = 1;
    for (int mode = 1; mode <= 2; mode++) {
        etr_vkn_lshd_test_set(g_img, mode, &k_tops);
        pthread_t th[4]; thr T[4];
        for (int t = 0; t < 4; t++) { T[t] = (thr){t, mode, t0, 0}; pthread_create(&th[t], NULL, thread_main, &T[t]); }
        int bad = 0; for (int t = 0; t < 4; t++) { pthread_join(th[t], NULL); bad += T[t].bad; }
        CHECK(bad == 0);
    }
    uint64_t s2[ETR_LSC_N]; etr_vkn_lshd_stats(s2);
    CHECK(s2[ETR_LSC_JBAD] == s2a[ETR_LSC_JBAD] && s2[ETR_LSC_CBAD] == s2a[ETR_LSC_CBAD] && s2[ETR_LSC_TBAD] == s2a[ETR_LSC_TBAD]);
    printf("threads: 4 x 50 runs of %s at =1 and =2, verify apart %llu\n", k_wn[k_fix[t0].w],
           (unsigned long long)(s2[ETR_LSC_JBAD] + s2[ETR_LSC_CBAD] + s2[ETR_LSC_TBAD] - s2a[ETR_LSC_JBAD] - s2a[ETR_LSC_CBAD] - s2a[ETR_LSC_TBAD]));
    etr_vkn_lshd_census();
    if (fails) { printf("etr_vkn_loop_shade_test: %d of %d checks FAILED\n", fails, checks); return 1; }
    printf("etr_vkn_loop_shade_test: %d checks passed\n", checks);
    return 0;
}
