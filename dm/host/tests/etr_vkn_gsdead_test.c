// [2.5 28.11] Host test of hle_etr_vkn_gsdead.c (roadmap step 2.5; header hle_etr_vkn_gsdead.h), linked with hle_etr_vkn_tricull.c:
//   want    the decision table (route B, TRICULL 1, no compute cull, fwd_direct applied, GSDEAD not 0)
//   synth   tests/gsdead shaders (-O0 / -O): the sink removes every access to binding 15 (a second sink finds none), keeps binding 9's,
//           keeps the pass-through verdict and the emission; the block's length is refused; an absent binding is refused
//   pack    ETR_TC_PACK=<dir of .xgs> (work/shaders-live65k): every geometry bundle with a storage slot 1 through the sink (all > 0, none
//           refused, the verdict unchanged). ETR_GSDEAD_DUMP=<dir>: the sunk modules written there (for spirv-val by hand).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn_gsdead.h"
#include "../hle_etr_vkn_tricull.h"
#include "etr_vkn_gsdead_synth.inc"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define N(a) (sizeof a / 4)

uint64_t etr_vkn_frame_presents(void) { return 0; }
int vkn_mprof_on;
void vkn_mprof_tag_names(const char *const names[8]) { (void)names; }
void vkn_mprof_rec_tag_(uint32_t ctx, uint32_t tag) { (void)ctx; (void)tag; }

static void run_want(void) {
    const char *why = NULL;
    CHECK_EQ(etr_vkn_gsdead_want("1", NULL, NULL, 0, 1, &why), 1);
    CHECK_EQ(etr_vkn_gsdead_want("1", "", "", 0, 1, &why), 1);
    CHECK_EQ(etr_vkn_gsdead_want("1", "1", "1", 0, 1, &why), 1);
    CHECK_EQ(etr_vkn_gsdead_want("1", NULL, "0", 0, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want(NULL, NULL, NULL, 0, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want("0", NULL, NULL, 0, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want("1", "0", NULL, 0, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want("1", "2", NULL, 0, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want("1", NULL, NULL, 1, 1, &why), 0);
    CHECK_EQ(etr_vkn_gsdead_want("1", NULL, NULL, 0, 0, &why), 0);
    CHECK(why && *why);
}
static int count_op(const uint32_t *w, size_t n, uint32_t op) { int k = 0; for (size_t i = 5; i < n && (w[i] >> 16); i += w[i] >> 16) k += (w[i] & 0xffff) == op; return k; }
static int structure_ok(const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203u) return 0;
    size_t i = 5; while (i < n) { const uint32_t wc = w[i] >> 16; if (!wc || i + wc > n) return 0; i += wc; }
    return i == n;
}
static void dump(const char *name, const uint32_t *w, size_t n) {
    const char *d = getenv("ETR_GSDEAD_DUMP"); if (!d || !*d) return;
    char p[1024]; snprintf(p, sizeof p, "%s/%s.spv", d, name);
    FILE *f = fopen(p, "wb"); if (f) { fwrite(w, 4, n, f); fclose(f); }
}
// One module through the sink at `binding`: > 0 changes, the output well formed with a bigger id bound, no access left (a second sink: 0),
// the other block's accesses kept, the emissions and the pass-through verdict unchanged.
static int sink_one(const uint32_t *w, size_t n, uint32_t binding, uint32_t other, const char *name) {
    uint32_t *o = NULL; size_t on = 0; const char *why = NULL;
    const int r = etr_vkn_gsdead_sink(w, n, binding, &o, &on, &why);
    printf("  %-24s binding %u -> %d (%s)\n", name, binding, r, why ? why : "-");
    if (r <= 0) { CHECK(o == NULL); return r; }
    CHECK(o != NULL); if (!o) return r;
    CHECK(structure_ok(o, on)); CHECK(o[3] > w[3]);
    uint32_t *o2 = NULL; size_t on2 = 0;
    CHECK_EQ(etr_vkn_gsdead_sink(o, on, binding, &o2, &on2, &why), 0); free(o2);
    if (other) { uint32_t *o3 = NULL; size_t on3 = 0; const int r3 = etr_vkn_gsdead_sink(o, on, other, &o3, &on3, &why); CHECK(r3 > 0); free(o3); }
    CHECK_EQ(count_op(o, on, 218), count_op(w, n, 218));   // OpEmitVertex
    CHECK_EQ(count_op(o, on, 230), 0);                     // no OpAtomicCompareExchange left (only s1 has one)
    uint32_t l0 = 0, l1 = 0; const char *y0 = NULL, *y1 = NULL;
    CHECK_EQ(etr_vkn_tricull_gs_passthrough(o, on, &l1, &y1), etr_vkn_tricull_gs_passthrough(w, n, &l0, &y0));
    CHECK_EQ(l1, l0);
    dump(name, o, on);
    free(o);
    return r;
}
static void run_synth(void) {
    CHECK(sink_one(k_gs_s1_geom_O0, N(k_gs_s1_geom_O0), 15, 9, "gs_s1 O0") > 0);
    CHECK(sink_one(k_gs_s1_geom_O, N(k_gs_s1_geom_O), 15, 9, "gs_s1 O") > 0);
    CHECK_EQ(sink_one(k_gs_len_geom_O0, N(k_gs_len_geom_O0), 15, 0, "gs_len O0"), -1);
    CHECK_EQ(sink_one(k_gs_len_geom_O, N(k_gs_len_geom_O), 15, 0, "gs_len O"), -1);
    CHECK_EQ(sink_one(k_gs_s1_geom_O, N(k_gs_s1_geom_O), 7, 0, "gs_s1 O no binding 7"), -1);
    CHECK_EQ(sink_one(k_gs_s1_geom_O0, N(k_gs_s1_geom_O0), 21, 0, "gs_s1 O0 uniform 21"), -1);   // a uniform block is not a storage block
    CHECK_EQ(sink_one(k_gs_s1_geom_O, N(k_gs_s1_geom_O), 21, 0, "gs_s1 O uniform 21"), -1);
    uint32_t bad[6] = {0x07230203u, 0x10000, 0, 10, 0, 0}; uint32_t *o = NULL; size_t on = 0;
    CHECK_EQ(etr_vkn_gsdead_sink(bad, 6, 15, &o, &on, NULL), -1); CHECK(!o);
    CHECK_EQ(etr_vkn_gsdead_sink(bad, 3, 15, &o, &on, NULL), -1);
    // the run's counters
    etr_vkn_gsdead_test_reset(1);
    etr_vkn_gsdead_note_kept(3); etr_vkn_gsdead_note_kept(0); etr_vkn_gsdead_note_kept(-1); etr_vkn_gsdead_note_kept(2);
    CHECK_EQ(etr_vkn_gsdead_stat("sunk"), 2); CHECK_EQ(etr_vkn_gsdead_stat("unused"), 1); CHECK_EQ(etr_vkn_gsdead_stat("refused"), 1);
    CHECK_EQ(etr_vkn_gsdead_applied(), 1);
    etr_vkn_gsdead_census();
    etr_vkn_gsdead_note_applied(0, "test");
    CHECK_EQ(etr_vkn_gsdead_applied(), 0);
}
static uint8_t *read_all(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); const long l = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = l > 0 ? malloc((size_t)l) : NULL;
    if (b && fread(b, 1, (size_t)l, f) != (size_t)l) { free(b); b = NULL; }
    fclose(f); *n = b ? (size_t)l : 0; return b;
}
static void run_pack(void) {
    const char *dir = getenv("ETR_TC_PACK");
    DIR *d = dir && *dir ? opendir(dir) : NULL;
    if (!d) { printf("pack: skipped (ETR_TC_PACK not set / absent)\n"); return; }
    int ngs = 0, with = 0, sunk = 0, unused = 0, refused = 0;
    for (struct dirent *e; (e = readdir(d));) {
        const size_t l = strlen(e->d_name); if (l < 5 || strcmp(e->d_name + l - 4, ".xgs")) continue;
        char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        size_t n = 0; uint8_t *b = read_all(p, &n); if (!b || n < 32) { free(b); continue; }
        uint32_t h[8]; memcpy(h, b, 32);
        const uint64_t off = 32 + (uint64_t)h[3] * 32 + (uint64_t)h[4] * 4 + h[5];
        if (h[0] == 0x31534758 && h[2] == 3 && off + h[6] <= n && h[6] % 4 == 0 && 32 + (uint64_t)h[3] * 32 <= n) {
            ngs++;
            int bind = -1, other = 0;
            for (uint32_t k = 0; k < h[3]; k++) { uint32_t x[8]; memcpy(x, b + 32 + 32ull * k, 32); if (x[4] == 3 && x[5] == 1) bind = (int)x[0]; if (x[4] == 3 && x[5] == 0) other = x[0]; }
            if (bind >= 0) {
                with++;
                uint32_t *w = malloc(h[6] ? h[6] : 4); memcpy(w, b + off, h[6]);
                char nm[64]; snprintf(nm, sizeof nm, "pack %.16s", e->d_name);
                const int r = sink_one(w, h[6] / 4, (uint32_t)bind, other, nm);
                if (r > 0) sunk++; else if (r == 0) unused++; else refused++;
                free(w);
            }
        }
        free(b);
    }
    closedir(d);
    printf("pack: geometry bundles %d, with a storage slot 1 %d: sunk %d, never accessed %d, refused %d\n", ngs, with, sunk, unused, refused);
    CHECK(ngs > 0); CHECK(with > 0); CHECK_EQ(refused, 0); CHECK_EQ(sunk, with);
}
int main(void) {
    run_want();
    run_synth();
    run_pack();
    printf("etr_vkn_gsdead_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails != 0;
}
