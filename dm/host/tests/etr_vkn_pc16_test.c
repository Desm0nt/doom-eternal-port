// [ETERNAL route B] Host test of package 3.7's SPIR-V rewrite (dm/host/hle_etr_vkn_pc16.c), x86 Linux (WSL gcc), no Vulkan.
//   synth   a small vertex module (assembled from tests/etr_vkn_pc16_synth.inc: the translator's shape - one struct { vec4[4096] } shared by
//           two constant buffers, block 8 read at row 0 constant and at a dynamic row): rewritten with offset 16; the output has the
//           push block (Block, Offset 16, PushConstant variable), row-0 chains on it, one select for the dynamic load, the block kept;
//           a module reading only row 0: the block removed (variable, name, decorations); refusals: an unknown use of the variable,
//           a module with push constants already, SPIR-V 1.4; no block at the binding -> 0;
//   pack    PACK=<dir of .xgs> (default work/shaders-live65k when it exists): every graphics bundle whose vertex / fragment stage reads
//           uniform slot 8 is rewritten (VS offset 0, FS 16) - every one rewritten or named why not; the output re-scanned: no chain of
//           the old block at row 0 left, one PushConstant variable, the block gone where nothing else reads it;
//           SPIRV_VAL=<spirv-val> (+ SPIRV_VAL_EVERY=k, SPIRV_TMP=<dir for the pairs> + SPIRV_TMP_WIN=<that dir as
//           the validator names it>: a Windows spirv-val.exe from WSL needs a /mnt/<drive> dir and its X:/ name): each k-th pair (original, rewritten) through spirv-val --target-env vulkan1.1:
//           a rewritten module that fails where its original passes is a failure.
//   chain   (-DPC16_CHAIN, linked with hle_etr_vkn_spv.cpp + xbg_spirv_*.cpp) the pack through etr_vkn_spv_graphics first: the final form.
// Build + run: dm/host/tests/etr_vkn_test.sh (the pack part runs when the pack is there).
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hle_etr_vkn_pc16.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#ifdef PC16_CHAIN   // the "chain" build: linked by g++ with hle_etr_vkn_spv.cpp and the translator's rewriters - the pack goes through the graphics
                    // chain first (as gbuild does), with every tidy-up on and a 128-lane subgroup (lone-lane), then through the rewrite
size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out);
void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
const void *vkn_device(void) { return NULL; }
void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
#endif
#include "etr_vkn_pc16_synth.inc"   // k_synth[] (vertex: block 8 at binding 18, rows 0 and dynamic), k_synth0[] (row 0 only)

typedef struct { int pcvar, pcblock, offset, old_row0, old_var, old_decos, selects, ok; } scan_t;
static scan_t scan(const uint32_t *w, size_t n, uint32_t binding) {
    scan_t s; memset(&s, 0, sizeof s); s.offset = -1;
    uint32_t var = 0, pcv = 0, pcs = 0, pcp = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (!wc) return s;
        if (op == 71 && wc == 4 && w[i + 2] == 33 && w[i + 3] == binding) var = w[i + 1];
        if (op == 59 && w[i + 3] == 9) { s.pcvar++; pcv = w[i + 2]; pcp = w[i + 1]; }
    }
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 32 && wc == 4 && w[i + 1] == pcp && w[i + 2] == 9) pcs = w[i + 3];
        if (op == 59 && w[i + 2] == var && var) s.old_var = 1;
        if ((op == 71 || op == 5) && var && w[i + 1] == var) s.old_decos++;
        if (op == 169) s.selects++;
    }
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 71 && wc == 3 && w[i + 1] == pcs && w[i + 2] == 2) s.pcblock = 1;
        if (op == 72 && wc == 5 && w[i + 1] == pcs && w[i + 2] == 0 && w[i + 3] == 35) s.offset = (int)w[i + 4];
        if ((op == 65 || op == 66) && wc == 7 && var && w[i + 3] == var) {   // a chain of the old block at a constant row 0?
            for (size_t j = 5; j < n; j += w[j] >> 16) if ((w[j] & 0xffff) == 43 && w[j + 2] == w[i + 5] && w[j + 3] == 0) s.old_row0++;
        }
    }
    (void)pcv;
    s.ok = 1;
    return s;
}
static uint32_t *wdup(const uint32_t *w, size_t n) { uint32_t *p = malloc(n * 4); memcpy(p, w, n * 4); return p; }

static void run_synth(void) {
    const size_t n = sizeof k_synth / 4;
    uint32_t *w = wdup(k_synth, n); size_t m = n; etr_vkn_pc16_res r;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 18, 16, &r), 1);
    CHECK_EQ(r.moved, 2); CHECK_EQ(r.selects, 1); CHECK_EQ(r.kept, 1); CHECK_EQ(r.ubo_left, 1);
    scan_t s = scan(w, m, 18);
    CHECK(s.ok); CHECK_EQ(s.pcvar, 1); CHECK_EQ(s.pcblock, 1); CHECK_EQ(s.offset, 16); CHECK_EQ(s.old_row0, 0); CHECK_EQ(s.old_var, 1); CHECK_EQ(s.selects, 1);
    CHECK(w[3] > k_synth[3]);
    { FILE *f = fopen("/tmp/etr_pc16_synth_out.spv", "wb"); if (f) { fwrite(w, 4, m, f); fclose(f); } }
    // the same module again: push constants there already
    uint32_t *w2 = wdup(w, m); size_t m2 = m;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w2, &m2, 18, 0, &r), -1); CHECK_EQ(r.why, ETR_PC16_W_PUSHEXISTS); free(w2);
    free(w);
    // row 0 only: the block removed
    const size_t n0 = sizeof k_synth0 / 4;
    w = wdup(k_synth0, n0); m = n0;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 18, 0, &r), 1);
    CHECK_EQ(r.moved, 2); CHECK_EQ(r.selects, 0); CHECK_EQ(r.ubo_left, 0);
    s = scan(w, m, 18);
    CHECK_EQ(s.pcvar, 1); CHECK_EQ(s.offset, 0); CHECK_EQ(s.old_var, 0); CHECK_EQ(s.old_decos, 0);
    { FILE *f = fopen("/tmp/etr_pc16_synth0_out.spv", "wb"); if (f) { fwrite(w, 4, m, f); fclose(f); } }
    free(w);
    // no block at the binding / another binding of another kind
    w = wdup(k_synth, n); m = n;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 99, 0, &r), 0); CHECK(w[0] == 0x07230203u && m == n);
    free(w);
    // SPIR-V 1.4: refused (the entry point would have to list the new variable)
    w = wdup(k_synth, n); m = n; w[1] = 0x10400;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 18, 0, &r), -1); CHECK_EQ(r.why, ETR_PC16_W_VERSION); free(w);
    // an unknown use of the variable (OpCopyObject of it, placed before the function end): refused
    w = malloc((n + 4) * 4); size_t at = 0;
    for (size_t i = 5; i < n; i += k_synth[i] >> 16) if ((k_synth[i] & 0xffff) == 56) at = i;   // OpFunctionEnd
    uint32_t var = 0; for (size_t i = 5; i < n; i += k_synth[i] >> 16) if ((k_synth[i] & 0xffff) == 71 && k_synth[i + 2] == 33 && k_synth[i + 3] == 18) var = k_synth[i + 1];
    uint32_t pt = 0; for (size_t i = 5; i < n; i += k_synth[i] >> 16) if ((k_synth[i] & 0xffff) == 59 && k_synth[i + 2] == var) pt = k_synth[i + 1];
    memcpy(w, k_synth, at * 4); const uint32_t cp[4] = {4u << 16 | 83, pt, k_synth[3], var}; memcpy(w + at, cp, 16); memcpy(w + at + 4, k_synth + at, (n - at) * 4);
    w[3] = k_synth[3] + 1; m = n + 4;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 18, 0, &r), -1); CHECK_EQ(r.why, ETR_PC16_W_USE); free(w);
    printf("synth: moved 2, selects 1, kept 1; row 0 only: block removed; refusals ok\n");
}

// ---- the whole pack ----
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xb;
static const char *g_tmp_win;   // SPIRV_TMP as the validator sees it (SPIRV_TMP_WIN; a Windows spirv-val.exe from WSL)
static int spirv_val(const char *val, const char *path) {
    char cmd[1200]; const char *base = strrchr(path, '/');
    if (g_tmp_win && base) snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 '%s%s' > /dev/null 2>&1", val, g_tmp_win, base);
    else snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 %s > /dev/null 2>&1", val, path);
    return system(cmd) == 0;
}
static void run_pack(const char *dir) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s absent - skipped\n", dir); return; }
    const char *val = getenv("SPIRV_VAL"), *tmp = getenv("SPIRV_TMP") ? getenv("SPIRV_TMP") : "/tmp"; g_tmp_win = getenv("SPIRV_TMP_WIN"); const int every = getenv("SPIRV_VAL_EVERY") ? atoi(getenv("SPIRV_VAL_EVERY")) : 1;
    int bundles = 0, graphics = 0, readers[5] = {0}, rew[5] = {0}, left[5] = {0}, why[ETR_PC16_W_N] = {0}, zero[5] = {0}, nsel = 0, nmov = 0, bad_scan = 0;
    int vals = 0, val_fail = 0, val_orig_fail = 0, k = 0, chained = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const size_t L = strlen(e->d_name);
        if (L < 5 || strcmp(e->d_name + L - 4, ".xgs")) continue;
        char path[1024]; snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); const long len = ftell(f); rewind(f);
        uint8_t *b = malloc((size_t)len); if (fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); continue; } fclose(f);
        bundles++;
        uint32_t h[8]; memcpy(h, b, 32);
        if (h[2] > 4) { free(b); continue; }
        graphics++;
        const uint32_t st = h[2];
        uint32_t bind8 = ~0u;
        for (uint32_t i = 0; i < h[3]; i++) { xb x; memcpy(&x, b + 32 + 32 * i, 32); if (x.source == 2 && x.slot == 8) bind8 = x.binding; }
        if (bind8 == ~0u) { free(b); continue; }
        readers[st]++;
        const size_t off = 32 + 32ull * h[3] + 4ull * h[4] + h[5]; size_t n = h[6] / 4;
        uint32_t *w = malloc(h[6]); memcpy(w, b + off, h[6]); free(b);
        if (st != 0 && st != 4) { why[ETR_PC16_W_STAGE]++; free(w); continue; }
#ifdef PC16_CHAIN
        { uint32_t *o = NULL, a = 0; const size_t k2 = etr_vkn_spv_graphics(w, n, st, &a, &o); if (k2 && o) { free(w); w = o; n = k2; chained++; } }
#endif
        uint32_t *orig = wdup(w, n); const size_t n0 = n;
        etr_vkn_pc16_res r;
        const int rc = etr_vkn_pc16_rewrite(&w, &n, bind8, st == 0 ? ETR_PC16_VS_OFF : ETR_PC16_FS_OFF, &r);
        if (rc < 0) { why[r.why]++; if (why[r.why] <= 3) printf("pack: %s stage %u refused: %s\n", e->d_name, st, etr_vkn_pc16_why(r.why)); }
        else if (rc == 0) zero[st]++;
        else {
            rew[st]++; left[st] += r.ubo_left; nsel += (int)r.selects; nmov += (int)r.moved;
            const scan_t s = scan(w, n, bind8), s0 = scan(orig, n0, bind8);   // (selects: the new ones)
            if (!s.ok || s.pcvar != 1 || !s.pcblock || s.offset != (st == 0 ? 0 : 16) || s.old_row0 || s.old_var != r.ubo_left || (int)r.selects != s.selects - s0.selects) {
                bad_scan++; if (bad_scan <= 3) printf("pack: %s: output scan pcvar %d block %d offset %d row0 %d var %d selects %d/%u\n", e->d_name, s.pcvar, s.pcblock, s.offset, s.old_row0, s.old_var, s.selects, r.selects);
            }
            if (val && (k++ % (every > 0 ? every : 1)) == 0) {
                char po[600], pr[600]; snprintf(po, sizeof po, "%s/etr_pc16_o_%d.spv", tmp, (int)getpid()); snprintf(pr, sizeof pr, "%s/etr_pc16_r_%d.spv", tmp, (int)getpid());
                FILE *a = fopen(po, "wb"); if (a) { fwrite(orig, 4, n0, a); fclose(a); } a = fopen(pr, "wb"); if (a) { fwrite(w, 4, n, a); fclose(a); }
                const int ok_o = spirv_val(val, po), ok_r = spirv_val(val, pr); vals++;
                if (!ok_o) val_orig_fail++;
                else if (!ok_r) { val_fail++; if (val_fail <= 3) { printf("pack: %s: rewritten module fails spirv-val:\n", e->d_name); char cmd[1400]; const char *bn = strrchr(pr, '/'); snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 '%s%s' 2>&1 | head -5", val, g_tmp_win ? g_tmp_win : tmp, bn ? bn : pr); if (system(cmd)) {} } }
            }
        }
        free(orig); free(w);
    }
    closedir(d);
    int refused = 0; for (int i = 1; i < ETR_PC16_W_N; i++) refused += why[i];
    printf("pack: %d bundles, %d graphics; block 8 read: VS %d, FS %d, GS %d, TCS %d, TES %d; rewritten VS %d (block kept %d), FS %d (kept %d); "
           "declared, not read %d; refused %d", bundles, graphics, readers[0], readers[4], readers[3], readers[1], readers[2], rew[0], left[0], rew[4], left[4], zero[0] + zero[4], refused);
    for (int i = 1; i < ETR_PC16_W_N; i++) if (why[i]) printf(" [%s %d]", etr_vkn_pc16_why(i), why[i]);
    printf("; chains moved %d, selects %d; output scan bad %d; through the graphics chain first %d", nmov, nsel, bad_scan, chained);
    if (val) printf("; spirv-val: %d pairs, rewritten failing %d (originals failing %d)", vals, val_fail, val_orig_fail);
    printf("\n");
    // every reader of block 8 is rewritten or named why not
    CHECK_EQ(rew[0] + rew[4] + zero[0] + zero[4] + refused, readers[0] + readers[4] + readers[3] + readers[1] + readers[2]);
    CHECK_EQ(bad_scan, 0); CHECK_EQ(val_fail, 0); CHECK_EQ(val_orig_fail, 0);   // (an original failing: the validator cannot read the files - SPIRV_TMP)
    CHECK(rew[0] + rew[4] > 0);
}

int main(void) {
#ifdef PC16_CHAIN
    etr_vkn_spv_test_cfg(128, 0x1f, 0xff, 0, 1, 0, "", 1, 1);
#endif
    run_synth();
    const char *p = getenv("PACK"); char def[512];
    if (!p) { snprintf(def, sizeof def, "%s", "work/shaders-live65k"); p = def; }
    if (*p) run_pack(p);
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
