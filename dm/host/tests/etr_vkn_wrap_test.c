// [ETERNAL route B 2.1 27.11] Host test of dm/host/hle_etr_vkn_wrap.c: the C twins of the five engine draw wrappers against the GAME'S
// OWN CODE. etr_vkn_wrap_fix.inc (made by etr_vkn_wrap_ref.py: unicorn runs W_Draw_A / _B / _C / W_DrawInd / W_DrawInd2 of main.raw on
// generated contexts) holds, per fixture, the memory overrides, the journal of NVN calls (entry, arguments, hash of the bytes pointed at,
// pointers into the fake image as offsets) and every byte the original changed. Here the same memory is built in a fake image, the
// game's NVN table cells point at journalling functions, and each hook runs:
//   table   the twins call through the cells (no draw-package natives): journal + changed bytes equal the original's;
//   fused   the cells hold "natives" and etr_vkn_draw_wrapped is the test's: the one call per draw journals the same three entries;
//   verify  DM_VK_NATIVE_WRAP=2 with a stand-in original = the twin (0 apart), one that writes a byte more (cache apart) and one that makes
//           one call more (journal apart); the original's calls are swallowed by the shims;
//   np0     nvnPrivate0's word non-zero: the original runs, the twin does not;
//   threads 4 threads x 300 W_Draw_C calls on their own contexts (TSan: the counters, the shims, the journal are per thread).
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
#include "../hle_etr_vkn_draw.h"
#include "../hle_etr_vkn_wrap.h"

typedef struct { uint32_t off, size; uint64_t val; int isptr; } wr_fov;
typedef struct { int kind; uint64_t a[6], h; } wr_fje;
typedef struct { uint32_t off, len, pos; } wr_fmd;
typedef struct { int w; uint64_t seed; int ov0, ovn; uint64_t args[12]; uint32_t pmask; int j0, jn, m0, mn, r0, rn; } wr_fix;
#include "etr_vkn_wrap_fix.inc"

void etr_vkn_wrap_test_twin(int k, const uint64_t a[12]);
enum { SIZE = 0x7a00000 };
static const struct { uint32_t off, size; } k_reg[] = {{0x7980000, 0xa00}, {0x7981000, 0x10}, {0x7981100, 0x200}, {0x7981400, 0x10}, {0x7981420, 0x10},
                                                         {0x7982000, 0x3000}, {0x7986000, 0x400}, {0x7987000, 0x100}, {0x7988000, 0x600}, {0x7988800, 0x40},
                                                         {0x7989000, 0x40}, {0x7989100, 0x10}};
enum { R_CTX = 0, R_CB = 10, R_NP0 = 11, G_NP0 = 0x65cc050 };
static const uint32_t k_cells[] = {0x76af1c0, 0x76afcc8, 0x76afff0, 0x76afdb8, 0x76afdc8, 0x76afda8, 0x76afe60, 0x76afe88, 0x76afd98, 0x76afda0};
static uint8_t *g_img;
static int fails, checks;
#define FAIL(...) do { fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } while (0)

// ---------------------------------------------------------------- journal (per thread)
typedef struct { wr_fje e[512]; int n; } jr;
static __thread jr *tj;
static uint64_t fnv(const void *p, uint64_t n) { uint64_t h = 0xcbf29ce484222325ull; const uint8_t *b = p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static uint64_t nrm(uint64_t v) { return v >= (uint64_t)(uintptr_t)g_img && v < (uint64_t)(uintptr_t)g_img + SIZE ? 0xF000000000000000ull | (v - (uint64_t)(uintptr_t)g_img) : v; }
static void jl(int k, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t h) {
    if (!tj) return;
    if (tj->n < 512) { wr_fje *e = &tj->e[tj->n]; e->kind = k; e->a[0] = nrm(a0); e->a[1] = nrm(a1); e->a[2] = nrm(a2); e->a[3] = nrm(a3); e->a[4] = nrm(a4); e->a[5] = 0; e->h = h; }
    tj->n++;
}
#define P2U(p) ((uint64_t)(uintptr_t)(p))
static uint64_t c_gba(const void *p) { uint64_t v; memcpy(&v, (const uint8_t *)p + 8, 8); return v; }
static int64_t c_stride(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void c_ubu(void *cb, uint64_t b, uint64_t s, int64_t o, uint64_t n, const void *d) { jl(1, P2U(cb), b, s, (uint64_t)o, n, n <= 256 ? fnv(d, n) : 0); }
static void c_vbs(void *cb, int f, int n, const void *r) { jl(2, P2U(cb), (uint32_t)f, (uint32_t)n, 0, 0, (uint32_t)n < 64 ? fnv(r, 16u * (uint32_t)n) : 0); }
static void c_ubos(void *cb, int st, int f, int n, const void *r) { jl(3, P2U(cb), (uint32_t)st, (uint32_t)f, (uint32_t)n, 0, (uint32_t)n < 64 ? fnv(r, 16u * (uint32_t)n) : 0); }
static void c_prog(void *cb, const void *p, int s) { jl(4, P2U(cb), P2U(p), (uint32_t)s, 0, 0, 0); }
static void c_draw(void *cb, int pr, int it, int n, uint64_t ib) { jl(5, P2U(cb), (uint32_t)pr, (uint32_t)it, (uint32_t)n, ib, 0); }
static void c_drawi(void *cb, int pr, int it, uint64_t ib, uint64_t ind) { jl(6, P2U(cb), (uint32_t)pr, (uint32_t)it, ib, ind, 0); }
static void c_vst(void *cb, int n, const void *s) { (void)cb; (void)n; (void)s; FAIL("a vertex state bind outside W_VB2"); }
static int g_in_orig;   // a stand-in original runs (verify): its engine calls are not the real ones
static void e_glstate(void *st, uint64_t w, uint64_t d) { if (g_in_orig) return; jl(7, P2U(st), w, d, 0, 0, 0); }
static void e_vb2(void *st, const void *geo, uint32_t n) { if (g_in_orig) return; jl(8, P2U(st), P2U(geo), n, 0, 0, 0); }
static void *const k_cfn[] = {(void *)c_gba, (void *)c_stride, (void *)c_ubu, (void *)c_vbs, (void *)c_ubos, (void *)c_prog, (void *)c_draw, (void *)c_drawi, (void *)c_vst, (void *)c_vst};

// the draw package's side, as hle_etr_vkn_wrap.c sees it
static int g_fused;
static _Atomic uint64_t g_wrapped;
void *etr_vkn_draw_native_fn(const char *name);
void *etr_vkn_draw_native_fn(const char *name) {
    if (!g_fused) return NULL;
    if (!strcmp(name, "nvnCommandBufferUpdateUniformBuffer")) return (void *)c_ubu;
    if (!strcmp(name, "nvnCommandBufferBindVertexBuffers")) return (void *)c_vbs;
    if (!strcmp(name, "nvnCommandBufferDrawElements")) return (void *)c_draw;
    if (!strcmp(name, "nvnCommandBufferDrawElementsIndirect")) return (void *)c_drawi;
    return NULL;
}
void etr_vkn_draw_wrapped(void *cb, const etr_vkn_wdraw *d) {
    atomic_fetch_add(&g_wrapped, 1);
    if (d->has_ubo) c_ubu(cb, d->ubo_buf, d->ubo_size, d->ubo_off, d->ubo_n, d->ubo_data);
    if (d->has_vb) c_vbs(cb, 0, d->nvb, d->vb);
    if (d->ind) c_drawi(cb, d->prim, d->itype, d->ib, d->ind_addr); else c_draw(cb, d->prim, d->itype, d->count, d->ib);
}

// ---------------------------------------------------------------- the fixtures
static uint64_t xs(uint64_t *s) { uint64_t x = *s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }
static void build(const wr_fix *f) {
    uint64_t s = f->seed ? f->seed : 1;
    for (unsigned r = 0; r < sizeof k_reg / sizeof k_reg[0]; r++)
        for (uint32_t o = 0; o < k_reg[r].size; o += 8) { const uint64_t v = xs(&s); memcpy(g_img + k_reg[r].off + o, &v, 8); }
    for (int i = 0; i < f->ovn; i++) {
        const wr_fov *o = &k_fov[f->ov0 + i];
        const uint64_t v = o->isptr ? (uint64_t)(uintptr_t)(g_img + o->val) : o->val;
        memcpy(g_img + o->off, &v, o->size);
    }
    for (unsigned k = 0; k < sizeof k_cells / sizeof k_cells[0]; k++) memcpy(g_img + k_cells[k], &k_cfn[k], 8);
}
static void args_of(const wr_fix *f, uint64_t a[12]) { for (int i = 0; i < 12; i++) a[i] = f->pmask >> i & 1 ? (uint64_t)(uintptr_t)(g_img + f->args[i]) : f->args[i]; }
static void call_hook(int k, const uint64_t *a) {
    void *h = etr_vkn_wrap_hook(k);
    if (k == ETR_WR_A) ((void (*)(void *, const void *, const void *, uint64_t, const void *))h)((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], a[3], (const void *)(uintptr_t)a[4]);
    else if (k == ETR_WR_IND2) ((void (*)(void *, const void *, const void *, uint64_t, int32_t, uint64_t, uint64_t, const void *))h)((void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], a[3], (int32_t)a[4], a[5], a[6], (const void *)(uintptr_t)a[7]);
    else ((void (*)(void *, const void *, const void *, const void *, uint64_t, int32_t, const void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))h)(
        (void *)(uintptr_t)a[0], (const void *)(uintptr_t)a[1], (const void *)(uintptr_t)a[2], (const void *)(uintptr_t)a[3], a[4], (int32_t)a[5], (const void *)(uintptr_t)a[6], a[7], a[8], a[9], a[10], a[11]);
}
static uint8_t g_ini[0xa00 + 0x40];
static void snap(void) { memcpy(g_ini, g_img + k_reg[R_CTX].off, 0xa00); memcpy(g_ini + 0xa00, g_img + k_reg[R_CB].off, 0x40); }
// the bytes changed since snap() against the fixture's runs
static int check_bytes(const wr_fix *f, const char *tag, int fi) {
    static uint8_t want[0xa00 + 0x40];
    memcpy(want, g_ini, sizeof want);
    for (int i = 0; i < f->mn; i++) {
        const wr_fmd *m = &k_fmd[f->m0 + i];
        const uint32_t base = m->off >= k_reg[R_CB].off ? 0xa00 + (m->off - k_reg[R_CB].off) : m->off - k_reg[R_CTX].off;
        memcpy(want + base, k_fmb + m->pos, m->len);
    }
    for (int i = 0; i < f->rn; i++) {   // pointers into the image the original wrote (as offsets in the fixture)
        const uint32_t o = k_frel[f->r0 + i], base = o >= k_reg[R_CB].off ? 0xa00 + (o - k_reg[R_CB].off) : o - k_reg[R_CTX].off;
        uint64_t v; memcpy(&v, want + base, 8); v += (uint64_t)(uintptr_t)g_img; memcpy(want + base, &v, 8);
    }
    for (uint32_t i = 0; i < sizeof want; i++) {
        const uint8_t got = i < 0xa00 ? g_img[k_reg[R_CTX].off + i] : g_img[k_reg[R_CB].off + i - 0xa00];
        if (got != want[i]) { FAIL("%s fixture %d (wrapper %d): byte %s+%#x is %02x, the game's code wrote %02x", tag, fi, f->w, i < 0xa00 ? "ctx" : "cb", i < 0xa00 ? i : i - 0xa00, got, want[i]); return 1; }
    }
    return 0;
}
static int check_jr(const wr_fix *f, const jr *j, const char *tag, int fi) {
    if (j->n != f->jn) { FAIL("%s fixture %d (wrapper %d): %d NVN calls, the game's code made %d", tag, fi, f->w, j->n, f->jn); return 1; }
    for (int i = 0; i < f->jn; i++) {
        const wr_fje *x = &j->e[i], *y = &k_fje[f->j0 + i];
        if (x->kind != y->kind || memcmp(x->a, y->a, sizeof x->a) || x->h != y->h) {
            FAIL("%s fixture %d (wrapper %d) call %d: kind %d %llx %llx %llx %llx %llx h %llx, the game's: kind %d %llx %llx %llx %llx %llx h %llx", tag, fi, f->w, i,
                 x->kind, (unsigned long long)x->a[0], (unsigned long long)x->a[1], (unsigned long long)x->a[2], (unsigned long long)x->a[3], (unsigned long long)x->a[4], (unsigned long long)x->h,
                 y->kind, (unsigned long long)y->a[0], (unsigned long long)y->a[1], (unsigned long long)y->a[2], (unsigned long long)y->a[3], (unsigned long long)y->a[4], (unsigned long long)y->h);
            return 1;
        }
    }
    return 0;
}
static void run_all(const char *tag) {
    static jr j;
    const int nf = (int)(sizeof k_fix / sizeof k_fix[0]);
    int bad = 0;
    for (int fi = 0; fi < nf; fi++) {
        const wr_fix *f = &k_fix[fi];
        build(f); snap();
        uint64_t a[12]; args_of(f, a);
        j.n = 0; tj = &j;
        call_hook(f->w, a);
        tj = NULL;
        bad += check_jr(f, &j, tag, fi) || check_bytes(f, tag, fi);
        checks++;
    }
    printf("%s: %d fixtures against the game's code, %d apart\n", tag, nf, bad);
}

// ---------------------------------------------------------------- [cull4 28.11] the compute cull's safety latch
// (hle_etr_vkn_ncull.c: etr_vkn_ncull_test.cpp) on: a W_DrawInd surface whose record is the cull's is drawn as W_Draw_B with zero slots - the
// twin's journal and bytes equal W_Draw_B's twin on the same arguments (the loader's fwd_direct form); a record that is not the cull's: as
// the game's code
static int g_nc_full, g_nc_at;
int etr_vkn_ncull_full_on(void) { return g_nc_full; }
int etr_vkn_ncull_full_at(uint64_t ind) { (void)ind; return g_nc_at; }
// [cullperf 29.11] a surface below DM_VK_NATIVE_CULL_MIN (the pre-pass fed no packet; asked only while the cull is on): W_Draw_B's form too
static int g_nc_small, g_nc_mode;
int etr_vkn_ncull_small(int ctx, uint32_t count) { (void)ctx; (void)count; return g_nc_small; }
int etr_vkn_ncull_mode(void) { return g_nc_mode; }
static void latch_case(void) {
    static jr j1, j2;
    static uint8_t c1[0xa00 + 0x40];
    const int nf = (int)(sizeof k_fix / sizeof k_fix[0]);
    int n = 0, bad = 0, keep = 0;
    for (int fi = 0; fi < nf; fi++) {
        const wr_fix *f = &k_fix[fi];
        if (f->w != ETR_WR_IND) continue;
        n++;
        g_nc_full = 1; g_nc_at = 0;   // latched, but not the cull's record: the game's W_DrawInd
        build(f); snap(); uint64_t a[12]; args_of(f, a);
        j1.n = 0; tj = &j1; call_hook(f->w, a); tj = NULL;
        keep += !(check_jr(f, &j1, "latch (not the cull's)", fi) || check_bytes(f, "latch (not the cull's)", fi));
        for (int sm = 0; sm <= 1; sm++) {   // [cullperf] 0: the latch (g_nc_at), 1: the MIN bar alone (latch off, cull on)
        if (sm) { g_nc_full = 0; g_nc_at = 0; g_nc_small = 1; g_nc_mode = 1; } else g_nc_at = 1;
        build(f); args_of(f, a);
        j1.n = 0; tj = &j1; call_hook(f->w, a); tj = NULL;
        g_nc_small = 0; g_nc_mode = 0;
        memcpy(c1, g_img + k_reg[R_CTX].off, 0xa00); memcpy(c1 + 0xa00, g_img + k_reg[R_CB].off, 0x40);
        g_nc_full = 0;
        build(f); args_of(f, a); a[8] = a[9] = a[10] = a[11] = 0;
        j2.n = 0; tj = &j2; etr_vkn_wrap_test_twin(ETR_WR_B, a); tj = NULL;
        int d = j1.n != j2.n || memcmp(c1, g_img + k_reg[R_CTX].off, 0xa00) || memcmp(c1 + 0xa00, g_img + k_reg[R_CB].off, 0x40);
        for (int i = 0; !d && i < j1.n && i < 512; i++) d = j1.e[i].kind != j2.e[i].kind || memcmp(j1.e[i].a, j2.e[i].a, sizeof j1.e[i].a) || j1.e[i].h != j2.e[i].h;
        int drawi = 0; for (int i = 0; i < j1.n && i < 512; i++) drawi += j1.e[i].kind == 6;
        if (d || drawi) { bad++; FAIL("latch fixture %d (%s): the W_DrawInd is not W_Draw_B's twin with zero slots (%d / %d calls, %d indirect left)", fi, sm ? "below MIN" : "latched", j1.n, j2.n, drawi); }
        checks++;
        g_nc_full = 1;
        }
    }
    g_nc_full = g_nc_at = 0;
    if (!n) FAIL("latch: no W_DrawInd fixture");
    printf("latch: %d W_DrawInd fixtures - the cull's records drawn as W_Draw_B with zero slots (%d apart), others as the game's code (%d of %d equal)\n", n, bad, keep, n);
}

// ---------------------------------------------------------------- verify (=2)
static int g_orig_bug, g_cur_k;
static void o_twin_a(void *st, const void *p, const void *g, uint64_t w, const void *q) {
    const uint64_t a[12] = {P2U(st), P2U(p), P2U(g), w, P2U(q)}; g_in_orig = 1; etr_vkn_wrap_test_twin(ETR_WR_A, a); g_in_orig = 0;
    if (g_orig_bug == 1) ((uint8_t *)st)[0x40] ^= 1;
    if (g_orig_bug == 2) { void (*f)(void *, int, int, int, uint64_t); void *cell; memcpy(&cell, g_img + 0x76afe60, 8); f = (void (*)(void *, int, int, int, uint64_t))cell; f(NULL, 4, 1, 3, 0); }
}
static void o_twin_b(void *st, const void *rec, const void *P, const void *par, uint64_t x4, int32_t n, const void *geo, uint64_t x7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    const uint64_t a[12] = {P2U(st), P2U(rec), P2U(P), P2U(par), x4, (uint32_t)n, P2U(geo), x7, s0, s1, s2, s3};
    g_in_orig = 1; etr_vkn_wrap_test_twin(g_cur_k, a); g_in_orig = 0;
}
static void o_twin_i2(void *st, const void *p, const void *g, uint64_t i, int32_t o, uint64_t ib, uint64_t w, const void *q) {
    const uint64_t a[12] = {P2U(st), P2U(p), P2U(g), i, (uint32_t)o, ib, w, P2U(q)}; g_in_orig = 1; etr_vkn_wrap_test_twin(ETR_WR_IND2, a); g_in_orig = 0;
}
static void verify_case(void) {
    uint64_t s0[ETR_WRC_N], s1[ETR_WRC_N];
    etr_vkn_wrap_set_original(ETR_WR_A, (void *)o_twin_a); etr_vkn_wrap_set_original(ETR_WR_IND2, (void *)o_twin_i2);
    for (int fused = 0; fused < 2; fused++) {
        g_fused = fused; etr_vkn_wrap_test_mode(g_img, 2);
        const int nf = (int)(sizeof k_fix / sizeof k_fix[0]);
        etr_vkn_wrap_stats(s0);
        for (int fi = 0; fi < nf; fi++) {
            const wr_fix *f = &k_fix[fi];
            build(f); snap();   // (build re-writes the cells: the shims are armed again below)
            etr_vkn_wrap_test_mode(g_img, 2);
            g_orig_bug = 0; g_cur_k = f->w;
            etr_vkn_wrap_set_original(f->w == ETR_WR_A ? ETR_WR_A : f->w == ETR_WR_IND2 ? ETR_WR_IND2 : f->w, f->w == ETR_WR_A ? (void *)o_twin_a : f->w == ETR_WR_IND2 ? (void *)o_twin_i2 : (void *)o_twin_b);
            uint64_t a[12]; args_of(f, a);
            static jr j; j.n = 0; tj = &j;
            call_hook(f->w, a);
            tj = NULL;
            check_bytes(f, fused ? "verify+fused" : "verify", fi); checks++;
            if (check_jr(f, &j, fused ? "verify+fused (the real calls)" : "verify (the real calls)", fi)) break;
        }
        etr_vkn_wrap_stats(s1);
        printf("verify%s: compared %llu, journal apart %llu, cache apart %llu, getters apart %llu\n", fused ? "+fused" : "", (unsigned long long)(s1[ETR_WRC_CMP] - s0[ETR_WRC_CMP]),
               (unsigned long long)(s1[ETR_WRC_JBAD] - s0[ETR_WRC_JBAD]), (unsigned long long)(s1[ETR_WRC_CBAD] - s0[ETR_WRC_CBAD]), (unsigned long long)(s1[ETR_WRC_GBAD] - s0[ETR_WRC_GBAD]));
        if (s1[ETR_WRC_CMP] - s0[ETR_WRC_CMP] != (uint64_t)nf || s1[ETR_WRC_JBAD] != s0[ETR_WRC_JBAD] || s1[ETR_WRC_CBAD] != s0[ETR_WRC_CBAD] || s1[ETR_WRC_GBAD] != s0[ETR_WRC_GBAD])
            FAIL("verify%s: an exact original is reported apart", fused ? "+fused" : "");
    }
    // a wrong original: one byte more, one call more
    g_fused = 0;
    for (int bug = 1; bug <= 2; bug++) {
        const wr_fix *f = &k_fix[0];   // a W_Draw_A fixture
        if (f->w != ETR_WR_A) { FAIL("fixture 0 is not W_Draw_A"); break; }
        build(f); snap(); etr_vkn_wrap_test_mode(g_img, 2); g_orig_bug = bug;
        etr_vkn_wrap_set_original(ETR_WR_A, (void *)o_twin_a);
        uint64_t a[12]; args_of(f, a);
        etr_vkn_wrap_stats(s0); call_hook(ETR_WR_A, a); etr_vkn_wrap_stats(s1);
        const uint64_t jb = s1[ETR_WRC_JBAD] - s0[ETR_WRC_JBAD], cb = s1[ETR_WRC_CBAD] - s0[ETR_WRC_CBAD];
        if (bug == 1 && !(cb == 1 && jb == 0)) FAIL("verify: an original writing a byte more: cache apart %llu, journal apart %llu", (unsigned long long)cb, (unsigned long long)jb);
        if (bug == 2 && !(jb == 1 && cb == 0)) FAIL("verify: an original making a call more: journal apart %llu, cache apart %llu", (unsigned long long)jb, (unsigned long long)cb);
        checks++;
    }
    g_orig_bug = 0;
    printf("verify: a wrong original caught (a byte more -> cache, a call more -> journal)\n");
}

// ---------------------------------------------------------------- nvnPrivate0, threads
static _Atomic int g_orig_calls;
static void o_count(void) { atomic_fetch_add(&g_orig_calls, 1); }
static void np0_case(void) {
    etr_vkn_wrap_test_mode(g_img, 1);
    for (int k = 0; k < ETR_WR_N; k++) etr_vkn_wrap_set_original(k, (void *)o_count);
    int fi = 0; while (k_fix[fi].w != ETR_WR_C) fi++;
    build(&k_fix[fi]);
    const uint32_t one = 1; memcpy(g_img + k_reg[R_NP0].off, &one, 4);
    snap();
    uint64_t a[12]; args_of(&k_fix[fi], a);
    static jr j; j.n = 0; tj = &j;
    call_hook(ETR_WR_C, a);
    tj = NULL;
    if (atomic_load(&g_orig_calls) != 1 || j.n || memcmp(g_ini, g_img + k_reg[R_CTX].off, 0xa00)) FAIL("nvnPrivate0 set: original %d calls, twin made %d calls", atomic_load(&g_orig_calls), j.n);
    else printf("np0: nvnPrivate0's word set -> the original runs, the twin does not\n");
    checks++;
}
typedef struct { int fi; uint8_t *ctx, *cb; int bad; } thr;
static void *thr_main(void *p) {
    thr *t = p; const wr_fix *f = &k_fix[t->fi];
    static __thread jr j;
    for (int r = 0; r < 300; r++) {
        memcpy(t->ctx, g_ini, 0xa00); memcpy(t->cb, g_ini + 0xa00, 0x40);
        void *cbp = t->cb; memcpy(t->ctx + 0x110 + 0x5b8, &cbp, 8);
        uint64_t a[12]; args_of(f, a); a[0] = (uint64_t)(uintptr_t)(t->ctx + 0x110);
        j.n = 0; tj = &j;
        call_hook(ETR_WR_C, a);
        tj = NULL;
        if (j.n != f->jn) t->bad++;
    }
    return NULL;
}
static void thread_case(void) {
    g_fused = 1; etr_vkn_wrap_test_mode(g_img, 1);
    int fi = 0; while (k_fix[fi].w != ETR_WR_C || k_fix[fi].jn < 4) fi++;
    build(&k_fix[fi]); snap();
    uint64_t s0[ETR_WRC_N], s1[ETR_WRC_N]; etr_vkn_wrap_stats(s0);
    pthread_t th[4]; thr t[4];
    for (int i = 0; i < 4; i++) { t[i] = (thr){fi, aligned_alloc(16, 0xa00), aligned_alloc(16, 0x40), 0}; pthread_create(&th[i], NULL, thr_main, &t[i]); }
    int bad = 0;
    for (int i = 0; i < 4; i++) { pthread_join(th[i], NULL); bad += t[i].bad; free(t[i].ctx); free(t[i].cb); }
    etr_vkn_wrap_stats(s1);
    if (bad || s1[ETR_WR_C] - s0[ETR_WR_C] != 1200) FAIL("threads: %d bad journals, %llu W_Draw_C calls counted (1200 made)", bad, (unsigned long long)(s1[ETR_WR_C] - s0[ETR_WR_C]));
    else printf("threads: 4 x 300 W_Draw_C on own contexts, journals right, counters %llu calls / %llu draws / %llu one-call\n", (unsigned long long)(s1[ETR_WR_C] - s0[ETR_WR_C]),
                (unsigned long long)(s1[ETR_WRC_DRAWS] - s0[ETR_WRC_DRAWS]), (unsigned long long)(s1[ETR_WRC_FUSED] - s0[ETR_WRC_FUSED]));
    checks++;
}

int main(void) {
    g_img = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_img == MAP_FAILED) { printf("FAIL no fake image\n"); return 1; }
    etr_vkn_wrap_set_engine((void *)e_glstate, (void *)e_vb2);
    g_fused = 0; etr_vkn_wrap_test_mode(g_img, 1);
    uint64_t s0[ETR_WRC_N], s1[ETR_WRC_N]; etr_vkn_wrap_stats(s0);
    run_all("table");
    etr_vkn_wrap_stats(s1);
    if (s1[ETR_WRC_FUSED] != s0[ETR_WRC_FUSED]) FAIL("table: %llu one-call draws without natives", (unsigned long long)(s1[ETR_WRC_FUSED] - s0[ETR_WRC_FUSED]));
    g_fused = 1; etr_vkn_wrap_test_mode(g_img, 1);
    etr_vkn_wrap_stats(s0);
    run_all("fused");
    etr_vkn_wrap_stats(s1);
    printf("fused: draws %llu, one call %llu, NVN table calls %llu (%.2f a draw)\n", (unsigned long long)(s1[ETR_WRC_DRAWS] - s0[ETR_WRC_DRAWS]), (unsigned long long)(s1[ETR_WRC_FUSED] - s0[ETR_WRC_FUSED]),
           (unsigned long long)(s1[ETR_WRC_TABLE] - s0[ETR_WRC_TABLE]), (double)(s1[ETR_WRC_TABLE] - s0[ETR_WRC_TABLE]) / (double)(s1[ETR_WRC_DRAWS] - s0[ETR_WRC_DRAWS] + !(s1[ETR_WRC_DRAWS] - s0[ETR_WRC_DRAWS])));
    if (s1[ETR_WRC_FUSED] == s0[ETR_WRC_FUSED]) FAIL("fused: no one-call draw");
    latch_case();   // [cull4 28.11]
    verify_case();
    np0_case();
    thread_case();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
