// [ETERNAL route B 1.4 27.11] etr_vkn_vb1_test.c: the pure planner of hle_etr_vkn_vb1.c (one binding per buffer, the draw's place as
// vertexOffset): the cases by hand, then a random walk of draws over a few buffers checked against the exact binding (every folded
// stream reads where base + V x stride says, V + k inside 0..INT32_MAX, a stream left unbound is bound where the plan wants it).
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_vb1.h"

int etr_vkn_mode(void) { return 1; }

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define BUF(n) ((VkBuffer)(uintptr_t)(0x1000u * (n)))
enum { N = ETR_VB1_NVB };
typedef struct { VkBuffer b[N]; uint64_t o[N]; uint32_t m; } bound;
static int plan(bound *bd, uint32_t fm, const VkBuffer *buf, const uint64_t *off, const uint16_t *st, int64_t kmin, int64_t kmax, int32_t *v) {
    uint64_t base[N]; memset(base, 0xee, sizeof base);
    const int r = etr_vkn_vb1_plan(fm, buf, off, st, bd->m, bd->b, bd->o, kmin, kmax, base, v);
    if (r < 0) return r;
    CHECK_EQ(etr_vkn_vb1_check(fm, off, st, base, *v), 0);
    for (int s = 0; s < N; s++) {
        if (!(fm >> s & 1)) continue;
        if (!(r >> s & 1)) CHECK((bd->m >> s & 1) && bd->b[s] == buf[s] && bd->o[s] == base[s]);   // (kept: bound where the plan wants it)
        bd->b[s] = buf[s]; bd->o[s] = base[s]; bd->m |= 1u << s;
    }
    return r;
}
static void cases(void) {
    VkBuffer b[N]; uint64_t o[N]; uint16_t st[N]; memset(b, 0, sizeof b); memset(o, 0, sizeof o); memset(st, 0, sizeof st);
    bound bd; memset(&bd, 0, sizeof bd); int32_t v = -1;
    // nothing to fold
    CHECK_EQ(etr_vkn_vb1_plan(0, b, o, st, 0, bd.b, bd.o, 0, 0, NULL, &v), 0); CHECK_EQ(v, 0);
    // one stream of stride 6 (the pre-pass): the lowest base of its residue, the mesh's place as V
    b[0] = BUF(1); st[0] = 6; o[0] = 6000 + 4;
    CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 1); CHECK_EQ(v, 1000); CHECK_EQ(bd.o[0], 4);
    o[0] = 6 * 77777 + 4; CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 0); CHECK_EQ(v, 77777);   // another mesh, the same residue: no bind
    o[0] = 4; CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 0); CHECK_EQ(v, 0);                   // at the base itself
    o[0] = 6 * 5 + 2; CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 1); CHECK_EQ(v, 5); CHECK_EQ(bd.o[0], 2);   // another residue: bound again
    b[0] = BUF(2); CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 1); CHECK_EQ(bd.b[0], BUF(2));     // another buffer
    // a binding below the bound base: never a negative V - bound again lower
    memset(&bd, 0, sizeof bd); bd.m = 1; bd.b[0] = BUF(1); bd.o[0] = 600; b[0] = BUF(1); o[0] = 300;
    CHECK_EQ(plan(&bd, 1, b, o, st, 0, 0, &v), 1); CHECK_EQ(v, 50); CHECK_EQ(bd.o[0], 0);
    // two streams in proportion (positions 6, the rest 16): both kept
    memset(&bd, 0, sizeof bd); b[1] = BUF(3); st[1] = 16; b[0] = BUF(1);
    o[0] = 6 * 100; o[1] = 16 * 100 + 8;
    CHECK_EQ(plan(&bd, 3, b, o, st, 0, 0, &v), 3); CHECK_EQ(v, 100); CHECK_EQ(bd.o[0], 0); CHECK_EQ(bd.o[1], 8);
    o[0] = 6 * 250; o[1] = 16 * 250 + 8; CHECK_EQ(plan(&bd, 3, b, o, st, 0, 0, &v), 0); CHECK_EQ(v, 250);
    // out of proportion: V of the stream that agrees, the other bound again (one bind, not two)
    o[0] = 6 * 300; o[1] = 16 * 310 + 8; CHECK_EQ(plan(&bd, 3, b, o, st, 0, 0, &v), 2); CHECK_EQ(v, 300); CHECK_EQ(bd.o[1], 168);
    // the V stream 0 offers would put stream 1 below its buffer: stream 1's V, stream 0 bound again
    o[0] = 6 * 400; o[1] = 16 * 20 + 168; CHECK_EQ(plan(&bd, 3, b, o, st, 0, 0, &v), 1); CHECK_EQ(v, 20); CHECK_EQ(bd.o[0], 6 * 380);
    // ... unless that V puts the other's base below 0: the smallest V
    memset(&bd, 0, sizeof bd); bd.m = 3; bd.b[0] = BUF(1); bd.o[0] = 0; bd.b[1] = BUF(3); bd.o[1] = 0;
    o[0] = 6 * 1000; o[1] = 16 * 10; CHECK_EQ(plan(&bd, 3, b, o, st, 0, 0, &v), 1); CHECK_EQ(v, 10); CHECK_EQ(bd.o[0], 6 * 990); CHECK_EQ(bd.o[1], 0);
    // a stride-0 stream asked to fold: refused
    st[2] = 0; b[2] = BUF(4); CHECK_EQ(etr_vkn_vb1_plan(4, b, o, st, 0, bd.b, bd.o, 0, 0, bd.o, &v), -1);
    // a run's own k: V + kmin >= 0 (a bound base above the run's lowest mesh is not taken)
    memset(&bd, 0, sizeof bd); bd.m = 1; bd.b[0] = BUF(1); bd.o[0] = 60; b[0] = BUF(1); o[0] = 6 * 20;   // bound V would be 10
    CHECK_EQ(plan(&bd, 1, b, o, st, -15, 3, &v), 1); CHECK_EQ(v, 20); CHECK_EQ(bd.o[0], 0);              // 10 - 15 < 0: fresh, V 20
    CHECK_EQ(plan(&bd, 1, b, o, st, -15, 3, &v), 0); CHECK_EQ(v, 20);
    o[0] = 6 * 5; CHECK_EQ(etr_vkn_vb1_plan(1, b, o, st, 0, bd.b, bd.o, -15, 0, bd.o, &v), -1);        // the run reaches below the buffer: no fold
    // huge offsets: V within INT32_MAX - kmax, the base above 0 then
    memset(&bd, 0, sizeof bd); st[0] = 1; o[0] = 1ull << 40;
    CHECK_EQ(plan(&bd, 1, b, o, st, 0, 7, &v), 1); CHECK_EQ(v, INT32_MAX - 7); CHECK_EQ(bd.o[0], (1ull << 40) - (uint64_t)(INT32_MAX - 7));
}
// ---- where VertexIndex goes: synthetic modules, then the whole pack (PACK, default work/shaders-live65k; the pre-pass keys from the
// compute cull's table hle_etr_vkn_ncull_vs_full.inc)
#include <dirent.h>
static uint32_t g_m[256]; static size_t g_n;
static void E(uint32_t op, int wc, ...) { va_list a; va_start(a, wc); g_m[g_n++] = (uint32_t)wc << 16 | op; for (int k = 1; k < wc; k++) g_m[g_n++] = va_arg(a, uint32_t); va_end(a); }
// ids: 1 int, 2 ptr Input int, 3 VertexIndex, 4 ptr Output int, 5 out (loc L), 6 void, 7 fn type, 8 main, 9 label, 10 load, 11 add, 12 ptr Function int, 13 fvar, 14 load2
static int synth(int how, uint64_t *locs) {
    g_n = 0; g_m[g_n++] = 0x07230203u; g_m[g_n++] = 0x10000; g_m[g_n++] = 0; g_m[g_n++] = 40; g_m[g_n++] = 0;
    E(71, 4, 3, 11, 42); E(71, 4, 5, how == 3 ? 11 : 30, how == 3 ? 0 : 7);   // (how 3: the output is a built-in - Position-like)
    E(21, 4, 1, 32, 1); E(32, 4, 2, 1, 1); E(32, 4, 4, 3, 1); E(32, 4, 12, 7, 1); E(19, 2, 6); E(33, 3, 7, 6);
    E(59, 4, 2, 3, 1); E(59, 4, 4, 5, 3);
    E(54, 5, 6, 8, 0, 7); E(248, 2, 9); E(59, 4, 12, 13, 7);
    E(61, 4, 1, 10, 3); E(128, 5, 1, 11, 10, 10);
    if (how == 0) E(62, 3, 5, 11);                                     // into location 7
    if (how == 1) { E(62, 3, 13, 11); E(61, 4, 1, 14, 13); E(62, 3, 5, 14); }   // through a function variable
    if (how == 2) { E(62, 3, 13, 11); E(250, 4, 11, 9, 9); }          // a branch on it
    if (how == 3) E(62, 3, 5, 11);
    if (how == 4) E(62, 3, 13, 11);                                    // dead
    E(253, 1); E(56, 1);
    return etr_vkn_vb1_vs_vindex(g_m, g_n, locs);
}
static void vindex(void) {
    uint64_t l = 0;
    CHECK_EQ(synth(0, &l), ETR_VB1_VI_OUT); CHECK_EQ(l, 1ull << 7);
    CHECK_EQ(synth(1, &l), ETR_VB1_VI_OUT); CHECK_EQ(l, 1ull << 7);
    CHECK_EQ(synth(2, &l), ETR_VB1_VI_ANY);
    CHECK_EQ(synth(3, &l), ETR_VB1_VI_ANY);
    CHECK_EQ(synth(4, &l), ETR_VB1_VI_DEAD);
    g_m[5 + 3] = 4425;   // (VertexIndex -> BaseInstance: not a source)
    CHECK_EQ(etr_vkn_vb1_vs_vindex(g_m, g_n, &l), ETR_VB1_VI_NONE);
    CHECK_EQ(etr_vkn_vb1_vs_vindex(g_m, 3, &l), ETR_VB1_VI_ANY);   // malformed
    const char *dir = getenv("PACK") ? getenv("PACK") : "work/shaders-live65k";
    const char *inc = getenv("VSINC") ? getenv("VSINC") : "dm/host/hle_etr_vkn_ncull_vs_full.inc";
    static char keys[64][17]; int nk = 0;
    FILE *f = fopen(inc, "rb");
    if (f) { static char buf[1 << 16]; size_t got; char tail[64] = {0};
        while ((got = fread(buf, 1, sizeof buf - 1, f)) > 0) { buf[got] = 0;
            for (char *q = buf; (q = strstr(q, "{\"")) && nk < 64; q += 2) { char k[17]; if (sscanf(q, "{\"%16[0-9a-f]\", vs_rows_", k) == 1 && strlen(k) == 16) { memcpy(keys[nk++], k, 17); } } (void)tail; }
        fclose(f); }
    DIR *d = opendir(dir); if (!d) { printf("pack: %s absent - skipped\n", dir); return; }
    int cnt[4] = {0}, pre[4] = {0}, npre = 0; uint64_t prelocs = 0; struct dirent *e;
    while ((e = readdir(d))) {
        const size_t L = strlen(e->d_name); if (L < 5 || strcmp(e->d_name + L - 4, ".xgs")) continue;
        char path[1024]; snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *g = fopen(path, "rb"); if (!g) continue;
        fseek(g, 0, SEEK_END); const long sz = ftell(g); fseek(g, 0, SEEK_SET);
        uint8_t *b = malloc((size_t)sz); if (!b || fread(b, 1, (size_t)sz, g) != (size_t)sz) { free(b); fclose(g); continue; } fclose(g);
        uint32_t h[8]; memcpy(h, b, 32);
        const size_t off = 32 + 32ull * h[3] + 4ull * h[4] + h[5];
        if (h[2] == 0 && off + h[6] <= (size_t)sz && h[6] >= 20) {
            uint32_t *w = malloc(h[6]); memcpy(w, b + off, h[6]);
            uint64_t lc = 0; const int r = etr_vkn_vb1_vs_vindex(w, h[6] / 4, &lc); cnt[r]++;
            for (int k = 0; k < nk; k++) if (!strncmp(e->d_name, keys[k], 16)) { npre++; pre[r]++; prelocs |= lc; }
            free(w);
        }
        free(b);
    }
    closedir(d);
    printf("pack: VS %d - VertexIndex not read %d, read but dead %d, only into outputs %d, observable %d; pre-pass VS %d (of %d keys): %d / %d / %d / %d, output locations %#llx\n",
           cnt[0] + cnt[1] + cnt[2] + cnt[3], cnt[0], cnt[1], cnt[2], cnt[3], npre, nk, pre[0], pre[1], pre[2], pre[3], (unsigned long long)prelocs);
    if (nk) CHECK_EQ(pre[3], 0);
}
static uint64_t rnd(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }
static void walk(void) {
    uint64_t seed = 0x9e3779b97f4a7c15ull; bound bd; memset(&bd, 0, sizeof bd);
    long draws = 0, binds = 0, folded = 0, refused = 0;
    uint64_t pool = 1;   // (the engine draws many meshes of one pool in a row: another pool 1 draw in 20)
    static const uint16_t k_st[5] = {6, 8, 12, 16, 32};
    for (int it = 0; it < 200000; it++) {
        if (it % 5000 == 0) memset(&bd, 0, sizeof bd);   // (a new recording)
        const uint32_t ns = 1 + (uint32_t)(rnd(&seed) % 4), fm = (1u << ns) - 1;
        VkBuffer b[N]; uint64_t o[N]; uint16_t st[N]; memset(st, 0, sizeof st);
        const uint64_t mesh = rnd(&seed) % 100000;   // a mesh in one of 3 pools, its streams in proportion (mostly)
        if (rnd(&seed) % 20 == 0) pool = 1 + rnd(&seed) % 3;
        for (uint32_t s = 0; s < ns; s++) {
            st[s] = k_st[(s + pool) % 5]; b[s] = BUF(pool * 16 + s);
            const uint64_t res = rnd(&seed) % 8 == 0 ? rnd(&seed) % st[s] : (s * 4) % st[s];
            o[s] = (uint64_t)st[s] * (mesh + (rnd(&seed) % 16 == 0 ? rnd(&seed) % 7 : 0)) + res;
        }
        const int64_t kmin = rnd(&seed) % 4 == 0 ? -(int64_t)(rnd(&seed) % 50) : 0, kmax = rnd(&seed) % 4 == 0 ? (int64_t)(rnd(&seed) % 50) : 0;
        int32_t v = 0;
        const int r = plan(&bd, fm, b, o, st, kmin, kmax, &v);
        draws++;
        if (r < 0) { refused++; continue; }
        folded++; binds += __builtin_popcount((unsigned)r);
        CHECK(v >= 0 && (int64_t)v + kmin >= 0 && (int64_t)v + kmax <= INT32_MAX);
    }
    printf("walk: draws %ld, folded %ld, refused %ld, stream binds %ld (%.2f a draw; the exact binding: every draw)\n", draws, folded, refused, binds, (double)binds / (double)draws);
    CHECK(folded > draws * 9 / 10); CHECK(binds < draws);
}
int main(void) {
    cases(); walk(); vindex();
    printf("etr_vkn_vb1_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
