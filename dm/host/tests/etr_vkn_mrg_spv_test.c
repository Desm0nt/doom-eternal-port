// [ETERNAL route B] Host test of package 3.6б's SPIR-V rewrite (dm/host/hle_etr_vkn_mrg_spv.c), x86 Linux (WSL gcc), no Vulkan.
//   synth   package 3.7's test module (tests/etr_vkn_pc16_synth.inc) after its pc16 rewrite: the vertex stage merged (record vectors 0..2
//           at locations 1..3, vector 1 forwarded to location 0, blocks at bindings 6 and 18 with deltas in vector 2): every push-constant
//           load reads the record, every chain of a planned block gets row + delta and a select; the output through spirv-val when
//           SPIRV_VAL is set; refusals (1.4, a plan out of range, an unknown use);
//   flag    the merged writer modules: set / location patched;
//   pack    PACK=<dir of .xgs> (default work/shaders-live65k): every vertex / fragment bundle - pc16 first (block 8), then the merge plan a
//           program would get (record vectors at free locations, every uniform block of source 2 / 5 planned as dynamic) - rewritten or
//           named why not; the built-ins the vertex stages read (VertexIndex / InstanceIndex / ...) and the output locations counted;
//           SPIRV_VAL (+ SPIRV_VAL_EVERY, SPIRV_TMP, SPIRV_TMP_WIN as the pc16 test): rewritten modules through spirv-val.
//   chain   (-DMRG_CHAIN, linked with hle_etr_vkn_spv.cpp + the translator's rewriters) the pack through etr_vkn_spv_graphics first.
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hle_etr_vkn_pc16.h"
#include "../hle_etr_vkn_mrg_spv.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#ifdef MRG_CHAIN
size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out);
void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
const void *vkn_device(void) { return NULL; }
void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
#endif
#include "etr_vkn_pc16_synth.inc"

static uint32_t *wdup(const uint32_t *w, size_t n) { uint32_t *p = malloc(n * 4); memcpy(p, w, n * 4); return p; }
static const char *g_val, *g_tmp = "/tmp", *g_tmp_win;
static int spirv_val_words(const uint32_t *w, size_t n, const char *tag) {   // 1 = valid (or no validator)
    if (!g_val) return 1;
    char p[600]; snprintf(p, sizeof p, "%s/etr_mrg_%s_%d.spv", g_tmp, tag, (int)getpid());
    FILE *f = fopen(p, "wb"); if (!f) return 0; fwrite(w, 4, n, f); fclose(f);
    char cmd[1400]; const char *base = strrchr(p, '/');
    if (g_tmp_win && base) snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 '%s%s' > /dev/null 2>&1", g_val, g_tmp_win, base);
    else snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 %s > /dev/null 2>&1", g_val, p);
    return system(cmd) == 0;
}
static void spirv_val_show(const uint32_t *w, size_t n) {
    if (!g_val) return;
    char p[600]; snprintf(p, sizeof p, "%s/etr_mrg_show_%d.spv", g_tmp, (int)getpid());
    FILE *f = fopen(p, "wb"); if (!f) return; fwrite(w, 4, n, f); fclose(f);
    char cmd[1400]; const char *base = strrchr(p, '/');
    snprintf(cmd, sizeof cmd, "%s --target-env vulkan1.1 '%s%s' 2>&1 | head -4", g_val, g_tmp_win && base ? g_tmp_win : "", g_tmp_win && base ? base : p);
    if (system(cmd)) {}
}
static int count_op(const uint32_t *w, size_t n, uint32_t opc) { int c = 0; for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == opc) c++; return c; }

static void run_synth(void) {
    const size_t n = sizeof k_synth / 4;
    uint32_t *w = wdup(k_synth, n); size_t m = n; etr_vkn_pc16_res r16;
    CHECK_EQ(etr_vkn_pc16_rewrite(&w, &m, 18, 0, &r16), 1);   // block 8: rows 0 -> push constants, the dynamic row a select, row 2 kept
    etr_mrg_scan_t s; CHECK_EQ(etr_vkn_mrg_scan(w, m, &s), 0); CHECK(s.ok); CHECK(s.has_pc); CHECK_EQ(s.in_locs, 0); CHECK_EQ(s.out_end, 0); CHECK_EQ(s.builtins, 0);
    etr_mrg_plan p; memset(&p, 0, sizeof p);
    p.stage = 0; p.pc_vec = 0; p.in_first = 0; p.in_n = 3; p.in_loc[0] = 1; p.in_loc[1] = 2; p.in_loc[2] = 3; p.fwd_n = 1; p.fwd_loc[0] = 0;
    p.nblk = 2; p.blk[0] = (etr_mrg_blk){0, 6, 2, 0, 0}; p.blk[1] = (etr_mrg_blk){0, 18, 2, 1, 1};
    const int sel0 = count_op(w, m, 169), bc0 = count_op(w, m, 124);
    uint32_t *orig = wdup(w, m); const size_t m0 = m;
    etr_mrg_res res;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &p, &res), 1);
    CHECK_EQ(res.pc_loads, 3);    // x0, x1 (row 0) and the select's row-0 load
    CHECK_EQ(res.blk_chains, 3);  // vp_c1 row 0, vp_c11 the dynamic row and row 2
    CHECK_EQ(res.blk_loads, 3); CHECK_EQ(res.fwd, 1);
    CHECK_EQ(res.foot[0], 1); CHECK_EQ(res.foot[1], ETR_MRG_FOOT_ANY);   // [3.6б-2] vp_c1: row 0 only; vp_c11: a dynamic row
    CHECK_EQ(count_op(w, m, 169), sel0 + 3); CHECK_EQ(count_op(w, m, 124), bc0 + 3);
    CHECK_EQ(count_op(w, m, 176), 3); CHECK_EQ(count_op(w, m, 128), 3);
    etr_mrg_scan_t s2; CHECK_EQ(etr_vkn_mrg_scan(w, m, &s2), 0); CHECK_EQ(s2.in_locs, 0xe); CHECK_EQ(s2.out_end, 1);
    { uint32_t e0 = 0, e1 = 0; for (size_t i = 5; i < m0; i += orig[i] >> 16) if ((orig[i] & 0xffff) == 15) e0 = orig[i] >> 16;
      for (size_t i = 5; i < m; i += w[i] >> 16) if ((w[i] & 0xffff) == 15) e1 = w[i] >> 16;
      CHECK_EQ(e1, e0 + 4); }   // three inputs and one output joined the interface
    CHECK(spirv_val_words(orig, m0, "so")); CHECK(spirv_val_words(w, m, "sr"));
    if (!spirv_val_words(w, m, "sr")) spirv_val_show(w, m);
    free(w);
    {   // [3.6б-2] the condition: the entry block split, the predicate read, the position written and a return; spirv-val
        uint32_t *wc = wdup(orig, m0); size_t mc = m0; etr_mrg_plan pc = p; pc.cond = 1; pc.cond_vec = 2; pc.cond_comp = 2; pc.cond_set = 3;
        etr_mrg_res rc2; CHECK_EQ(etr_vkn_mrg_rewrite(&wc, &mc, &pc, &rc2), 1); CHECK_EQ(rc2.cond_kill, 1);
        CHECK_EQ(count_op(wc, mc, 253), count_op(orig, m0, 253) + 1);   // one more OpReturn
        CHECK_EQ(count_op(wc, mc, 247), count_op(orig, m0, 247) + 1);   // one more OpSelectionMerge
        CHECK(spirv_val_words(wc, mc, "sc")); if (!spirv_val_words(wc, mc, "sc")) spirv_val_show(wc, mc);
        free(wc);
        wc = wdup(orig, m0); mc = m0; pc.cond_vec = 7;   // (a vector the plan does not read)
        CHECK_EQ(etr_vkn_mrg_rewrite(&wc, &mc, &pc, &rc2), -1); CHECK_EQ(rc2.why, ETR_MRG_W_PLAN); free(wc);
        wc = wdup(orig, m0); mc = m0; pc.cond_vec = 2; pc.stage = 4; pc.fwd_n = 0;   // (a fragment plan with the condition)
        CHECK_EQ(etr_vkn_mrg_rewrite(&wc, &mc, &pc, &rc2), -1); free(wc);
    }
    // the fragment form of the same module is a vertex entry point: refused as a fragment plan
    w = wdup(orig, m0); m = m0; etr_mrg_plan pf = p; pf.stage = 4; pf.fwd_n = 0; pf.pc_vec = 1; pf.in_first = 1; pf.in_n = 2; pf.blk[0].vec = 2; pf.blk[1].vec = 2;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &pf, &res), -1); CHECK_EQ(res.why, ETR_MRG_W_ENTRY); free(w);
    // a plan whose block vector is not read: refused; SPIR-V 1.4: refused; no block, no push constants, no forwarding: 0
    w = wdup(orig, m0); m = m0; etr_mrg_plan pb = p; pb.blk[0].vec = 5;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &pb, &res), -1); CHECK_EQ(res.why, ETR_MRG_W_PLAN); free(w);
    w = wdup(orig, m0); m = m0; w[1] = 0x10400;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &p, &res), -1); CHECK_EQ(res.why, ETR_MRG_W_VERSION); free(w);
    w = wdup(k_synth, n); m = n; etr_mrg_plan p0; memset(&p0, 0, sizeof p0); p0.stage = 0; p0.in_n = 1; p0.in_loc[0] = 1;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &p0, &res), 0); CHECK(m == n && !memcmp(w, k_synth, n * 4)); free(w);
    // the unrewritten module (block 8 still a block, no push constants): both blocks planned - the deltas alone
    w = wdup(k_synth, n); m = n;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &p, &res), 1); CHECK_EQ(res.pc_loads, 0); CHECK_EQ(res.blk_chains, 5); CHECK_EQ(res.blk_loads, 5);
    CHECK(spirv_val_words(w, m, "su")); free(w);
    // an unknown use of a planned block (OpCopyObject of the variable): refused
    uint32_t var = 0, pt = 0; size_t at = 0;
    for (size_t i = 5; i < n; i += k_synth[i] >> 16) { if ((k_synth[i] & 0xffff) == 71 && k_synth[i + 2] == 33 && k_synth[i + 3] == 6) var = k_synth[i + 1]; if ((k_synth[i] & 0xffff) == 56) at = i; }
    for (size_t i = 5; i < n; i += k_synth[i] >> 16) if ((k_synth[i] & 0xffff) == 59 && k_synth[i + 2] == var) pt = k_synth[i + 1];
    w = malloc((n + 4) * 4); memcpy(w, k_synth, at * 4); const uint32_t cp[4] = {4u << 16 | 83, pt, k_synth[3], var}; memcpy(w + at, cp, 16); memcpy(w + at + 4, k_synth + at, (n - at) * 4);
    w[3] = k_synth[3] + 1; m = n + 4;
    CHECK_EQ(etr_vkn_mrg_rewrite(&w, &m, &p, &res), -1); CHECK_EQ(res.why, ETR_MRG_W_USE); free(w);
    free(orig);
    printf("synth: push loads 3, block chains 3, forwarded 1; refusals ok\n");
}
static void run_flag(void) {
    uint32_t o[1024];
    for (int k = 0; k < 3; k++) {
        const size_t n = etr_vkn_mrg_flag_spv(k, 3, 7, o, 1024);
        CHECK(n > 20);
        int set = -1, loc = -1; for (size_t i = 5; i < n; i += o[i] >> 16) { if ((o[i] & 0xffff) == 71 && o[i + 2] == 34) set = (int)o[i + 3]; if ((o[i] & 0xffff) == 71 && o[i + 2] == 30) loc = (int)o[i + 3]; }
        CHECK_EQ(set, 3); CHECK_EQ(loc, 7);
        CHECK(spirv_val_words(o, n, "flag"));
    }
    CHECK_EQ(etr_vkn_mrg_flag_spv(6, 0, 0, o, 1024), 0); CHECK_EQ(etr_vkn_mrg_flag_spv(0, 0, 0, o, 8), 0);   // ([5.20 V0] kinds 3..5: the id writers)
}

// ---- the whole pack ----
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xb;
static int g_bda;   // [5.15в 30.11] PACK_BDA=1: every block through its device address (two record words a block)
static int g_pull;  // [5.15д 1.12] PACK_PULL=1 (with PACK_BDA=1): every vertex stage pulls its inputs (min(inputs, 4) stream slots after the deltas)
static int g_pull_ok, g_pull_locs, g_pull_refused, g_pull_none;
static void run_pack(const char *dir) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s absent - skipped\n", dir); return; }
    const int every = getenv("SPIRV_VAL_EVERY") ? atoi(getenv("SPIRV_VAL_EVERY")) : 1;
    int st_n[5] = {0}, rew[5] = {0}, zero[5] = {0}, why[ETR_MRG_W_N] = {0}, vals = 0, val_fail = 0, val_orig_fail = 0, k = 0, chained = 0, noroom = 0;
    int bi[5] = {0}, nblk_hist[6] = {0}, out_hist[5] = {0}; uint64_t pcl = 0, bch = 0, bld = 0, vidl = 0;
    int nt_skip = 0, t_try = 0, t_ok = 0, t_refused = 0, c_ok = 0, c_refused = 0, foot_any = 0, foot_k = 0, foot_hist[5] = {0}; uint64_t tld = 0, tpl = 0;   // [3.6б-2]
    struct dirent *e;
    while ((e = readdir(d))) {
        const size_t L = strlen(e->d_name);
        if (L < 5 || strcmp(e->d_name + L - 4, ".xgs")) continue;
        char path[1024]; snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); const long len = ftell(f); rewind(f);
        uint8_t *b = malloc((size_t)len); if (fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); continue; } fclose(f);
        uint32_t h[8]; memcpy(h, b, 32);
        const uint32_t st = h[2];
        if (st != 0 && st != 4) { free(b); continue; }
        st_n[st]++;
        uint32_t bind8 = ~0u; etr_mrg_plan p; memset(&p, 0, sizeof p); p.stage = (int)st;
        uint16_t vs_in = 0; uint32_t tb[ETR_MRG_BLKS], ntb = 0;
        for (uint32_t i = 0; i < h[3]; i++) {
            xb x; memcpy(&x, b + 32 + 32 * i, 32);
            if (x.source == 2 && x.slot == 8) bind8 = x.binding;
            if (x.type == 6 && (x.source == 2 || x.source == 5) && p.nblk < ETR_MRG_BLKS) { p.blk[p.nblk] = (etr_mrg_blk){0, x.binding, 0, (uint8_t)(p.nblk & 3), 0}; p.nblk++; }
            if (x.type == 1 && (x.source == 9 || x.source == 7) && ntb < ETR_MRG_BLKS) tb[ntb++] = x.binding;   // [3.6б-2] the combined samplers the draw path makes bindless
        }
        for (uint32_t q = 0; q < h[4]; q++) { uint32_t l; memcpy(&l, b + 32 + 32ull * h[3] + 4ull * q, 4); if (l < 16) vs_in |= (uint16_t)(1u << l); }
        const size_t off = 32 + 32ull * h[3] + 4ull * h[4] + h[5]; size_t n = h[6] / 4;
        uint32_t *w = malloc(h[6]); memcpy(w, b + off, h[6]); free(b);
#ifdef MRG_CHAIN
        { uint32_t *o = NULL, a = 0; const size_t k2 = etr_vkn_spv_graphics(w, n, st, &a, &o); if (k2 && o) { free(w); w = o; n = k2; chained++; } }
#endif
        if (bind8 != ~0u) { etr_vkn_pc16_res r16; (void)etr_vkn_pc16_rewrite(&w, &n, bind8, st ? ETR_PC16_FS_OFF : ETR_PC16_VS_OFF, &r16); }
        etr_mrg_scan_t s; if (etr_vkn_mrg_scan(w, n, &s)) { why[ETR_MRG_W_MALFORMED]++; free(w); continue; }
        if (st == 0) { if (s.builtins & ETR_MRG_B_VERTEX) bi[0]++; if (s.builtins & ETR_MRG_B_INSTANCE) bi[1]++; if (s.builtins & ETR_MRG_B_BASEV) bi[2]++; if (s.builtins & ETR_MRG_B_BASEI) bi[3]++; if (s.builtins & ETR_MRG_B_DRAW) bi[4]++;
                       out_hist[s.out_end < 4 ? 0 : s.out_end < 8 ? 1 : s.out_end < 12 ? 2 : s.out_end < 16 ? 3 : 4]++; }
        // the plan: FS deltas 4 a vector from vector 2, VS deltas after them (here: a stage alone, its own deltas from vector 2)
        const uint32_t bw = g_bda ? 2 : 1, nd = (bw * p.nblk + 3) / 4; nblk_hist[nd > 5 ? 5 : nd]++;
        for (uint32_t q = 0; q < p.nblk; q++) { p.blk[q].vec = (uint8_t)(2 + bw * q / 4); p.blk[q].comp = (uint8_t)(bw * q % 4); }
        p.bda = (uint8_t)g_bda;
        const uint32_t npl = st == 0 && g_pull ? (uint32_t)__builtin_popcount((uint32_t)(vs_in | s.in_locs)) : 0, pslots = npl > 4 ? 4 : npl;   // [5.15д]
        const uint32_t npv = st == 0 && g_pull && pslots ? (pslots + 1 + 3) / 4 : 0;
        const uint32_t nvec = 2 + nd + npv;
        if (st == 0 && g_pull) { p.pull = 1; p.pull_n = (uint8_t)pslots; p.pull_vec = (uint8_t)(2 + nd); p.pull_comp = 0; p.pull_spec = 0x4400; }
        if (st == 0) {
            p.pc_vec = 0; p.in_first = 0; p.in_n = nvec; uint32_t l = 0, used = g_pull ? 0u : (uint32_t)(vs_in | s.in_locs);
            for (uint32_t v = 0; v < nvec; v++) { while (l < 16 && (used >> l & 1)) l++; p.in_loc[v] = l++; }
            if (l > 16) { noroom++; free(w); continue; }
            p.fwd_n = 1 + nd; for (uint32_t v = 0; v < p.fwd_n; v++) p.fwd_loc[v] = s.out_end + v;
            if ((s.builtins & ETR_MRG_B_VERTEX) && !g_pull) { p.vid = 1; p.vid_vec = 1; p.vid_comp = 3; }   // ([5.15д] a pulled VS: vertexOffset 0, no compensation)
        } else {
            p.pc_vec = 1; p.in_first = 1; p.in_n = nvec - 1; for (uint32_t v = 0; v < p.in_n; v++) p.in_loc[v] = s.in_end + v;
        }
        // [3.6б-2] the textures in vectors after the deltas (as many as fit), the condition in the VS (vector 1, z; set 3), heaps at sets 5 / 6
        etr_mrg_plan p0 = p;
        const uint32_t vcap = g_pull ? ETR_MRG_VECS : ETR_MRG_VECS_OLD;   // [5.15д] (12 record vectors for a pulled VS, else 8 as before)
        const uint32_t tvec = nvec, room = tvec < vcap ? (vcap - tvec) * 4 : 0, nt = ntb < room ? ntb : room;
        for (uint32_t t = 0; t < nt; t++) p.tex[p.ntex++] = (etr_mrg_blk){0, tb[t], (uint8_t)(tvec + t / 4), (uint8_t)(t % 4), (uint8_t)t};
        if (nt) {
            p.in_n += (nt + 3) / 4;
            if (st == 0) { uint32_t l = 0, used = g_pull ? 0u : (uint32_t)(vs_in | s.in_locs); for (uint32_t v = 0; v < p.in_n; v++) { while (l < 16 && (used >> l & 1)) l++; p.in_loc[v] = l++; } if (l > 16) { p = p0; nt_skip++; } }
            else for (uint32_t v = 0; v < p.in_n; v++) p.in_loc[v] = s.in_end + v;
        }
        p.tex_set = 5; p.samp_set = 6; p.tex_cap = 65536; p.samp_cap = 4096;
        if (st == 0) { p.cond = 1; p.cond_vec = 1; p.cond_comp = 2; p.cond_set = 3; }
        if (p.ntex) t_try++;
        uint32_t *orig = wdup(w, n); const size_t n0 = n;
        etr_mrg_res r;
        int rc = etr_vkn_mrg_rewrite(&w, &n, &p, &r);
        if (rc < 0 && (r.why == ETR_MRG_W_TEX || r.why == ETR_MRG_W_POSITION)) {   // (the draw path plans again without them)
            if (r.why == ETR_MRG_W_TEX) t_refused++; else c_refused++;
            if (r.why == ETR_MRG_W_TEX && st == 0) { etr_mrg_plan pq = p0; pq.cond = 1; pq.cond_vec = 1; pq.cond_comp = 2; pq.cond_set = 3; p = pq; rc = etr_vkn_mrg_rewrite(&w, &n, &p, &r); if (rc < 0 && r.why == ETR_MRG_W_POSITION) c_refused++; }
            if (rc < 0 && (r.why == ETR_MRG_W_TEX || r.why == ETR_MRG_W_POSITION)) { p = p0; rc = etr_vkn_mrg_rewrite(&w, &n, &p, &r); }
        }
        if (rc == 1 && getenv("PACK_DUMP") && strstr(e->d_name, getenv("PACK_DUMP"))) {   // [5.15д] PACK_DUMP=<key>: the rewritten module to PACK_DUMP_TO
            FILE *df = fopen(getenv("PACK_DUMP_TO") ? getenv("PACK_DUMP_TO") : "/tmp/pack_dump.spv", "wb"); if (df) { fwrite(w, 4, n, df); fclose(df); }
        }
        if (st == 0 && g_pull) { if (rc == 1 && r.pull_locs) { g_pull_ok++; g_pull_locs += __builtin_popcount(r.pull_locs); } else if (rc < 0 && r.why == ETR_MRG_W_PULL) g_pull_refused++; else if (rc >= 0) g_pull_none++; }   // [5.15д]
        if (rc == 1) {
            if (p.ntex && r.tex_loads) { t_ok++; tld += r.tex_loads; tpl += (uint64_t)__builtin_popcount(r.tex_used); }
            if (r.cond_kill) c_ok++;
            for (uint32_t k = 0; k < p.nblk; k++) { if (r.foot[k] == ETR_MRG_FOOT_ANY) foot_any++; else if (r.foot[k]) { foot_k++; foot_hist[r.foot[k] <= 4 ? 0 : r.foot[k] <= 16 ? 1 : r.foot[k] <= 64 ? 2 : r.foot[k] <= 256 ? 3 : 4]++; } }
        }
        if (rc < 0) { why[r.why]++; if (why[r.why] <= 3) printf("pack: %s stage %u refused: %s\n", e->d_name, st, etr_vkn_mrg_why(r.why)); }
        else if (!rc) zero[st]++;
        else {
            rew[st]++; vidl += r.vid_loads; pcl += r.pc_loads; bch += r.blk_chains; bld += r.blk_loads;
            if (g_val && (k++ % (every > 0 ? every : 1)) == 0) {
                const int ok_o = spirv_val_words(orig, n0, "po"), ok_r = spirv_val_words(w, n, "pr"); vals++;
                if (!ok_o) val_orig_fail++;
                else if (!ok_r) { val_fail++; if (val_fail <= 3) { printf("pack: %s: rewritten module fails spirv-val:\n", e->d_name); spirv_val_show(w, n); } }
            }
        }
        free(orig); free(w);
    }
    closedir(d);
    int refused = 0; for (int i = 1; i < ETR_MRG_W_N; i++) refused += why[i];
    printf("pack: VS %d, FS %d; rewritten VS %d, FS %d; nothing to do %d; refused %d", st_n[0], st_n[4], rew[0], rew[4], zero[0] + zero[4], refused);
    for (int i = 1; i < ETR_MRG_W_N; i++) if (why[i]) printf(" [%s %d]", etr_vkn_mrg_why(i), why[i]);
    printf("; no input room %d; VertexIndex loads compensated %llu; push loads %llu, block chains %llu, block loads %llu; VS reading VertexIndex %d, InstanceIndex %d, BaseVertex %d, BaseInstance %d, DrawIndex %d; "
           "VS output end <4/<8/<12/<16/more %d/%d/%d/%d/%d; delta vectors 0/1/2/3/4/5+ %d/%d/%d/%d/%d/%d; through the graphics chain first %d",
           noroom, (unsigned long long)vidl, (unsigned long long)pcl, (unsigned long long)bch, (unsigned long long)bld, bi[0], bi[1], bi[2], bi[3], bi[4], out_hist[0], out_hist[1], out_hist[2], out_hist[3], out_hist[4],
           nblk_hist[0], nblk_hist[1], nblk_hist[2], nblk_hist[3], nblk_hist[4], nblk_hist[5], chained);
    if (g_val) printf("; spirv-val: %d pairs, rewritten failing %d (originals failing %d)", vals, val_fail, val_orig_fail);
    if (g_bda) printf("; [5.15в] PACK_BDA=1: blocks through their device address");
    if (g_pull) printf("; [5.15д] PACK_PULL=1: VS pulled %d (inputs pulled %d), without inputs %d, refused for the pulling %d", g_pull_ok, g_pull_locs, g_pull_none, g_pull_refused);
    printf("\n");
    printf("pack [3.6б-2]: stages with textures planned %d (no input room for them %d), rewritten with them %d (texture loads %llu, textures read %llu), refused for a texture use %d; "
           "VS with the condition %d, refused (no position) %d; delta blocks read at constant rows %d (rows <=4 / <=16 / <=64 / <=256 / more: %d / %d / %d / %d / %d), at a computed row %d\n",
           t_try, nt_skip, t_ok, (unsigned long long)tld, (unsigned long long)tpl, t_refused, c_ok, c_refused, foot_k, foot_hist[0], foot_hist[1], foot_hist[2], foot_hist[3], foot_hist[4], foot_any);
    CHECK(t_ok > 0); CHECK(c_ok > 0);
    CHECK_EQ(refused, 0); CHECK_EQ(val_fail, 0); CHECK_EQ(val_orig_fail, 0);
    CHECK(rew[0] > 0 && rew[4] > 0);
}

int main(void) {
#ifdef MRG_CHAIN
    etr_vkn_spv_test_cfg(128, 0x1f, 0xff, 0, 1, 0, "", 1, 1);
#endif
    g_val = getenv("SPIRV_VAL"); g_bda = getenv("PACK_BDA") && atoi(getenv("PACK_BDA")); if (getenv("SPIRV_TMP")) g_tmp = getenv("SPIRV_TMP"); g_tmp_win = getenv("SPIRV_TMP_WIN");
    g_pull = getenv("PACK_PULL") && atoi(getenv("PACK_PULL"));   // [5.15д]
    run_synth();
    run_flag();
    const char *p = getenv("PACK"); char def[512];
    if (!p) { snprintf(def, sizeof def, "%s", "work/shaders-live65k"); p = def; }
    if (*p) run_pack(p);
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
