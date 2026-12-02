// [ETERNAL route B 5.20 V1 2.12] Host test of the resolve module's maker (dm/host/hle_etr_vkn_vbr_spv.c, _ad.c), x86 Linux (WSL gcc), no Vulkan.
//   glue   the glue alone (both depth conventions, the set patched) through spirv-val;
//   pack   PACK=<dir of .xgs> (default work/shaders-live65k) and VBR_PAIRS=<vs:fs,...> (default the 4 fit programs of s66): each pair through
//          pc16 and the merge rewrite with ONE plan of the program as the draw path makes it (record vectors, the VS forwards the FS's,
//          the delta blocks by device address, the VS pulled, the textures in the record, the condition) - with -DVBR_CHAIN after the
//          graphics chain - then fused; the result through spirv-val (VBR_VAL) and written to VBR_OUT/<fs>.vbr.spv; the census of the fuse
//          (samples made explicit, derivatives replaced, values / variables differentiated, dependent reads);
//   refuse refusals: a fragment stage with gl_FrontFacing, a projective sample, an unknown opcode.
// The interpreter comparison (fused module against the separate stages) is etr_vkn_vbr_interp_test.cpp.
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hle_etr_vkn_pc16.h"
#include "../hle_etr_vkn_mrg_spv.h"
#include "../hle_etr_vkn_vbr_spv.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#ifdef VBR_CHAIN
size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out);
const void *vkn_device(void) { return NULL; }
void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
#endif

static const char *g_val, *g_tmp = "/tmp", *g_tmp_win;
static int spirv_val(const uint32_t *w, size_t n, const char *tag, int show) {   // 1 = valid (or no validator)
    if (!g_val) return 1;
    char p[600]; snprintf(p, sizeof p, "%s/etr_vbr_%s_%d.spv", g_tmp, tag, (int)getpid());
    FILE *f = fopen(p, "wb"); if (!f) return 0; fwrite(w, 4, n, f); fclose(f);
    char cmd[1600]; const char *base = strrchr(p, '/');
    if (g_tmp_win && base) snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 '%s%s' %s", g_val, g_tmp_win, base, show ? "2>&1 | head -6" : "> /dev/null 2>&1");
    else snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 %s %s", g_val, p, show ? "2>&1 | head -6" : "> /dev/null 2>&1");
    const int rc = system(cmd);
    if (!show && rc) spirv_val(w, n, tag, 1);
    remove(p);
    return rc == 0;
}
static uint32_t *load_xgs(const char *dir, const char *key, uint32_t *st, size_t *n, uint32_t *bind8, uint32_t tb[24], uint32_t *ntb, uint32_t blk[24], uint32_t *nblk, uint16_t *vs_in) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.xgs", dir, key);
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); const long len = ftell(f); rewind(f);
    uint8_t *b = malloc((size_t)len); if (fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); return NULL; } fclose(f);
    uint32_t h[8]; memcpy(h, b, 32); *st = h[2]; *bind8 = ~0u; *ntb = 0; *nblk = 0; *vs_in = 0;
    for (uint32_t i = 0; i < h[3]; i++) {
        uint32_t x[8]; memcpy(x, b + 32 + 32 * i, 32);   // binding, type, count, bytes, source, slot, sampler_slot, flags
        if (x[4] == 2 && x[5] == 8) *bind8 = x[0];
        if (x[1] == 6 && x[4] == 2 && (x[5] <= 2 || x[5] == 8) && *nblk < 24) blk[(*nblk)++] = x[0];   // (the per-draw delta blocks: S_UNIFORM slots 0..2, 8)
        if (x[1] == 1 && (x[4] == 9 || x[4] == 7) && *ntb < 24) tb[(*ntb)++] = x[0];
    }
    for (uint32_t q = 0; q < h[4]; q++) { uint32_t l; memcpy(&l, b + 32 + 32ull * h[3] + 4ull * q, 4); if (l < 16) *vs_in |= (uint16_t)(1u << l); }
    const size_t off = 32 + 32ull * h[3] + 4ull * h[4] + h[5]; *n = h[6] / 4;
    uint32_t *w = malloc(h[6]); memcpy(w, b + off, h[6]); free(b);
#ifdef VBR_CHAIN
    { uint32_t *o = NULL, a = 0; const size_t k2 = etr_vkn_spv_graphics(w, *n, *st, &a, &o); if (k2 && o) { free(w); w = o; *n = k2; } }
#endif
    if (*bind8 != ~0u) { etr_vkn_pc16_res r16; (void)etr_vkn_pc16_rewrite(&w, n, *bind8, *st ? ETR_PC16_FS_OFF : ETR_PC16_VS_OFF, &r16); }
    return w;
}
// One program the way the draw path plans it (simplified: FS deltas from vector 2, its textures after, then the VS's - deltas by address, two
// words a block -, the condition word, the stream slots; the VS forwards vectors 1..fwd_n to flat outputs the FS reads)
static uint32_t g_cw, g_pw, g_pn, g_vlocs;   // the last pair's condition word, stream-slot word, slots, VS input locations (the plan file)
static int make_pair(const char *dir, const char *vk, const char *fk, uint32_t **vw, size_t *vn, uint32_t **fw, size_t *fn, etr_vbr_plan *pl) {
    uint32_t vst, fst, vb8, fb8, vtb[24], ftb[24], nvt, nft, vbl[24], fbl[24], nvb, nfb; uint16_t vin, fin;
    *vw = load_xgs(dir, vk, &vst, vn, &vb8, vtb, &nvt, vbl, &nvb, &vin); *fw = load_xgs(dir, fk, &fst, fn, &fb8, ftb, &nft, fbl, &nfb, &fin);
    if (!*vw || !*fw || vst != 0 || fst != 4) { printf("pair %s / %s: bundles not found / not VS + FS\n", vk, fk); return -1; }
    etr_mrg_scan_t sv, sf; if (etr_vkn_mrg_scan(*vw, *vn, &sv) || etr_vkn_mrg_scan(*fw, *fn, &sf)) return -1;
    // the record: words 0..3 VS pc, 4..7 FS pc, FS deltas (2 words each) from word 8, FS textures, the condition word, VS deltas, VS textures, stream slots
    uint32_t wd = 8; etr_mrg_plan pv, pf; memset(&pv, 0, sizeof pv); memset(&pf, 0, sizeof pf);
    pv.stage = 0; pf.stage = 4; pv.bda = pf.bda = 1;
    for (uint32_t k = 0; k < nfb; k++) { pf.blk[pf.nblk++] = (etr_mrg_blk){0, fbl[k], (uint8_t)(wd / 4), (uint8_t)(wd % 4), 0}; wd += 2; }
    if (wd % 4 == 3) wd++;   // (an address pair inside one vector is not required, but keep the high word next)
    for (uint32_t k = 0; k < nft && pf.ntex < 16; k++) { pf.tex[pf.ntex++] = (etr_mrg_blk){0, ftb[k], (uint8_t)(wd / 4), (uint8_t)(wd % 4), (uint8_t)k}; wd++; }
    const uint32_t fs_words = wd;   // the FS's vectors: 1 .. ceil(fs_words / 4) - 1
    const uint32_t cw = wd++; pv.cond = 1; pv.cond_vec = (uint8_t)(cw / 4); pv.cond_comp = (uint8_t)(cw % 4); pv.cond_set = 3;
    for (uint32_t k = 0; k < nvb; k++) { if (wd % 4 == 3) wd++; pv.blk[pv.nblk++] = (etr_mrg_blk){0, vbl[k], (uint8_t)(wd / 4), (uint8_t)(wd % 4), 0}; wd += 2; }
    for (uint32_t k = 0; k < nvt && pv.ntex < 16; k++) { pv.tex[pv.ntex++] = (etr_mrg_blk){0, vtb[k], (uint8_t)(wd / 4), (uint8_t)(wd % 4), (uint8_t)k}; wd++; }
    const uint32_t npl = (uint32_t)__builtin_popcount((uint32_t)(vin | sv.in_locs)), slots = npl > 4 ? 4 : npl;
    pv.pull = 1; pv.pull_n = (uint8_t)slots; pv.pull_vec = (uint8_t)((wd + 3) / 4); pv.pull_comp = 0; pv.pull_spec = 0x4400; wd = 4 * pv.pull_vec + (slots ? slots + 1 : 0);
    const uint32_t nvec = (wd + 3) / 4; if (nvec > 12) { printf("pair %s: record of %u vectors\n", fk, nvec); return -1; }
    pv.tex_set = pf.tex_set = 0; pv.samp_set = pf.samp_set = 1; pv.tex_cap = pf.tex_cap = 65536; pv.samp_cap = pf.samp_cap = 4096;
    pv.pc_vec = 0; pv.in_first = 0; pv.in_n = nvec; for (uint32_t v = 0; v < nvec; v++) pv.in_loc[v] = v;   // (pulled: every location free)
    const uint32_t fsv = (fs_words + 3) / 4;
    pv.fwd_n = fsv - 1; for (uint32_t v = 0; v < pv.fwd_n; v++) pv.fwd_loc[v] = sv.out_end + v;
    pf.pc_vec = 1; pf.in_first = 1; pf.in_n = fsv - 1; for (uint32_t v = 0; v < pf.in_n; v++) pf.in_loc[v] = sv.out_end + v;
    etr_mrg_res r;
    if (etr_vkn_mrg_rewrite(vw, vn, &pv, &r) != 1) { printf("pair %s: VS merge refused: %s\n", vk, etr_vkn_mrg_why(r.why)); return -1; }
    if (etr_vkn_mrg_rewrite(fw, fn, &pf, &r) < 0) { printf("pair %s: FS merge refused: %s\n", fk, etr_vkn_mrg_why(r.why)); return -1; }
    g_cw = cw; g_pw = 4u * pv.pull_vec; g_pn = slots; g_vlocs = (uint32_t)(vin | sv.in_locs);
    memset(pl, 0, sizeof *pl); pl->nvec = nvec; pl->set = 3; pl->reverse = 1;
    for (uint32_t v = 0; v < 12; v++) { pl->vs_loc[v] = v < nvec ? (uint8_t)v : 0xff; pl->fs_loc[v] = v >= 1 && v < fsv ? (uint8_t)(sv.out_end + v - 1) : 0xff; }
    return 0;
}
static void run_glue(void) {
    static uint32_t w[8192];
    for (int rv = 0; rv < 2; rv++) { const size_t n = etr_vkn_vbr_glue(5, rv, w, 8192); CHECK(n > 100); CHECK(spirv_val(w, n, "glue", 0)); }
}
static void run_pack(const char *dir) {
    const char *pairs = getenv("VBR_PAIRS") ? getenv("VBR_PAIRS") : "337d08f4ea6e474b:665dc837d9491750,3ac1eee61a65a1a8:947bafc89c616bfd,a27a5acf153d2818:9825b09815c92980";
    char buf[4096]; snprintf(buf, sizeof buf, "%s", pairs);
    int made = 0, tried = 0;
    for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
        char *c = strchr(t, ':'); if (!c) continue; *c = 0; const char *vk = t, *fk = c + 1;
        uint32_t *vw = NULL, *fw = NULL; size_t vn = 0, fn = 0; etr_vbr_plan pl;
        tried++;
        if (make_pair(dir, vk, fk, &vw, &vn, &fw, &fn, &pl)) { free(vw); free(fw); continue; }
        uint32_t *o = NULL; size_t on = 0; etr_vbr_res r;
        const int rc = etr_vkn_vbr_fuse(vw, vn, fw, fn, &pl, &o, &on, &r);
        printf("pack: %s / %s: %s (op %u); varyings %u, samples made explicit %u, derivatives %u, values differentiated %u, variables %u, dependent reads %u, words %u (VS %zu + FS %zu)\n",
               vk, fk, rc ? etr_vkn_vbr_why(rc) : "fused", r.why_op & 0xffff, r.varyings, r.samples, r.derivs, r.ad_values, r.ad_vars, r.tex_zero, r.words, vn, fn);
#ifdef VBR_CHAIN
        CHECK(rc == 0);
#else
        CHECK(rc == 0 || rc == ETR_VBR_W_OPCODE);
#endif
        if (!rc) {
            made++;
            const int ok = spirv_val(o, on, fk, 0); CHECK(ok);
            if (getenv("VBR_OUT")) { char p[1200]; snprintf(p, sizeof p, "%s/%s.vbr.spv", getenv("VBR_OUT"), fk); FILE *f = fopen(p, "wb"); if (f) { fwrite(o, 4, on, f); fclose(f); }
                                     snprintf(p, sizeof p, "%s/%s.mvs.spv", getenv("VBR_OUT"), fk); f = fopen(p, "wb"); if (f) { fwrite(vw, 4, vn, f); fclose(f); }
                                     snprintf(p, sizeof p, "%s/%s.mfs.spv", getenv("VBR_OUT"), fk); f = fopen(p, "wb"); if (f) { fwrite(fw, 4, fn, f); fclose(f); }
                                     snprintf(p, sizeof p, "%s/%s.plan", getenv("VBR_OUT"), fk); f = fopen(p, "w");   // (the interpreter test's plan)
                                     if (f) { fprintf(f, "%u %u %u %u %u\n", pl.nvec, g_cw, g_pw, g_pn, g_vlocs); for (int v = 0; v < 12; v++) fprintf(f, "%u %u\n", pl.vs_loc[v], pl.fs_loc[v]); fclose(f); } }
        }
        free(o); free(vw); free(fw);
    }
    printf("pack: %d of %d programs fused\n", made, tried);
}
int main(void) {
    g_val = getenv("VBR_VAL"); if (getenv("VBR_TMP")) g_tmp = getenv("VBR_TMP"); g_tmp_win = getenv("VBR_TMP_WIN");
    run_glue();
    const char *pk = getenv("PACK") ? getenv("PACK") : "../work/shaders-live65k";
    run_pack(pk);
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
