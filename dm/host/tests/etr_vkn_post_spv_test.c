// [ETERNAL route B, roadmap 4.3 28.11] Host test of the SPIR-V side of "the reduction chains as compute" (dm/host/hle_etr_vkn_post_spv.c):
//   fixtures  dm/host/tests/post/*.frag, *.vert (glslang, unoptimised: the translator's shape): the class of a fragment module, the
//             compute module made of it (entry point, local size, no Input / Output left but the invocation id, one image write per
//             return of main, deterministic), every refusal with its reason; the vertex stage that only copies its input; the triangle
//             cover test; truncated modules never crash
//   pack      with POST_PACK=<dir of .xgs> (work/shaders-live65k): every fragment module through the class, the seven chain shaders of
//             the roadmap in it, the depth pyramid with gl_FragDepth and the light shader out; every vertex module through the copy test
//   POST_OUT=<dir>: the rewritten modules as .spv for spirv-val (etr_vkn_test.sh runs it)
#include "../hle_etr_vkn_post_spv.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "post/fixtures.inc"

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define FX(n) n, sizeof n / 4
static const char *g_out;
static void wr(const char *name, const uint32_t *w, size_t n) {
    if (!g_out || !*g_out) return;
    char p[1024]; snprintf(p, sizeof p, "%s/%s.spv", g_out, name);
    FILE *f = fopen(p, "wb"); if (f) { fwrite(w, 4, n, f); fclose(f); }
}
static uint32_t count_op(const uint32_t *w, size_t n, uint32_t op) { uint32_t k = 0; for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == op) k++; i += c; } return k; }
// what a compute module made by the rewrite must look like
static void shape(const char *name, const uint32_t *w, size_t n, const etr_vkn_post_fs *fs, uint32_t fmt, uint32_t set, uint32_t binding) {
    uint32_t eps = 0, model = 99, local = 0, in_ptr = 0, out_ptr = 0, in_var = 0, img_fmt = 0, set_ok = 0, bind_ok = 0, frag_deco = 0, loc_deco = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t c = w[i] >> 16, op = w[i] & 0xffff;
        if (!c || i + c > n) { CHECK(!"truncated output"); return; }
        if (op == 15) { eps++; model = w[i + 1]; }
        if (op == 16 && c == 6 && w[i + 2] == 17 && w[i + 3] == 8 && w[i + 4] == 8 && w[i + 5] == 1) local++;
        if (op == 16 && w[i + 2] != 17) local += 100;   // a fragment mode left
        if (op == 32 && w[i + 2] == 1) in_ptr++;
        if (op == 32 && w[i + 2] == 3) out_ptr++;
        if (op == 59 && w[i + 3] == 1) in_var++;
        if (op == 59 && w[i + 3] == 3) in_var += 100;
        if (op == 25 && c >= 9 && w[i + 7] == 2 && w[i + 8] == fmt) img_fmt++;
        if (op == 71 && c >= 4 && w[i + 2] == 34 && w[i + 3] == set) set_ok++;
        if (op == 71 && c >= 4 && w[i + 2] == 33 && w[i + 3] == binding) bind_ok++;
        if (op == 71 && c >= 4 && w[i + 2] == 11 && w[i + 3] == 15) frag_deco++;
        if (op == 71 && c >= 4 && w[i + 2] == 30) loc_deco++;
        i += c;
    }
    CHECK(eps == 1 && model == 5); CHECK(local == 1); CHECK(in_ptr == 1 && out_ptr == 0 && in_var == 1); CHECK(img_fmt >= 1); CHECK(set_ok >= 1 && bind_ok >= 1);
    CHECK(frag_deco == 0 && loc_deco == 0);
    CHECK(count_op(w, n, 99) == fs->returns);   // one OpImageWrite per return of main
    CHECK(count_op(w, n, 104) == 1);            // one OpImageQuerySize (the bounds test)
    if (g_fail) printf("  (module %s, format %u)\n", name, fmt);
}
static void in_class(const char *name, const uint32_t *w, size_t n, uint32_t returns, int has_fc) {
    etr_vkn_post_fs fs; CHECK(etr_vkn_post_fs_class(w, n, &fs) == 0); CHECK(fs.returns == returns); CHECK((fs.fragcoord != 0) == has_fc); CHECK(fs.out_var != 0);
    static const uint32_t fmts[] = {8, 9, 3, 1, 2, 4, 6, 7};
    for (unsigned q = 0; q < sizeof fmts / 4; q++) {
        uint32_t *o = NULL, *o2 = NULL; etr_vkn_post_fs a, b;
        const size_t k = etr_vkn_post_fs2cs(w, n, 2, 200, fmts[q], &o, &a), k2 = etr_vkn_post_fs2cs(w, n, 2, 200, fmts[q], &o2, &b);
        CHECK(k > 0 && o); CHECK(k2 == k && o2 && !memcmp(o, o2, k * 4));
        if (k && o) { shape(name, o, k, &a, fmts[q], 2, 200); char nm[96]; snprintf(nm, sizeof nm, "fix_%s_f%u", name, fmts[q]); wr(nm, o, k); }
        free(o); free(o2);
    }
    { uint32_t *o = NULL; etr_vkn_post_fs a; CHECK(etr_vkn_post_fs2cs(w, n, 2, 200, 0, &o, &a) == 0 && !o && a.why == ETR_POST_W_FORMAT); }
    { uint32_t *o = NULL; etr_vkn_post_fs a; CHECK(etr_vkn_post_fs2cs(w, n, 2, 200, 5, &o, &a) == 0 && !o); CHECK(etr_vkn_post_fs2cs(w, n, 2, 200, 40, &o, &a) == 0 && !o); }
    // a compute module is not a fragment module: the result is refused as an input
    { uint32_t *o = NULL; const size_t k = etr_vkn_post_fs2cs(w, n, 0, 7, 8, &o, NULL); CHECK(k && o); if (o) { etr_vkn_post_fs c; CHECK(etr_vkn_post_fs_class(o, k, &c) == ETR_POST_W_STAGE); } free(o); }
    // truncated: nothing, no crash
    for (size_t cut = 0; cut < n; cut += 3) { uint32_t *o = NULL; etr_vkn_post_fs a; const size_t k = etr_vkn_post_fs2cs(w, cut, 2, 200, 8, &o, &a); if (k) CHECK(o != NULL); free(o); }
}
static void refused(const uint32_t *w, size_t n, int why) {
    etr_vkn_post_fs fs; const int r = etr_vkn_post_fs_class(w, n, &fs);
    CHECK(r == why); if (r != why) printf("  (got %d: %s, op %u; wanted %d)\n", r, etr_vkn_post_why(r), fs.op, why);
    uint32_t *o = NULL; CHECK(etr_vkn_post_fs2cs(w, n, 2, 200, 8, &o, NULL) == 0 && !o);
}

static void fixtures(void) {
    in_class("down", FX(k_post_down_frag), 2, 1);
    in_class("nofc", FX(k_post_nofc_frag), 1, 0);
    refused(FX(k_post_fcload_frag), ETR_POST_W_FRAGCOORD);   // (copied whole into a variable: not followed)
    refused(FX(k_post_n_discard_frag), ETR_POST_W_OP);
    refused(FX(k_post_n_varying_frag), ETR_POST_W_INPUT);
    refused(FX(k_post_n_depth_frag), ETR_POST_W_MODE);       // DepthReplacing
    refused(FX(k_post_n_implicit_frag), ETR_POST_W_OP);
    refused(FX(k_post_n_fcz_frag), ETR_POST_W_FRAGCOORD);
    refused(FX(k_post_n_fcw_frag), ETR_POST_W_FRAGCOORD);
    refused(FX(k_post_n_two_frag), ETR_POST_W_OUTPUT);
    refused(FX(k_post_n_deriv_frag), ETR_POST_W_OP);
    refused(FX(k_post_pass_vert), ETR_POST_W_STAGE);
    { const uint32_t junk[6] = {1, 2, 3, 4, 5, 6}; etr_vkn_post_fs fs; CHECK(etr_vkn_post_fs_class(junk, 6, &fs) == ETR_POST_W_SPV); CHECK(etr_vkn_post_fs_class(NULL, 0, NULL) == ETR_POST_W_SPV); }
    for (int k = 0; k < ETR_POST_W_N; k++) CHECK(etr_vkn_post_why(k) && *etr_vkn_post_why(k) != '?');
    // the vertex stage
    uint32_t loc = 99;
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_pass_vert), &loc) == 1 && loc == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_pass2_vert), &loc) == 1 && loc == 3);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_scale_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_swap_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_vary_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_branch_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_w1_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_n_index_vert), &loc) == 0);
    CHECK(etr_vkn_post_vs_passthrough(FX(k_post_down_frag), &loc) == 0);
    for (size_t cut = 0; cut < sizeof k_post_pass_vert / 4; cut += 2) (void)etr_vkn_post_vs_passthrough(k_post_pass_vert, cut, &loc);
    // the triangle
    const float full[3][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};          // the engine's (END_FRAME dump of fast32): CCW with y up
    const float cw[3][4] = {{-1, -1, 0, 1}, {-1, 3, 0, 1}, {3, -1, 0, 1}};
    const float half[3][4] = {{-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}};          // one half of a quad
    const float shy[3][4] = {{-1, -1, 0, 1}, {2.99f, -1, 0, 1}, {-1, 3, 0, 1}};        // the far corner just outside
    const float w2[3][4] = {{-1, -1, 0, 2}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
    const float zout[3][4] = {{-1, -1, 0, 1}, {3, -1, 1.5f, 1}, {-1, 3, 0, 1}};
    const float flat[3][4] = {{-1, -1, 0, 1}, {3, 3, 0, 1}, {1, 1, 0, 1}};
    const float big[3][4] = {{-5, -5, 0.5f, 1}, {9, -5, 0.5f, 1}, {-5, 9, 0.5f, 1}};
    CHECK(etr_vkn_post_tri_covers(full, 0, 1) == 1); CHECK(etr_vkn_post_tri_covers(cw, 0, 1) == 1); CHECK(etr_vkn_post_tri_covers(big, 0, 0) == 1);
    CHECK(etr_vkn_post_tri_covers(full, 2, 1) == 1);   // CCW is front, back culled: drawn
    CHECK(etr_vkn_post_tri_covers(full, 1, 1) == 0);   // front culled
    CHECK(etr_vkn_post_tri_covers(full, 2, 0) == 0);   // CW is front: this one is back
    CHECK(etr_vkn_post_tri_covers(cw, 2, 1) == 0); CHECK(etr_vkn_post_tri_covers(cw, 1, 1) == 1); CHECK(etr_vkn_post_tri_covers(full, 3, 1) == 0);
    CHECK(etr_vkn_post_tri_covers(half, 0, 1) == 0); CHECK(etr_vkn_post_tri_covers(shy, 0, 1) == 0); CHECK(etr_vkn_post_tri_covers(w2, 0, 1) == 0);
    CHECK(etr_vkn_post_tri_covers(zout, 0, 1) == 0); CHECK(etr_vkn_post_tri_covers(flat, 0, 1) == 0);
    { float nanv[3][4]; memcpy(nanv, full, sizeof nanv); nanv[1][0] = 0.0f / 0.0f * 0 + __builtin_nanf(""); CHECK(etr_vkn_post_tri_covers(nanv, 0, 1) == 0); }
    // the formats
    int ext = -1; uint32_t ch = 0;
    CHECK(etr_vkn_post_image_format(122, &ext, &ch) == 8 && ext == 1 && ch == 3);   // B10G11R11_UFLOAT_PACK32
    CHECK(etr_vkn_post_image_format(76, &ext, &ch) == 9 && ext == 1 && ch == 1);    // R16_SFLOAT
    CHECK(etr_vkn_post_image_format(100, &ext, &ch) == 3 && ext == 0 && ch == 1);   // R32_SFLOAT
    CHECK(etr_vkn_post_image_format(126, &ext, &ch) == 0);                          // D32_SFLOAT: never
    CHECK(etr_vkn_post_image_format(129, NULL, NULL) == 0);                         // D24_UNORM_S8_UINT
    printf("fixtures: %d checks so far\n", g_checks);
}

static int rd_xgs(const char *p, uint32_t *stage, uint32_t **w, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); const long len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = len > 32 ? malloc((size_t)len) : NULL; const size_t r = b ? fread(b, 1, (size_t)len, f) : 0; fclose(f);
    if (!b || r != (size_t)len) { free(b); return 0; }
    uint32_t h[8]; memcpy(h, b, 32);
    const uint64_t off = 32 + (uint64_t)h[3] * 32 + (uint64_t)h[4] * 4 + h[5];
    if (h[0] != 0x31534758 || h[6] % 4 || off + h[6] != (uint64_t)len) { free(b); return 0; }
    *stage = h[2]; *n = h[6] / 4; *w = malloc(h[6]); if (*w) memcpy(*w, b + off, h[6]);
    free(b); return *w != NULL;
}
static void pack(const char *dir) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s not found, skipped\n", dir); return; }
    static const char *const chain[7] = {"58910fff89bcc20d", "da789995ff7ce10d", "42bfe33339211583", "63632ebbe6990917", "a36eeb0592c1e850", "5d45bcba05a50c60", "01a9480a8d782b1d"};
    static const char *const out_of[2] = {"da084ca41380ada9", "4d47d50a08522a1c"};   // the depth pyramid that also writes gl_FragDepth; the light shader
    uint32_t fs = 0, in = 0, vs = 0, copy = 0, why[ETR_POST_W_N] = {0}, chain_in = 0, out_ok = 0, written = 0, bad = 0;
    for (struct dirent *e; (e = readdir(d));) {
        const size_t ln = strlen(e->d_name); if (ln != 20 || strcmp(e->d_name + 16, ".xgs")) continue;
        char p[1024], key[17]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name); memcpy(key, e->d_name, 16); key[16] = 0;
        uint32_t st, *w = NULL; size_t n = 0; if (!rd_xgs(p, &st, &w, &n)) continue;
        if (st == 0) { vs++; uint32_t loc; if (etr_vkn_post_vs_passthrough(w, n, &loc)) copy++; }
        if (st == 4) {
            fs++; etr_vkn_post_fs c; const int r = etr_vkn_post_fs_class(w, n, &c);
            if (r >= 0 && r < ETR_POST_W_N) why[r]++;
            int is_chain = 0; for (int k = 0; k < 7; k++) if (!strcmp(key, chain[k])) is_chain = 1;
            for (int k = 0; k < 2; k++) if (!strcmp(key, out_of[k]) && r) out_ok++;
            if (!r) {
                in++; if (is_chain) chain_in++;
                static const uint32_t fmts[3] = {8, 9, 3};
                for (int q = 0; q < 3; q++) {
                    uint32_t *o = NULL; etr_vkn_post_fs a; const size_t k = etr_vkn_post_fs2cs(w, n, 2, 200, fmts[q], &o, &a);
                    if (!k || !o) bad++;
                    else if (is_chain || (in % 16 == 1 && q == 0)) { char nm[64]; snprintf(nm, sizeof nm, "%s_f%u", key, fmts[q]); wr(nm, o, k); written++; }
                    free(o);
                }
            } else if (is_chain) printf("pack: chain shader %s refused: %s (op %u)\n", key, etr_vkn_post_why(r), c.op);
        }
        free(w);
    }
    closedir(d);
    CHECK(bad == 0); CHECK(chain_in == 7); CHECK(out_ok == 2); CHECK(copy >= 100);
    printf("pack: fragment modules %u, in the class %u (chain shaders of the roadmap %u of 7; the gl_FragDepth pyramid and the light shader refused %u of 2); refused: stage %u, mode %u, input %u, "
           "output %u, operation %u, gl_FragCoord %u; vertex modules %u, pure copies of the input %u; compute modules written for spirv-val %u\n",
           fs, in, chain_in, out_ok, why[ETR_POST_W_STAGE], why[ETR_POST_W_MODE], why[ETR_POST_W_INPUT], why[ETR_POST_W_OUTPUT], why[ETR_POST_W_OP], why[ETR_POST_W_FRAGCOORD], vs, copy, written);
}

int main(void) {
    g_out = getenv("POST_OUT");
    fixtures();
    const char *pk = getenv("POST_PACK"); if (pk && *pk) pack(pk);
    printf("etr_vkn_post_spv_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
