// [ETERNAL route B] Host test of package 3.15 (dm/host/hle_etr_vkn_tricull.c): the proof that a geometry stage only passes its triangle
// through, the vertex / fragment interface check, the "records are dead" check of the loaded image, the per-program verdict and the A/B
// classes of mode 2. x86 Linux (WSL gcc), plain / ASan / TSan (dm/host/tests/etr_vkn_test.sh).
//   synth   shaders of tests/tricull/ (glslc -O0 and -O: two shapes of the same code; etr_vkn_tricull_synth.inc): the culling-like pass-through
//           (branches, storage atomics, two inputs) and the translator's per-component copies through Function variables are DROP; a moved
//           position, swapped vertices, an output from another input, a path that returns without its triangle, a layer write, six
//           vertices, a dynamic vertex index are refused with their reason; the vertex outputs and clip distances; the fragment interface
//           (a location the vertex stage lacks, another type, PrimitiveId);
//   image   a fake main image: the six RB_DrawModelSurfaces sites patched (fwd_direct) = dead, one original = read, other words = unknown,
//           one more bl into RB_DrawElementsIndirect_A elsewhere = read;
//   prog    etr_vkn_tricull_program by mode / records, counted, mode 2's classes by frame per recording;
//   pack    ETR_TC_PACK=<dir of .xgs> (work/shaders-live65k): every geometry bundle of the game's pack through the proof (all must be DROP),
//           every vertex bundle through the clip-distance check (counted). Skipped when the directory is absent.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../hle_etr_vkn_tricull.h"
#include "etr_vkn_tricull_synth.inc"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define N(a) (sizeof a / 4)

static uint64_t g_presents;
uint64_t etr_vkn_frame_presents(void) { return g_presents; }
int vkn_mprof_on;   // (the profiler is not linked: its tag doors are no-ops here)
void vkn_mprof_tag_names(const char *const names[8]) { (void)names; }
void vkn_mprof_rec_tag_(uint32_t ctx, uint32_t tag) { (void)ctx; (void)tag; }

static int gs(const uint32_t *w, size_t n, uint32_t *locs, const char *name) {
    const char *why = NULL; uint32_t l = 0;
    const int v = etr_vkn_tricull_gs_passthrough(w, n, &l, &why);
    printf("  gs %-14s -> %d (%s) locs %#x\n", name, v, why ? why : "-", l);
    if (locs) *locs = l;
    return v;
}
static void run_synth(void) {
    uint32_t l;
    CHECK_EQ(gs(k_gs_pass_geom_O0, N(k_gs_pass_geom_O0), &l, "pass O0"), ETR_TC_DROP); CHECK_EQ(l, 1u << 9 | 1u << 16);
    CHECK_EQ(gs(k_gs_pass_geom_O, N(k_gs_pass_geom_O), &l, "pass O"), ETR_TC_DROP); CHECK_EQ(l, 1u << 9 | 1u << 16);
    CHECK_EQ(gs(k_gs_scalar_geom_O0, N(k_gs_scalar_geom_O0), &l, "scalar O0"), ETR_TC_DROP); CHECK_EQ(l, 1u << 9);
    CHECK_EQ(gs(k_gs_scalar_geom_O, N(k_gs_scalar_geom_O), &l, "scalar O"), ETR_TC_DROP);
    CHECK_EQ(gs(k_gs_move_geom_O0, N(k_gs_move_geom_O0), NULL, "move O0"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_move_geom_O, N(k_gs_move_geom_O), NULL, "move O"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_swap_geom_O0, N(k_gs_swap_geom_O0), NULL, "swap O0"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_swap_geom_O, N(k_gs_swap_geom_O), NULL, "swap O"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_mix_geom_O0, N(k_gs_mix_geom_O0), NULL, "mix O0"), ETR_TC_K_EMIT);
    { const int v = gs(k_gs_mix_geom_O, N(k_gs_mix_geom_O), NULL, "mix O"); CHECK(v == ETR_TC_K_EMIT || v == ETR_TC_K_OUTPUT); }   // (-O drops the unused input: no input of location 9 then)
    CHECK_EQ(gs(k_gs_cull_geom_O0, N(k_gs_cull_geom_O0), NULL, "cull O0"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_cull_geom_O, N(k_gs_cull_geom_O), NULL, "cull O"), ETR_TC_K_EMIT);
    CHECK_EQ(gs(k_gs_layer_geom_O0, N(k_gs_layer_geom_O0), NULL, "layer O0"), ETR_TC_K_OUTPUT);
    CHECK_EQ(gs(k_gs_layer_geom_O, N(k_gs_layer_geom_O), NULL, "layer O"), ETR_TC_K_OUTPUT);
    CHECK_EQ(gs(k_gs_six_geom_O0, N(k_gs_six_geom_O0), NULL, "six O0"), ETR_TC_K_SHAPE);
    CHECK_EQ(gs(k_gs_loop_geom_O0, N(k_gs_loop_geom_O0), NULL, "loop O0"), ETR_TC_K_EMIT);   // a dynamic vertex index (-O unrolls it: a true pass-through then)
    { const int v = gs(k_gs_loop_geom_O, N(k_gs_loop_geom_O), NULL, "loop O"); CHECK(v == ETR_TC_DROP || v == ETR_TC_K_EMIT); }
    CHECK_EQ(gs(k_vs_vert_O0, N(k_vs_vert_O0), NULL, "a vertex module"), ETR_TC_K_SHAPE);
    CHECK_EQ(gs(k_gs_pass_geom_O0, 4, NULL, "truncated"), ETR_TC_K_SPV);
    { uint32_t bad[N(k_gs_pass_geom_O0)]; memcpy(bad, k_gs_pass_geom_O0, sizeof bad); bad[7] = 0xffff0000u | (bad[7] & 0xffff); CHECK_EQ(gs(bad, N(bad), NULL, "bad count"), ETR_TC_K_SPV); }
    // the vertex stage
    uint32_t vl = 0; int clip = -1;
    CHECK_EQ(etr_vkn_tricull_vs_outputs(k_vs_vert_O0, N(k_vs_vert_O0), &vl, &clip), 0); CHECK_EQ(vl, 1u | 2u | 1u << 9 | 1u << 16); CHECK_EQ(clip, 0);
    CHECK_EQ(etr_vkn_tricull_vs_outputs(k_vs_vert_O, N(k_vs_vert_O), &vl, &clip), 0); CHECK_EQ(clip, 0);
    CHECK_EQ(etr_vkn_tricull_vs_outputs(k_vs_clip_vert_O0, N(k_vs_clip_vert_O0), &vl, &clip), 0); CHECK_EQ(clip, 1);
    CHECK_EQ(etr_vkn_tricull_vs_outputs(k_vs_clip_vert_O, N(k_vs_clip_vert_O), &vl, &clip), 0); CHECK_EQ(clip, 1);
    // the fragment stage
    const char *why = NULL;
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O0, N(k_vs_vert_O0), k_fs_ok_frag_O0, N(k_fs_ok_frag_O0), &why), ETR_TC_DROP);
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O, N(k_vs_vert_O), k_fs_ok_frag_O, N(k_fs_ok_frag_O), &why), ETR_TC_DROP);
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O0, N(k_vs_vert_O0), k_fs_loc5_frag_O0, N(k_fs_loc5_frag_O0), &why), ETR_TC_K_FS); printf("  fs loc5: %s\n", why);
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O0, N(k_vs_vert_O0), k_fs_type_frag_O0, N(k_fs_type_frag_O0), &why), ETR_TC_K_FS); printf("  fs type: %s\n", why);
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O0, N(k_vs_vert_O0), k_fs_prim_frag_O0, N(k_fs_prim_frag_O0), &why), ETR_TC_K_FS); printf("  fs prim: %s\n", why);
    CHECK_EQ(etr_vkn_tricull_fs_iface(k_vs_vert_O0, N(k_vs_vert_O0), k_fs_prim_frag_O0, 3, &why), ETR_TC_K_SPV);
    printf("synth: ok\n");
}

// ---- the image ----
enum { TEXT = 0x3400000, B_ELEM = 0x328b0d0, B_IND = 0x328b898 };
static const uint32_t k_site[6] = {0x334d394, 0x334d7f4, 0x334db28, 0x334ddf8, 0x334e0f4, 0x334e5b8};
static uint32_t bl_to(uint64_t pc, uint64_t t) { return 0x94000000u | (uint32_t)(((int64_t)t - (int64_t)pc) / 4 & 0x03ffffff); }
static void run_image(void) {
    uint8_t *b = mmap(NULL, TEXT, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(b != MAP_FAILED); if (b == MAP_FAILED) return;
    int oth = -1;
    CHECK_EQ(etr_vkn_tricull_records_dead(b, TEXT, &oth), -1);                     // zeros: another build
    for (int k = 0; k < 6; k++) { const uint32_t w = bl_to(k_site[k], B_IND); memcpy(b + k_site[k], &w, 4); }
    CHECK_EQ(etr_vkn_tricull_records_dead(b, TEXT, &oth), 0);                      // the original game: the records are read
    for (int k = 0; k < 6; k++) { const uint32_t w = bl_to(k_site[k], B_ELEM); memcpy(b + k_site[k], &w, 4); }
    CHECK_EQ(etr_vkn_tricull_records_dead(b, TEXT, &oth), 1); CHECK_EQ(oth, 0);    // fwd_direct
    { const uint32_t w = bl_to(k_site[2], B_IND); memcpy(b + k_site[2], &w, 4); }
    CHECK_EQ(etr_vkn_tricull_records_dead(b, TEXT, &oth), 0);                      // one site left: read
    { const uint32_t w = bl_to(k_site[2], B_ELEM); memcpy(b + k_site[2], &w, 4); }
    { const uint32_t w = 0x14000000u | (uint32_t)(((int64_t)B_IND - 0x1000) / 4 & 0x03ffffff); memcpy(b + 0x1000, &w, 4); }   // a b (tail call) elsewhere
    CHECK_EQ(etr_vkn_tricull_records_dead(b, TEXT, &oth), 0); CHECK_EQ(oth, 1);
    CHECK_EQ(etr_vkn_tricull_records_dead(b, 0x1000, &oth), -1);                   // a text too short for the sites
    munmap(b, TEXT);
    printf("image: ok\n");
}

// ---- the program verdicts, mode 2 ----
static void run_prog(void) {
    const uint32_t *w[5] = {k_vs_vert_O0, NULL, NULL, k_gs_pass_geom_O0, NULL}; size_t n[5] = {N(k_vs_vert_O0), 0, 0, N(k_gs_pass_geom_O0), 0};
    etr_vkn_tricull_test_reset(1, 1);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 0x1899be72a379a17aull), ETR_TC_DROP);
    w[4] = k_fs_ok_frag_O0; n[4] = N(k_fs_ok_frag_O0);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 1), ETR_TC_DROP);                       // the alpha-tested pre-pass: its fragment stage reads location 9
    w[4] = k_fs_loc5_frag_O0; n[4] = N(k_fs_loc5_frag_O0);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 2), ETR_TC_K_FS);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 3), ETR_TC_K_FS);                       // (the red line once)
    w[4] = NULL; w[0] = k_vs_clip_vert_O0; n[0] = N(k_vs_clip_vert_O0);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 4), ETR_TC_K_VS);
    w[0] = k_vs_vert_O0; n[0] = N(k_vs_vert_O0); w[3] = k_gs_move_geom_O0; n[3] = N(k_gs_move_geom_O0);
    CHECK_EQ(etr_vkn_tricull_program(w, n, 5), ETR_TC_K_EMIT);
    w[3] = NULL;
    CHECK_EQ(etr_vkn_tricull_program(w, n, 6), ETR_TC_NO_GS);
    CHECK_EQ(etr_vkn_tricull_stat("drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("k_fs"), 2); CHECK_EQ(etr_vkn_tricull_stat("k_vs"), 1);
    CHECK_EQ(etr_vkn_tricull_stat("k_emit"), 1); CHECK_EQ(etr_vkn_tricull_stat("nogs"), 1);
    CHECK_EQ(etr_vkn_tricull_use_gs(5, 10), 0);                                    // mode 1: never
    w[3] = k_gs_pass_geom_O0; n[3] = N(k_gs_pass_geom_O0);
    etr_vkn_tricull_test_reset(1, 0); CHECK_EQ(etr_vkn_tricull_program(w, n, 7), ETR_TC_K_RECORDS);
    etr_vkn_tricull_test_reset(1, -1); CHECK_EQ(etr_vkn_tricull_program(w, n, 7), ETR_TC_K_RECORDS);
    etr_vkn_tricull_test_reset(0, 1); CHECK_EQ(etr_vkn_tricull_program(w, n, 7), ETR_TC_K_MODE); CHECK_EQ(etr_vkn_tricull_use_gs(5, 10), 1);
    // mode 2: a recording's class by the frame it starts in, the same for all its draws
    etr_vkn_tricull_test_reset(2, 1); CHECK_EQ(etr_vkn_tricull_program(w, n, 7), ETR_TC_DROP);
    g_presents = 4; CHECK_EQ(etr_vkn_tricull_use_gs(5, 100), 0); g_presents = 5; CHECK_EQ(etr_vkn_tricull_use_gs(5, 100), 0);   // (the same recording)
    CHECK_EQ(etr_vkn_tricull_use_gs(5, 101), 1); CHECK_EQ(etr_vkn_tricull_use_gs(7, 102), 1); g_presents = 6; CHECK_EQ(etr_vkn_tricull_use_gs(7, 103), 0);
    CHECK_EQ(etr_vkn_tricull_stat("ab_drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("ab_keep"), 2);
    etr_vkn_tricull_note_draw(1, 1200, 0); etr_vkn_tricull_note_draw(1, 600, 1); etr_vkn_tricull_note_draw(0, 300, 0);
    CHECK_EQ(etr_vkn_tricull_stat("draws_drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("idx_drop"), 1800); CHECK_EQ(etr_vkn_tricull_stat("idx_keep"), 300);
    etr_vkn_tricull_census();
    printf("prog: ok\n");
}

// ---- the game's pack ----
static uint8_t *read_all(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); const long l = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = l > 0 ? malloc((size_t)l) : NULL;
    if (b && fread(b, 1, (size_t)l, f) != (size_t)l) { free(b); b = NULL; }
    fclose(f); *n = b ? (size_t)l : 0; return b;
}
static uint32_t *spv_of(const char *dir, const char *key, size_t *nw) {   // the SPIR-V words of <dir>/<key>.xgs
    char p[1024]; snprintf(p, sizeof p, "%s/%s.xgs", dir, key);
    size_t n = 0; uint8_t *b = read_all(p, &n); *nw = 0; if (!b || n < 32) { free(b); return NULL; }
    uint32_t h[8]; memcpy(h, b, 32);
    const uint64_t off = 32 + (uint64_t)h[3] * 32 + (uint64_t)h[4] * 4 + h[5];
    uint32_t *w = NULL;
    if (h[0] == 0x31534758 && off + h[6] <= n && h[6] % 4 == 0 && h[6]) { w = malloc(h[6]); memcpy(w, b + off, h[6]); *nw = h[6] / 4; }
    free(b); return w;
}
static void run_pack(void) {
    const char *dir = getenv("ETR_TC_PACK");
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d) { printf("pack: skipped (ETR_TC_PACK not set / absent)\n"); return; }
    int ngs = 0, nvs = 0, clip = 0, v[ETR_TC_N] = {0};
    for (struct dirent *e; (e = readdir(d));) {
        const size_t l = strlen(e->d_name); if (l < 5 || strcmp(e->d_name + l - 4, ".xgs")) continue;
        char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        size_t n = 0; uint8_t *b = read_all(p, &n); if (!b || n < 32) { free(b); continue; }
        uint32_t h[8]; memcpy(h, b, 32);
        const uint64_t off = 32 + (uint64_t)h[3] * 32 + (uint64_t)h[4] * 4 + h[5];
        if (h[0] == 0x31534758 && off + h[6] <= n && h[6] % 4 == 0) {
            uint32_t *w = malloc(h[6] ? h[6] : 4); memcpy(w, b + off, h[6]);
            if (h[2] == 3) {
                const char *why = NULL; uint32_t locs = 0; const int r = etr_vkn_tricull_gs_passthrough(w, h[6] / 4, &locs, &why);
                ngs++; v[r]++;
                if (r != ETR_TC_DROP) printf("  pack gs %.16s: %d (%s)\n", e->d_name, r, why);
            } else if (h[2] == 0) {
                uint32_t locs = 0; int c = 0; if (!etr_vkn_tricull_vs_outputs(w, h[6] / 4, &locs, &c)) { nvs++; clip += c; }
            }
            free(w);
        }
        free(b);
    }
    closedir(d);
    printf("pack: geometry bundles %d: pass-through proven %d, shape %d, emission %d, output %d, malformed %d; vertex bundles %d, with clip / cull distance stores %d\n",
           ngs, v[ETR_TC_DROP], v[ETR_TC_K_SHAPE], v[ETR_TC_K_EMIT], v[ETR_TC_K_OUTPUT], v[ETR_TC_K_SPV], nvs, clip);
    CHECK(ngs > 0); CHECK_EQ(v[ETR_TC_DROP], ngs);
    // the alpha-tested pre-pass (prezdrawalpha$rpf_gscull, docs/native/ETR-SHADERS.md): its fragment stage against its vertex stage
    size_t nv = 0, nf = 0; uint32_t *vs = spv_of(dir, "d9c7250c888586b0", &nv), *fs = spv_of(dir, "cd11386aed458a00", &nf);
    if (vs && fs) { const char *why = NULL; const int r = etr_vkn_tricull_fs_iface(vs, nv, fs, nf, &why); printf("pack: prezdrawalpha fragment interface -> %d (%s)\n", r, why); CHECK_EQ(r, ETR_TC_DROP); }
    free(vs); free(fs);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    run_synth(); run_image(); run_prog(); run_pack();
    printf("etr_vkn_tricull_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
