// [ETERNAL route B] Host test of package 3.6б's CPU half (dm/host/hle_etr_vkn_merge.c) alone, x86 Linux (WSL gcc), no Vulkan device:
//   plan     the record layout of a program (etr_vkn_merge_plan_prog): words, vectors, locations, the two stage plans; refusals (built-ins,
//            no input / flat location, too many words);
//   pair     every rule of a run (etr_vkn_merge_pair) by one changed field each; vertexOffset from stream offsets (two streams, one stride 0);
//   records  a random walk: random draws, runs formed by the rule, each draw's record + command made and decoded back (etr_vkn_merge_check
//            = 0); one corrupted word / command field at a time is caught;
//   runs     take / flush through stub emitters: arrival order kept, a run of one emitted as a plain draw, a run of n as one multi-draw with
//            n commands (the records read back from the stub ring = the draws), the longest run cut by DM_VK_NATIVE_MERGE_MAX, mode 2 checks
//            and draws one by one; two threads on two contexts (TSan).
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../../gfx/vkn/vkn.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_merge.h"
#include "../hle_etr_vkn_rec1.h"   // [5.15 30.11]
#include "../hle_etr_vkn_vtx.h"    // [5.15д 2.12]

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the neighbours
int etr_vkn_mode(void) { return VKN_NATIVE; }
const vkn_dev *vkn_device(void) { return NULL; }
uint64_t etr_vkn_frame_presents(void) { return 0; }
VkPipeline vkn_pso_get(const vkn_pso_key *k, const vkn_pso_src *s, int *built, uint64_t *ns) { (void)k; (void)s; (void)built; (void)ns; return VK_NULL_HANDLE; }
uint64_t vkn_pso_key_hash(const vkn_pso_key *k) { return 1 + k->word; }
VkShaderModule vkn_module_create(const uint32_t *w, size_t n) { (void)w; (void)n; return (VkShaderModule)(uintptr_t)0x77; }
enum { JMAX = 8192 };
typedef struct { int ctx, kind; uint32_t count, n; uint64_t ibo; } jent;   // kind 0 a draw, 1 a multi-draw (n commands)
static __thread jent t_j[JMAX]; static __thread int t_nj;
static __thread uint8_t t_ring[1 << 20]; static __thread size_t t_rused;
static __thread uint32_t *t_cmd, *t_rec;
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) {
    (void)cb; (void)first; (void)first_index; if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 0, p->count, 1, p->ibo}; return 0;
}
void etr_vkn_draw_emit_end(int ctx) { (void)ctx; }
int etr_vkn_draw_ring(int ctx, uint64_t bytes, VkBuffer *buf, VkDeviceSize *off, void **cpu) {
    (void)ctx; if (t_rused + bytes > sizeof t_ring) t_rused = 0;
    *buf = (VkBuffer)(uintptr_t)0x99; *off = t_rused; *cpu = t_ring + t_rused; t_rused += (bytes + 15) & ~15ull; return 0;
}
// [2.2 27.11] hle_etr_vkn_vis.c's half of the visibility counter: a region of 64 records per thread, armed / mode as the test says
#define FOLD_BUF ((VkBuffer)(uintptr_t)0x98)
static __thread int t_fmode, t_farmed; static __thread uint32_t t_fc[5 * 64], t_fe[64][3], t_fn; static __thread int t_frec_draws;
int etr_vkn_vis_fold_mode(int ctx) { (void)ctx; return t_fmode; }
int etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    (void)ctx; if (!t_fmode || !t_farmed || t_fn + n > 64) return -1;
    *first = t_fn; *buf = FOLD_BUF; *off = 20ull * t_fn; *cmd = t_fc + 5 * t_fn; memset(t_fe + t_fn, 0, sizeof *t_fe * n); t_fn += n; return 0;
}
void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src) { (void)ctx; if (rec < 64) { t_fe[rec][0] = cw; t_fe[rec][1] = (uint32_t)src; t_fe[rec][2] = 1; } }
void etr_vkn_vis_fold_note(int kind, uint32_t n) { (void)kind; (void)n; }
int etr_vkn_draw_emit_rec(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, VkBuffer rb, VkDeviceSize ro, uint32_t *rw) {
    (void)cb; (void)first; (void)rw; CHECK(rb == FOLD_BUF); if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 2, p->count, 1, ro}; t_frec_draws++; return 0;
}
int etr_vkn_draw_emit_run(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *first, const etr_vkn_mx *fx, uint32_t n, VkBuffer cbuf, VkDeviceSize coff, VkBuffer rbuf, VkDeviceSize roff) {
    (void)cb; (void)fx; (void)rbuf;
    t_cmd = cbuf == FOLD_BUF ? t_fc + coff / 4 : (uint32_t *)(t_ring + coff); t_rec = (uint32_t *)(t_ring + roff);   // [2.2] (the counter's records)
    if (t_nj < JMAX) t_j[t_nj++] = (jent){ctx, 1, first->count, n, first->ibo};
    return 0;
}

// ---- plan
static void run_plan(void) {
    etr_mrg_scan_t vs = {.ok = 1, .out_end = 5}, fs = {.ok = 1, .in_end = 7};
    const etr_vkn_mdyn d[5] = {{2, 0, 0, 1}, {2, 4, 4, 1}, {2, 6, 0, 0}, {2, 10, 4, 1}, {2, 48, 0, 1}};   // VS delta, FS delta, VS equal, FS delta, VS delta
    etr_vkn_mprog mp; etr_mrg_plan pv, pf;
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 0x0003, &vs, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_OK);
    CHECK_EQ(mp.nvec, 4); CHECK_EQ(mp.nf, 2);            // words 0..7 the push constants, FS deltas 8 9 (vector 2), VS deltas 12 13 (vector 3)
    CHECK_EQ(mp.dword[0], 12); CHECK_EQ(mp.dword[1], 8); CHECK_EQ(mp.dword[2], -1); CHECK_EQ(mp.dword[3], 9); CHECK_EQ(mp.dword[4], 13);
    CHECK_EQ(mp.loc[0], 2); CHECK_EQ(mp.loc[1], 3); CHECK_EQ(mp.fwd_loc, 7);
    CHECK_EQ(pv.in_n, mp.nvec); CHECK_EQ(pv.fwd_n, 2); CHECK_EQ(pv.fwd_loc[0], 7); CHECK_EQ(pv.fwd_loc[1], 8); CHECK_EQ(pv.nblk, 2); CHECK_EQ(pv.vid, 0);
    CHECK_EQ(pf.in_first, 1); CHECK_EQ(pf.in_n, 2); CHECK_EQ(pf.in_loc[0], 7); CHECK_EQ(pf.nblk, 2); CHECK_EQ(pf.blk[0].vec, 2); CHECK_EQ(pf.blk[1].comp, 1);
    // a VertexIndex reader: the vertexOffset word right after the FS deltas
    etr_mrg_scan_t vv = vs; vv.builtins = ETR_MRG_B_VERTEX;
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 0x0003, &vv, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_OK);
    CHECK_EQ(mp.vid_word, 12); CHECK_EQ(mp.dword[0], 13); CHECK_EQ(mp.dword[4], 14); CHECK(pv.vid && pv.vid_vec == 3 && pv.vid_comp == 0); CHECK_EQ(mp.nvec, 4);
    // no fragment stage: one forwarded vector (a writer's stamp), FS-stage blocks refused
    const etr_vkn_mdyn dv[2] = {{0, 0, 0, 1}, {0, 6, 0, 1}};
    CHECK_EQ(etr_vkn_merge_plan_prog(dv, 2, 0x0001, &vs, NULL, 32, &mp, &pv, &pf), ETR_MRG_P_OK); CHECK_EQ(mp.nf, 1); CHECK_EQ(mp.nvec, 3); CHECK_EQ(mp.fwd_loc, 5);
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 0x0003, &vs, NULL, 32, &mp, &pv, &pf), ETR_MRG_P_STAGES);
    // refusals
    etr_mrg_scan_t vi = vs; vi.builtins = ETR_MRG_B_INSTANCE; CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 3, &vi, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_BUILTIN);
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 0x3fff, &vs, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_NOROOM_IN);
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 3, &vs, &fs, 8, &mp, &pv, &pf), ETR_MRG_P_NOROOM_OUT);
    etr_vkn_mdyn many[30]; for (int k = 0; k < 30; k++) many[k] = (etr_vkn_mdyn){2, (uint32_t)k * 6, 0, 1};
    CHECK_EQ(etr_vkn_merge_plan_prog(many, 30, 3, &vs, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_WORDS);
    // [3.6б-2] textures and the condition: FS handles after the FS deltas (forwarded), the condition word after vertexOffset, VS deltas, VS handles
    const etr_vkn_mtex tx[3] = {{2, 20, 4, 7}, {2, 21, 0, 8}, {2, 22, 4, 9}};
    const etr_vkn_mplan_in in = {tx, 3, 1, 3, 0, 1, 65536, 4096, 0, 0, 0};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x0003, &vv, &fs, 32, &in, &mp, &pv, &pf), ETR_MRG_P_OK);
    CHECK_EQ(mp.dword[1], 8); CHECK_EQ(mp.dword[3], 9); CHECK_EQ(mp.tword[0], 10); CHECK_EQ(mp.tword[2], 11);   // FS: deltas 8 9, handles 10 11 (vector 2)
    CHECK_EQ(mp.vid_word, 12); CHECK_EQ(mp.cond_word, 13); CHECK_EQ(mp.dword[0], 14); CHECK_EQ(mp.dword[4], 15); CHECK_EQ(mp.tword[1], 16);
    CHECK_EQ(mp.ntex, 3); CHECK_EQ(mp.tb[0], 7); CHECK_EQ(mp.tb[1], 8); CHECK_EQ(mp.tb[2], 9); CHECK_EQ(mp.nvec, 5); CHECK_EQ(mp.nf, 2);
    CHECK(pv.cond && pv.cond_vec == 3 && pv.cond_comp == 1 && pv.cond_set == 3); CHECK_EQ(pv.ntex, 1); CHECK_EQ(pv.tex[0].vec, 4); CHECK_EQ(pv.tex[0].binding, 21);
    CHECK_EQ(pf.ntex, 2); CHECK(pf.tex[0].vec == 2 && pf.tex[0].comp == 2 && pf.tex[1].comp == 3); CHECK(pf.tex_cap == 65536 && pf.samp_cap == 4096 && pf.tex_set == 0 && pf.samp_set == 1);
    CHECK_EQ(pf.in_n, 2); CHECK_EQ(pv.fwd_n, 2);
    etr_vkn_mtex many_t[17]; for (int k = 0; k < 17; k++) many_t[k] = (etr_vkn_mtex){2, 30u + (uint32_t)k, 4, (uint8_t)k};
    const etr_vkn_mplan_in in2 = {many_t, 17, 0, 0, 0, 1, 1, 1, 0, 0, 0};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 3, &vs, &fs, 32, &in2, &mp, &pv, &pf), ETR_MRG_P_WORDS);
    const etr_vkn_mplan_in in3 = {tx, 3, 0, 0, 0, 1, 1, 1, 0, 0, 0};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 3, &vs, NULL, 32, &in3, &mp, &pv, &pf), ETR_MRG_P_STAGES);   // (an FS texture without a fragment stage)
    // footprints: the larger of the two stages, ANY wins; a non-delta block stays ANY
    CHECK_EQ(etr_vkn_merge_plan_prog(d, 5, 0x0003, &vs, &fs, 32, &mp, &pv, &pf), ETR_MRG_P_OK);
    etr_mrg_res rv, rf; memset(&rv, 0, sizeof rv); memset(&rf, 0, sizeof rf);
    rv.foot[0] = 3; rv.foot[1] = 9; rf.foot[0] = 5; rf.foot[1] = ETR_MRG_FOOT_ANY;   // VS blocks: d0, d4; FS blocks: d1, d3
    etr_vkn_merge_set_foot(&mp, &pv, &rv, &pf, &rf);
    CHECK_EQ(mp.foot[0], 3); CHECK_EQ(mp.foot[4], 9); CHECK_EQ(mp.foot[1], 5); CHECK_EQ(mp.foot[3], ETR_MRG_FOOT_ANY); CHECK_EQ(mp.foot[2], ETR_MRG_FOOT_ANY);
}

// ---- pair / records
static etr_vkn_mprog g_mp;
static void mk(etr_vkn_pkt *p, etr_vkn_mx *x) {
    memset(p, 0, sizeof *p); memset(x, 0, sizeof *x);
    p->pipe = (VkPipeline)(uintptr_t)0x10; p->pl = (VkPipelineLayout)(uintptr_t)0x20; p->set = (VkDescriptorSet)(uintptr_t)0x30; p->si = 2; p->ndyn = 3;
    p->dyn[0] = 0x1000; p->dyn[1] = 0x8000; p->dyn[2] = 0x400; p->nvb = 2; p->vb[0] = p->vb[1] = (VkBuffer)(uintptr_t)0x40; p->vbo[0] = 0x10000; p->vbo[1] = 0x20000;
    p->ib = (VkBuffer)(uintptr_t)0x50; p->ibo = 0x600; p->itype = VK_INDEX_TYPE_UINT16; p->count = 30; p->has_pc = 1;
    for (int k = 0; k < 32; k++) p->pc[k] = (uint8_t)k;
    x->mp = &g_mp; x->mpipe = (VkPipeline)(uintptr_t)0x11; x->wset = (VkDescriptorSet)(uintptr_t)0x31; x->used = 3; x->stride[0] = 16; x->stride[1] = 12;
    x->rows[0] = 16; x->rows[1] = 32; x->rows[2] = 0; x->win[0] = 4096; x->win[1] = 4096; x->win[2] = 0;
}
static void run_pair(void) {
    memset(&g_mp, 0, sizeof g_mp); g_mp.ok = 1; g_mp.nvec = 4; g_mp.nf = 1; for (int k = 0; k < ETR_SORT_NDYN; k++) { g_mp.dword[k] = -1; g_mp.foot[k] = ETR_MRG_FOOT_ANY; }
    g_mp.dword[0] = 8; g_mp.dword[1] = 9; g_mp.vid_word = 10; g_mp.cond_word = -1; for (int k = 0; k < ETR_MRG_TEXN; k++) g_mp.tword[k] = -1;
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx; int32_t vo;
    mk(&a, &ax); mk(&b, &bx);
    b.vbo[0] += 16 * 5; b.vbo[1] += 12 * 5; b.dyn[0] += 256; b.ibo += 60; b.count = 9; b.pc[3] = 0xee;
    CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_OK); CHECK_EQ(vo, 5);
    b.vbo[1] += 12; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_VBOFF); b.vbo[1] -= 12;
    b.vbo[0] += 4; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_VBOFF); b.vbo[0] -= 4;
    bx.used = 1; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_VB); bx.used = 3;
    { etr_vkn_pkt c = b; c.vb[1] = (VkBuffer)(uintptr_t)0x41; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_VB); }
    { etr_vkn_mx y = bx; y.stride[1] = 0; etr_vkn_mx ay = ax; ay.stride[1] = 0; etr_vkn_pkt c = b; c.vbo[1] = a.vbo[1];
      CHECK_EQ(etr_vkn_merge_pair(&a, &ay, &c, &y, &vo), ETR_MRG_R_OK); CHECK_EQ(vo, 5); c.vbo[1] += 4; CHECK_EQ(etr_vkn_merge_pair(&a, &ay, &c, &y, &vo), ETR_MRG_R_VBOFF); }
    { etr_vkn_pkt c = b; c.dyn[2] += 256; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_DYN); }
    { etr_vkn_pkt c = b; c.dyn[0] = a.dyn[0] - 256; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_WIN); }
    { etr_vkn_pkt c = b; c.dyn[0] = a.dyn[0] + 8; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_WIN); }
    { etr_vkn_pkt c = b; c.dyn[0] = a.dyn[0] + 16 * (4096 - 16); CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_OK); c.dyn[0] += 16; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_WIN); }
    { etr_vkn_mx y = bx; y.win[0] = 16; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &y, &vo), ETR_MRG_R_WIN); }
    { etr_vkn_pkt c = b; c.pipe = (VkPipeline)(uintptr_t)0x12; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_PIPE); }
    { etr_vkn_pkt c = b; c.wpl = (VkPipelineLayout)(uintptr_t)0x21; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_LAYOUT); }
    { etr_vkn_mx y = bx; y.wset = (VkDescriptorSet)(uintptr_t)0x32; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &y, &vo), ETR_MRG_R_SET); }
    { etr_vkn_pkt c = b; c.set = (VkDescriptorSet)(uintptr_t)0x33; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_OK); }   // (another set, the same window set)
    { etr_vkn_pkt c = b; c.wset = (VkDescriptorSet)(uintptr_t)0x34; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_WSET); }
    { etr_vkn_pkt c = b; c.dv.lw = 2; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_DYNSTATE); }
    { etr_vkn_pkt c = b; c.ib = (VkBuffer)(uintptr_t)0x51; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_IB); }
    { etr_vkn_pkt c = b; c.ibo += 1; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_FIRSTIDX); }
    { etr_vkn_pkt c = b; c.indirect = 1; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_INDIRECT); }
    { etr_vkn_mx y = bx; y.inst = 1; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &y, &vo), ETR_MRG_R_INST); }
    { etr_vkn_mx y = bx; y.mpipe = VK_NULL_HANDLE; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &y, &vo), ETR_MRG_R_NOPIPE); }
    { etr_vkn_mx y = bx; y.mp = NULL; CHECK_EQ(etr_vkn_merge_alone(&b, &y), ETR_MRG_R_NOPROG); }
    // [3.6б-2] the footprint: a block read at rows 0..3 fits up to 4 rows before the window's end (its 16-row range does not matter)
    g_mp.foot[0] = 4;
    { etr_vkn_pkt c = b; c.dyn[0] = a.dyn[0] + 16 * (4096 - 4); CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_OK); c.dyn[0] += 16; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &bx, &vo), ETR_MRG_R_WIN); }
    { etr_vkn_pkt c = b; etr_vkn_mx y = bx; y.rows[0] = 4096; c.dyn[0] = a.dyn[0] + 16 * 100; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &y, &vo), ETR_MRG_R_OK); }   // (a 64 KB range: the engine's)
    g_mp.foot[0] = ETR_MRG_FOOT_ANY;
    { etr_vkn_pkt c = b; etr_vkn_mx y = bx; y.rows[0] = 4096; c.dyn[0] = a.dyn[0] + 16; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &c, &y, &vo), ETR_MRG_R_WIN); }   // (any row: the range)
    {   // the finer reasons
        int sub = 0; etr_vkn_pkt c = b;
        c.dyn[0] = a.dyn[0] - 256; CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &c, &bx, &vo, &sub), ETR_MRG_R_WIN); CHECK_EQ(sub, ETR_MRG_S_BELOW);
        c.dyn[0] = a.dyn[0] + 8; CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &c, &bx, &vo, &sub), ETR_MRG_R_WIN); CHECK_EQ(sub, ETR_MRG_S_ALIGN);
        c.dyn[0] = a.dyn[0] + 16 * 5000; CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &c, &bx, &vo, &sub), ETR_MRG_R_WIN); CHECK_EQ(sub, ETR_MRG_S_ABOVE);
        c = b; etr_vkn_mx y = bx, ay = ax; y.win[0] = y.rows[0]; ay.win[0] = ay.rows[0];
        CHECK_EQ(etr_vkn_merge_pair2(&a, &ay, &c, &y, &vo, &sub), ETR_MRG_R_WIN); CHECK_EQ(sub, ETR_MRG_S_NOWIN);
        y = bx; y.wset = (VkDescriptorSet)(uintptr_t)0x32; y.sh[ETR_MRG_SC_UBO] = 7;
        CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &b, &y, &vo, &sub), ETR_MRG_R_SET); CHECK_EQ(sub, ETR_MRG_S_SET_UBO);
        y.sh[ETR_MRG_SC_TEX] = 9; CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &b, &y, &vo, &sub), ETR_MRG_R_SET); CHECK_EQ(sub, ETR_MRG_S_SET_TEX);
        c = b; c.dyn[2] += 256; CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &c, &bx, &vo, &sub), ETR_MRG_R_DYN); CHECK_EQ(sub, ETR_MRG_S_DYN_SSBO);
        CHECK_EQ(etr_vkn_merge_pair2(&a, &ax, &b, &bx, &vo, &sub), ETR_MRG_R_OK); CHECK_EQ(sub, 0);
    }
    // the record and command, decoded back; a corrupted word caught
    uint32_t rec[16], cmd[5];
    etr_vkn_merge_record(&a, &b, &bx, 5, 3, rec, cmd);
    CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 0);
    CHECK_EQ(cmd[0], 9); CHECK_EQ(cmd[1], 1); CHECK_EQ(cmd[2], (0x600 + 60) / 2); CHECK_EQ((int32_t)cmd[3], 5); CHECK_EQ(cmd[4], 3);
    CHECK_EQ(rec[8], 16u | 16u << 16); CHECK_EQ(rec[9], 0u | 32u << 16); CHECK_EQ(rec[10], 5);
    for (int w = 0; w < 11; w++) { uint32_t r2[16]; memcpy(r2, rec, sizeof r2); r2[w] ^= 0x100; CHECK(etr_vkn_merge_check(&a, &ax, &b, &bx, r2, cmd, 3) != 0); }
    for (int w = 0; w < 5; w++) { uint32_t c2[5]; memcpy(c2, cmd, sizeof c2); c2[w] ^= 2; CHECK(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, c2, 3) != 0); }
    // [3.6б-2] bindless textures and the condition in the record
    {
        etr_vkn_mprog m2 = g_mp; m2.ntex = 2; m2.tword[0] = 11; m2.tword[1] = 12; m2.cond_word = 13;
        etr_vkn_mx ax2 = ax, bx2 = bx; ax2.mp = bx2.mp = &m2; ax2.cset = bx2.cset = (VkDescriptorSet)(uintptr_t)0x61; ax2.cpl = bx2.cpl = (VkPipelineLayout)(uintptr_t)0x62;
        bx2.th[0] = 0x00100005u; bx2.th[1] = 0x00200007u; bx2.cw = 42u | 1u << 31;
        CHECK_EQ(etr_vkn_merge_pair(&a, &ax2, &b, &bx2, &vo), ETR_MRG_R_OK);
        etr_vkn_merge_record(&a, &b, &bx2, 5, 2, rec, cmd);
        CHECK_EQ(rec[11], 0x00100005u); CHECK_EQ(rec[12], 0x00200007u); CHECK_EQ(rec[13], 42u | 1u << 31); CHECK_EQ(etr_vkn_merge_check(&a, &ax2, &b, &bx2, rec, cmd, 2), 0);
        for (int w = 11; w < 14; w++) { uint32_t r2[16]; memcpy(r2, rec, sizeof r2); r2[w] ^= 4; CHECK(etr_vkn_merge_check(&a, &ax2, &b, &bx2, r2, cmd, 2) != 0); }
        etr_vkn_mx y = bx2; y.tbad = 1; CHECK_EQ(etr_vkn_merge_pair(&a, &ax2, &b, &y, &vo), ETR_MRG_R_TEXHEAP);
        y = bx2; y.cset = VK_NULL_HANDLE; CHECK_EQ(etr_vkn_merge_alone(&b, &y), ETR_MRG_R_SET);
        y = bx2; y.cset = (VkDescriptorSet)(uintptr_t)0x63; CHECK_EQ(etr_vkn_merge_pair(&a, &ax2, &b, &y, &vo), ETR_MRG_R_LAYOUT);
        y = bx; y.cw = 5; CHECK_EQ(etr_vkn_merge_alone(&b, &y), ETR_MRG_R_COND);   // (a condition, the program has no word for it)
        uint32_t r3[16], c3[5]; etr_vkn_merge_record(&a, &b, &bx, 5, 2, r3, c3); y = bx; y.cw = 5; CHECK(etr_vkn_merge_check(&a, &ax, &b, &y, r3, c3, 2) != 0);
    }
    // a writer: word 4 is the stamp
    { etr_vkn_pkt c = b; c.wpl = (VkPipelineLayout)(uintptr_t)0x21; etr_vkn_pkt a2 = a; a2.wpl = c.wpl; etr_vkn_mx y = bx; y.stamp = 0xabcd;
      etr_vkn_merge_record(&a2, &c, &y, 5, 1, rec, cmd); CHECK_EQ(rec[4], 0xabcd); CHECK_EQ(etr_vkn_merge_check(&a2, &ax, &c, &y, rec, cmd, 1), 0);
      rec[4]++; CHECK(etr_vkn_merge_check(&a2, &ax, &c, &y, rec, cmd, 1) != 0); }
}
static uint32_t g_seed = 12345;
static uint32_t rnd(void) { g_seed = g_seed * 1103515245u + 12345u; return g_seed >> 8; }
static void run_random(void) {   // runs by the rule over random draws; every member's record decodes back to what it binds
    int runs = 0, members = 0;
    for (int it = 0; it < 4000; it++) {
        etr_vkn_pkt a, b; etr_vkn_mx ax, bx; mk(&a, &ax); mk(&b, &bx);
        const int k = (int)(rnd() % 2000) - 1000;
        b.vbo[0] = a.vbo[0] + (uint64_t)((int64_t)k * 16); b.vbo[1] = a.vbo[1] + (uint64_t)((int64_t)k * 12);
        if (rnd() % 7 == 0) b.vbo[1] += 1 + rnd() % 11;
        b.dyn[0] = a.dyn[0] + 16 * (rnd() % 5000); b.dyn[1] = a.dyn[1] + (rnd() % 3 ? 0 : 16 * (rnd() % 100));
        if (rnd() % 9 == 0) b.dyn[2] += 64;
        b.ibo = 2 * (rnd() % 100000) + (rnd() % 13 == 0); b.count = 1 + rnd() % 3000; bx.rows[0] = (uint16_t)(1 + rnd() % 64);
        for (int q = 0; q < 32; q++) b.pc[q] = (uint8_t)rnd();
        int32_t vo; const int why = etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo);
        if (why) continue;
        runs++;
        for (uint32_t j = 0; j < 4; j++) {
            uint32_t rec[16], cmd[5]; etr_vkn_merge_record(&a, &b, &bx, vo, j, rec, cmd);
            CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, j), 0); members++;
        }
    }
    CHECK(runs > 300);
    printf("random: %d pairs mergeable, %d records checked\n", runs, members);
}

// ---- [5.15 30.11] hle_etr_vkn_rec1.c's rules: which draw keeps the bound window set (one changed field each), the =2 decode of a record
// made against an anchor (streams by the bound base, not the anchor's offsets), a random walk of anchors and draws
static void run_rec1(void) {
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx; mk(&a, &ax); mk(&b, &bx);
    CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_OK);
    b.pipe = (VkPipeline)(uintptr_t)0x12; bx.mpipe = (VkPipeline)(uintptr_t)0x13; b.vbo[0] += 7; b.ib = (VkBuffer)(uintptr_t)0x51; b.dv.lw = 3.0f;   // (bound per draw: no matter)
    CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_OK);
    mk(&b, &bx); b.pl = (VkPipelineLayout)(uintptr_t)0x21; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_PROG);
    mk(&b, &bx); b.si = 0; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_PROG);
    mk(&b, &bx); b.hs[0] = (VkDescriptorSet)(uintptr_t)0x60; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_PROG);
    { etr_vkn_mprog m2 = g_mp; mk(&b, &bx); bx.mp = &m2; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_PROG); }
    mk(&b, &bx); bx.wset = (VkDescriptorSet)(uintptr_t)0x32; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_SET);
    mk(&b, &bx); b.ndyn = 2; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_SET);
    mk(&b, &bx); b.dyn[2] += 256; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_DYN);   // (block 2: not a delta block)
    mk(&b, &bx); b.dyn[0] -= 16; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_BELOW);
    mk(&b, &bx); b.dyn[0] += 8; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_ALIGN);
    g_mp.foot[0] = 4;   // (the VS reads 4 rows of block 0)
    mk(&b, &bx); b.dyn[0] += 16 * (4096 - 4); CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_OK);
    mk(&b, &bx); b.dyn[0] += 16 * (4096 - 3); CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_ABOVE);
    mk(&b, &bx); bx.win[0] = 16; CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_ABOVE);
    // the record of draw b against anchor a, its streams bound at base[] with vertexOffset vo
    mk(&b, &bx); b.dyn[0] += 0x340; b.dyn[1] += 0x20; b.ibo = 0x900; b.count = 12; for (int q = 0; q < 32; q++) b.pc[q] = (uint8_t)(0x80 + q);
    const int32_t vo = 37; const uint64_t base[ETR_SORT_NVB] = {b.vbo[0] - 37 * 16, b.vbo[1] - 37 * 12};
    uint32_t rec[16], cmd[5]; etr_vkn_merge_record(&a, &b, &bx, vo, 5, rec, cmd);
    CHECK_EQ(cmd[0], 12); CHECK_EQ(cmd[2], 0x900 / 2); CHECK_EQ(cmd[3], 37); CHECK_EQ(cmd[4], 5); CHECK_EQ(rec[8] & 0xffff, 0x34); CHECK_EQ(rec[10], 37);
    CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 5, base), 0);
    CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 5, NULL), 0);
    CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 4, base), 4);
    { uint64_t b2[ETR_SORT_NVB]; memcpy(b2, base, sizeof b2); b2[1] += 12; CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 5, b2), 5); }
    for (int w = 0; w < 11; w++) { uint32_t r2[16]; memcpy(r2, rec, sizeof r2); r2[w] ^= 0x100; CHECK(etr_vkn_rec1_check(&a, &ax, &b, &bx, r2, cmd, 5, base) != 0); }
    for (int w = 0; w < 5; w++) { uint32_t c2[5]; memcpy(c2, cmd, sizeof c2); c2[w] ^= 2; CHECK(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, c2, 5, base) != 0); }
    { etr_vkn_pkt w = b; w.wpl = (VkPipelineLayout)(uintptr_t)0x22; etr_vkn_mx wx = bx; wx.stamp = 0x5151;   // a writer: word 4 = the stamp
      etr_vkn_merge_record(&a, &w, &wx, vo, 1, rec, cmd); CHECK_EQ(rec[4], 0x5151); CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &w, &wx, rec, cmd, 1, base), 0);
      rec[4]++; CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &w, &wx, rec, cmd, 1, base), 8); }
    // a random walk: an anchor, then draws; one the anchor keeps is recorded against it (and decodes back), else it is the new anchor
    int kept = 0, anchors = 0, recs = 0;
    mk(&a, &ax); g_mp.foot[0] = 8; g_mp.foot[1] = 2;
    for (int it = 0; it < 6000; it++) {
        mk(&b, &bx);
        b.dyn[0] = a.dyn[0] + (uint32_t)(rnd() % 7 == 0 ? -16 * (int)(rnd() % 4) : 16 * (int)(rnd() % 900));
        b.dyn[1] = a.dyn[1] + (rnd() % 5 ? 0 : 16 * (rnd() % 400)) + (rnd() % 31 == 0 ? 4 : 0);
        if (rnd() % 23 == 0) b.dyn[2] += 64;
        if (rnd() % 29 == 0) bx.wset = (VkDescriptorSet)(uintptr_t)0x33;
        b.ibo = 2 * (rnd() % 100000); b.count = 1 + rnd() % 3000; bx.rows[0] = (uint16_t)(1 + rnd() % 64);
        for (int q = 0; q < 32; q++) b.pc[q] = (uint8_t)rnd();
        const int32_t v = (int32_t)(rnd() % 5000); uint64_t bs[ETR_SORT_NVB] = {b.vbo[0] - (uint64_t)v * 16, b.vbo[1] - (uint64_t)v * 12};
        const int why = etr_vkn_rec1_keep(&a, &ax, &b, &bx);
        const etr_vkn_pkt *an = why ? &b : &a; const etr_vkn_mx *anx = why ? &bx : &ax;
        uint32_t r[16], c[5]; const uint32_t j = (uint32_t)(it % 64);
        etr_vkn_merge_record(an, &b, &bx, v, j, r, c);
        CHECK_EQ(etr_vkn_rec1_check(an, anx, &b, &bx, r, c, j, bs), 0); recs++;
        if (why) { a = b; ax = bx; anchors++; } else kept++;
    }
    CHECK(kept > 1000 && anchors > 300);
    printf("rec1: %d draws kept the bound window set, %d new anchors, %d records decoded back\n", kept, anchors, recs);
    g_mp.foot[0] = g_mp.foot[1] = ETR_MRG_FOOT_ANY;
}
// ---- [5.15б 30.11] the window base (etr_vkn_rec1_base): inside the pool, at or below the block, the block's own rows inside the window,
// aligned; keep2 names the dynamic offset; a random walk of BASED anchors (the anchor = the draw at its bases) decodes back
static void run_rec1_base(void) {
    const uint32_t W = 4096;   // (rows: 64 KB)
    CHECK_EQ(etr_vkn_rec1_base(0x20000, 0x10000, 0x110000, W, 4, 8192, 64), 0x20000 - 8192);    // the slack below the block
    CHECK_EQ(etr_vkn_rec1_base(0x10100, 0x10000, 0x110000, W, 4, 8192, 64), 0x10000);           // not below the pool's start
    CHECK_EQ(etr_vkn_rec1_base(0x108000, 0x10000, 0x110000, W, 4, 0, 64), 0x100000);            // the pool's end: the window below the block
    CHECK_EQ(etr_vkn_rec1_base(0x10fff0, 0x10000, 0x110000, W, 1, 0, 64), 0x100000);
    CHECK_EQ(etr_vkn_rec1_base(0x20000, 0x10000, 0x110000, W, W, 8192, 64), 0x20000);           // read at any row: the window at the block
    CHECK_EQ(etr_vkn_rec1_base(0x20000, 0x10000, 0x110000, W, 3584, 16384, 64), 0x20000 - 8192);   // its rows inside the window: 8 KB below at most
    CHECK_EQ(etr_vkn_rec1_base(0x20040, 0x10000, 0x110000, W, 4, 100, 256), 0x1ff00);           // aligned down
    CHECK_EQ(etr_vkn_rec1_base(0x10040, 0x10010, 0x110000, W, 4, 8192, 256), UINT32_MAX);      // no aligned offset between the pool's start and the block
    CHECK_EQ(etr_vkn_rec1_base(0x20000, 0x10000, 0x18000, W, 4, 0, 64), UINT32_MAX);            // the pool smaller than the window
    CHECK_EQ(etr_vkn_rec1_base(0x14000, 0x10000, 0x18000, 0x800, 4, 0, 64), 0x10000);           // a smaller window (the pool's span)
    for (int it = 0; it < 20000; it++) {   // the invariants
        const uint32_t po = 0x1000 * (rnd() % 64), span = 0x1000 * (16 + rnd() % 200), pr = po + span, win = (uint32_t)(256 + rnd() % 3841) / 16 * 16;
        if ((uint64_t)win * 16 > span) continue;
        const uint32_t need = 1 + rnd() % win, al = 16u << (rnd() % 5), dyn = (po + rnd() % span) & ~(al - 1), back = rnd() % 40000;
        if (dyn < po || (uint64_t)dyn + 16ull * need > pr) continue;
        const uint32_t b = etr_vkn_rec1_base(dyn, po, pr, win, need, back, al);
        if (b == UINT32_MAX) continue;
        CHECK(b >= po && b <= dyn && b % al == 0 && (uint64_t)b + 16ull * win <= pr && (uint64_t)dyn + 16ull * need <= (uint64_t)b + 16ull * win);
    }
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx; int q;
    mk(&a, &ax); mk(&b, &bx); b.dyn[0] -= 16; CHECK_EQ(etr_vkn_rec1_keep2(&a, &ax, &b, &bx, &q), ETR_R1_BELOW); CHECK_EQ(q, 0);
    mk(&b, &bx); b.dyn[2] += 64; CHECK_EQ(etr_vkn_rec1_keep2(&a, &ax, &b, &bx, &q), ETR_R1_DYN); CHECK_EQ(q, 2);
    mk(&b, &bx); CHECK_EQ(etr_vkn_rec1_keep2(&a, &ax, &b, &bx, &q), ETR_R1_OK); CHECK_EQ(q, -1);
    mk(&b, &bx); bx.wset = (VkDescriptorSet)(uintptr_t)0x33; CHECK_EQ(etr_vkn_rec1_keep2(&a, &ax, &b, &bx, &q), ETR_R1_SET); CHECK_EQ(q, -1);
    // the random walk with based anchors: block 0 windowed in a pool [0x100000, 0x200000), the window 64 KB, slack 8 KB
    int kept = 0, anchors = 0, below = 0;
    g_mp.foot[0] = 8; g_mp.foot[1] = 2;
    mk(&b, &bx); b.dyn[0] = 0x180000; a = b; ax = bx;
    a.dyn[0] = etr_vkn_rec1_base(b.dyn[0], 0x100000, 0x200000, W, 8, 8192, 64); CHECK(a.dyn[0] != UINT32_MAX);
    for (int it = 0; it < 6000; it++) {
        mk(&b, &bx);
        b.dyn[0] = (uint32_t)(0x100000 + 64 * (rnd() % 16384));
        if (rnd() % 3) b.dyn[0] = a.dyn[0] + 64 * (rnd() % 1200);
        if (b.dyn[0] + 16 * 8 > 0x200000) b.dyn[0] = 0x1fff00;
        bx.rows[0] = (uint16_t)(1 + rnd() % 64);
        const int32_t v = (int32_t)(rnd() % 5000); const uint64_t bs[ETR_SORT_NVB] = {b.vbo[0] - (uint64_t)v * 16, b.vbo[1] - (uint64_t)v * 12};
        const int why = etr_vkn_rec1_keep(&a, &ax, &b, &bx);
        if (why) {   // the new anchor at its base
            a = b; ax = bx; const uint32_t ba = etr_vkn_rec1_base(b.dyn[0], 0x100000, 0x200000, W, bx.rows[0] < 8 ? bx.rows[0] : 8, 8192, 64);
            CHECK(ba != UINT32_MAX); a.dyn[0] = ba; anchors++; below += ba < b.dyn[0];
            CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_OK);   // (the anchor keeps its own draw)
        } else kept++;
        uint32_t r[16], c[5]; const uint32_t j = (uint32_t)(it % 64);
        etr_vkn_merge_record(&a, &b, &bx, v, j, r, c);
        CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, r, c, j, bs), 0);
    }
    CHECK(kept > 1000 && anchors > 300 && below > 100);
    printf("rec1 base: %d draws kept the bound window set, %d based anchors (%d with the block above the base)\n", kept, anchors, below);
    g_mp.foot[0] = g_mp.foot[1] = ETR_MRG_FOOT_ANY;
}

// ---- runs through the stub emitters
static int count_kind(int ctx, int kind) { int n = 0; for (int i = 0; i < t_nj; i++) n += t_j[i].ctx == ctx && t_j[i].kind == kind; return n; }
static void runs_on(int ctx) {
    etr_vkn_pkt a; etr_vkn_mx ax; mk(&a, &ax);
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)(0x1000 + ctx);
    t_nj = 0;
    for (int k = 0; k < 10; k++) {   // 10 draws of one run, then one that cannot join, then 2 more
        etr_vkn_pkt b = a; b.vbo[0] += 16ull * k; b.vbo[1] += 12ull * k; b.dyn[0] += 256u * k; b.ibo += 6ull * k; b.count = 3 + k; b.pc[0] = (uint8_t)k;
        CHECK_EQ(etr_vkn_merge_take(ctx, cb, &b, &ax), 1);
    }
    CHECK_EQ(etr_vkn_merge_held(ctx), 10); CHECK_EQ(t_nj, 0);
    { etr_vkn_pkt b = a; b.pipe = (VkPipeline)(uintptr_t)0x99; CHECK_EQ(etr_vkn_merge_take(ctx, cb, &b, &ax), 1); }   // (another pipeline: a new run)
    CHECK_EQ(t_nj, 1); CHECK_EQ(t_j[0].kind, 1); CHECK_EQ(t_j[0].n, 10); CHECK_EQ(t_j[0].count, 3);
    for (uint32_t j = 0; j < 10; j++) {   // the records / commands the multi-draw got
        CHECK_EQ(t_cmd[5 * j], 3 + j); CHECK_EQ(t_cmd[5 * j + 2], (a.ibo + 6 * j) / 2); CHECK_EQ((int32_t)t_cmd[5 * j + 3], (int32_t)j); CHECK_EQ(t_cmd[5 * j + 4], j);
        CHECK_EQ(t_rec[16 * j] & 0xff, j); CHECK_EQ(t_rec[16 * j + 8] & 0xffff, 16 * j);
    }
    { etr_vkn_pkt b = a; b.indirect = 1; CHECK_EQ(etr_vkn_merge_take(ctx, cb, &b, &ax), 0); }   // not mergeable: the caller flushes
    etr_vkn_merge_flush(ctx);
    CHECK_EQ(t_nj, 2); CHECK_EQ(t_j[1].kind, 0);   // the run of one: a plain draw
    CHECK_EQ(count_kind(ctx, 1), 1);
}
static void *thr(void *u) { const int ctx = (int)(intptr_t)u; for (int r = 0; r < 50; r++) runs_on(ctx); return NULL; }
static void run_runs(void) {
    etr_vkn_merge_test_reset(1, 256);
    runs_on(5);
    CHECK_EQ(etr_vkn_merge_stat("runs"), 1); CHECK_EQ(etr_vkn_merge_stat("run_draws"), 10); CHECK_EQ(etr_vkn_merge_stat("single"), 1);
    CHECK_EQ(etr_vkn_merge_stat("why:6"), 1); CHECK_EQ(etr_vkn_merge_stat("why:3"), 1);   // pipeline, indirect
    // the longest run: 4
    etr_vkn_merge_test_reset(1, 4); t_nj = 0;
    etr_vkn_pkt a; etr_vkn_mx ax; mk(&a, &ax);
    for (int k = 0; k < 9; k++) { etr_vkn_pkt b = a; b.dyn[0] += 16u * k; CHECK_EQ(etr_vkn_merge_take(7, (VkCommandBuffer)(uintptr_t)7, &b, &ax), 1); }
    etr_vkn_merge_flush(7);
    CHECK_EQ(t_nj, 3); CHECK(t_j[0].n == 4 && t_j[1].n == 4 && t_j[2].kind == 0); CHECK_EQ(etr_vkn_merge_stat("why:18"), 2);
    // mode 2: checked, drawn one by one
    etr_vkn_merge_test_reset(2, 256); t_nj = 0;
    for (int k = 0; k < 5; k++) { etr_vkn_pkt b = a; b.vbo[0] += 16ull * k; b.vbo[1] += 12ull * k; b.pc[1] = (uint8_t)k; CHECK_EQ(etr_vkn_merge_take(7, (VkCommandBuffer)(uintptr_t)7, &b, &ax), 1); }
    etr_vkn_merge_flush(7);
    CHECK_EQ(t_nj, 5); CHECK_EQ(count_kind(7, 1), 0); CHECK_EQ(etr_vkn_merge_stat("checks"), 1); CHECK_EQ(etr_vkn_merge_stat("check_bad"), 0);
    // off: nothing taken
    etr_vkn_merge_test_reset(0, 256); CHECK_EQ(etr_vkn_merge_take(7, (VkCommandBuffer)(uintptr_t)7, &a, &ax), 0);
    // two contexts on two threads
    etr_vkn_merge_test_reset(1, 256);
    pthread_t t1, t2; pthread_create(&t1, NULL, thr, (void *)(intptr_t)3); pthread_create(&t2, NULL, thr, (void *)(intptr_t)9);
    pthread_join(t1, NULL); pthread_join(t2, NULL);
    CHECK_EQ(etr_vkn_merge_stat("runs"), 100); CHECK_EQ(etr_vkn_merge_stat("run_draws"), 1000);
    etr_vkn_merge_census();
}

// [2.2 27.11] runs under "в" conditions with the visibility counter: the commands in its records, the entries named, the record's condition
// word 0 (mode 1) / kept (2 verify); not armed: the ring and the word as before; a program without a condition word joins only with the
// counter (x.fold), a run of one of it is drawn from a record (or plainly when there is none)
static void run_fold(void) {
    memset(&g_mp, 0, sizeof g_mp); g_mp.ok = 1; g_mp.nvec = 4; g_mp.nf = 1; for (int k = 0; k < ETR_SORT_NDYN; k++) { g_mp.dword[k] = -1; g_mp.foot[k] = ETR_MRG_FOOT_ANY; }
    g_mp.dword[0] = 8; g_mp.dword[1] = 9; g_mp.vid_word = 10; g_mp.cond_word = 11; for (int k = 0; k < ETR_MRG_TEXN; k++) g_mp.tword[k] = -1;
    const VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)7;
    for (int c = 0; c < 3; c++) {   // c 0: mode 1 armed; 1: mode 2 armed; 2: mode 1 not armed
        etr_vkn_merge_test_reset(1, 256); t_nj = 0; t_fn = 0; memset(t_fe, 0, sizeof t_fe);
        t_fmode = c == 1 ? 2 : 1; t_farmed = c != 2;
        etr_vkn_pkt a; etr_vkn_mx ax; mk(&a, &ax); ax.cset = (VkDescriptorSet)(uintptr_t)0x60;
        for (int k = 0; k < 4; k++) {
            etr_vkn_pkt b = a; etr_vkn_mx bx = ax; b.vbo[0] += 16ull * k; b.vbo[1] += 12ull * k; b.count = 3 + k;
            bx.cw = k == 2 ? 0 : (uint32_t)(10 + k) | (k == 3 ? 1u << 31 : 0); bx.fold = (uint8_t)(c == 0);
            CHECK_EQ(etr_vkn_merge_take(7, cb, &b, &bx), 1);
        }
        etr_vkn_merge_flush(7);
        CHECK_EQ(t_nj, 1); CHECK_EQ(t_j[0].kind, 1); CHECK_EQ(t_j[0].n, 4);
        CHECK_EQ(t_fn, c == 2 ? 0u : 4u);
        for (uint32_t j = 0; j < 4; j++) {
            const uint32_t cw = j == 2 ? 0 : (10 + j) | (j == 3 ? 1u << 31 : 0);
            CHECK_EQ(t_cmd[5 * j], 3 + j); CHECK_EQ(t_cmd[5 * j + 1], 1); CHECK_EQ(t_cmd[5 * j + 4], j);
            if (c != 2) { CHECK(t_cmd == t_fc); CHECK_EQ(t_fe[j][0], cw); CHECK_EQ(t_fe[j][2], cw != 0); }
            CHECK_EQ(t_rec[16 * j + 11], c == 0 ? 0 : cw);   // mode 1: the merged VS no longer reads pred; verify / not armed: it does
        }
    }
    // a program without a condition word: only with the counter
    g_mp.cond_word = -1;
    etr_vkn_merge_test_reset(1, 256); t_nj = 0; t_fn = 0; t_fmode = 1; t_farmed = 1; t_frec_draws = 0;
    etr_vkn_pkt a; etr_vkn_mx ax; mk(&a, &ax); ax.cw = 5;
    CHECK_EQ(etr_vkn_merge_alone(&a, &ax), ETR_MRG_R_COND);
    ax.fold = 1; CHECK_EQ(etr_vkn_merge_alone(&a, &ax), ETR_MRG_R_OK);
    for (int k = 0; k < 3; k++) { etr_vkn_pkt b = a; b.vbo[0] += 16ull * k; b.vbo[1] += 12ull * k; CHECK_EQ(etr_vkn_merge_take(7, cb, &b, &ax), 1); }
    etr_vkn_merge_flush(7);
    CHECK_EQ(t_nj, 1); CHECK_EQ(t_j[0].n, 3); CHECK_EQ(t_fn, 3); CHECK(t_cmd == t_fc); CHECK_EQ(t_fe[0][0], 5); CHECK_EQ(t_fe[2][0], 5);
    CHECK_EQ(etr_vkn_merge_take(7, cb, &a, &ax), 1); etr_vkn_merge_flush(7);   // a run of one: from a record
    CHECK_EQ(t_nj, 2); CHECK_EQ(t_j[1].kind, 2); CHECK_EQ(t_frec_draws, 1); CHECK_EQ(t_fn, 4); CHECK_EQ(t_fc[5 * 3], a.count); CHECK_EQ(t_fc[5 * 3 + 1], 1); CHECK_EQ(t_fe[3][0], 5);
    t_farmed = 0; CHECK_EQ(etr_vkn_merge_take(7, cb, &a, &ax), 1); etr_vkn_merge_flush(7);   // no record: drawn plainly (never hidden by mistake)
    CHECK_EQ(t_nj, 3); CHECK_EQ(t_j[2].kind, 0); CHECK_EQ(t_frec_draws, 1);
    t_fmode = 0; t_farmed = 0;
}

static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3; }
static void run_bench(void) {   // the merge's own CPU a draw (take + the run's record / command at its flush), runs of 32 (the host's ns, not the phone's)
    etr_vkn_merge_test_reset(1, 256);
    etr_vkn_pkt a; etr_vkn_mx ax; mk(&a, &ax);
    enum { R = 20000, L = 32 };
    const double t0 = now_us();
    for (int r = 0; r < R; r++) {
        t_nj = 0;
        for (int k = 0; k < L; k++) { etr_vkn_pkt b = a; b.vbo[0] += 16ull * k; b.vbo[1] += 12ull * k; b.dyn[0] += 256u * k; b.ibo += 6ull * k; etr_vkn_merge_take(4, (VkCommandBuffer)(uintptr_t)4, &b, &ax); }
        etr_vkn_merge_flush(4);
    }
    const double us = (now_us() - t0) / ((double)R * L);
    CHECK_EQ(etr_vkn_merge_stat("runs"), R);
    printf("bench: merge bookkeeping %.3f us a draw (runs of %d; packet copy, rule, record, command)\n", us, L);
}
// [5.15c 30.11] the delta blocks through their device addresses (etr_vkn_mplan_in.bda): two words a block (FS 8 9 / 10 11, VS after the
// vertexOffset and the condition), the record carries the address + the range, the check decodes it; a block keeps no window (pair, keep2:
// any offset, any buffer); a block without an address: alone (NOADDR)
static void run_bda(void) {
    etr_mrg_scan_t vs = {.ok = 1, .out_end = 5, .builtins = ETR_MRG_B_VERTEX}, fs = {.ok = 1, .in_end = 7};
    const etr_vkn_mdyn d[5] = {{2, 0, 0, 1}, {2, 4, 4, 1}, {2, 6, 0, 0}, {2, 10, 4, 1}, {2, 48, 0, 1}};
    etr_vkn_mprog mp; etr_mrg_plan pv, pf;
    const etr_vkn_mplan_in in = {NULL, 0, 1, 3, 0, 1, 1, 1, 1, 0, 0};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x0003, &vs, &fs, 32, &in, &mp, &pv, &pf), ETR_MRG_P_OK);
    CHECK_EQ(mp.bda, 1); CHECK(pv.bda && pf.bda);
    CHECK_EQ(mp.dword[1], 8); CHECK_EQ(mp.dword[3], 10); CHECK_EQ(mp.vid_word, 12); CHECK_EQ(mp.cond_word, 13); CHECK_EQ(mp.dword[0], 14); CHECK_EQ(mp.dword[4], 16);
    CHECK_EQ(mp.nvec, 5); CHECK_EQ(mp.nf, 2); CHECK(pf.blk[1].vec == 2 && pf.blk[1].comp == 2); CHECK(pv.blk[1].vec == 4 && pv.blk[1].comp == 0);
    // records: the address words decoded back; another buffer / offset keeps the anchor (pair OK, keep2 OK)
    memset(&g_mp, 0, sizeof g_mp); g_mp = mp; g_mp.ok = 1; g_mp.vid_word = -1; g_mp.cond_word = -1;
    for (int k = 0; k < ETR_SORT_NDYN; k++) g_mp.dword[k] = -1;
    g_mp.dword[0] = 8; g_mp.dword[1] = 10;   // (mk's dynamic offsets 0 / 1: delta blocks, 2: equal)
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx; mk(&a, &ax); mk(&b, &bx);
    ax.addr[0] = 0x1234500001000ull; ax.addr[1] = 0x1234500008000ull;
    b.dyn[0] = 0x300000; b.dyn[1] = 0x40; bx.addr[0] = 0x0ab0000300000ull; bx.addr[1] = 0x777000000040ull; b.vbo[0] += 16; b.vbo[1] += 12;
    int32_t vo = 0;
    CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_OK); CHECK_EQ(vo, 1);
    CHECK_EQ(etr_vkn_rec1_keep(&a, &ax, &b, &bx), ETR_R1_OK);
    uint32_t rec[4 * ETR_MRG_VECS], cmd[5];
    etr_vkn_merge_record(&a, &b, &bx, vo, 3, rec, cmd);
    CHECK_EQ(rec[8], 0x00300000u); CHECK_EQ(rec[9], 0xab00u | 16u << 16); CHECK_EQ(rec[10], 0x00000040u); CHECK_EQ(rec[11], 0x7770u | 32u << 16);
    CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 0);
    CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 3, NULL), 0);
    rec[11] ^= 1; CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 9); CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 3, NULL), 9);
    b.dyn[2] = 0x800; CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_DYN); b.dyn[2] = a.dyn[2];   // (a block that is not a delta: still equal)
    bx.addr[1] = 0; CHECK_EQ(etr_vkn_merge_alone(&b, &bx), ETR_MRG_R_NOADDR);
}
// [5.15д 2.12] vertex pulling (hle_etr_vkn_vtx.h): the plan (no vertexOffset word, the stream slots after the VS words, the VS inputs'
// locations free, up to 12 record vectors), two draws whose streams sit in other buffers / at other bases (pair OK, vertexOffset 0 - the
// path before refused them: "vertex buffers" / "stream offsets"), the slot words decoded back, a wrong word caught, a draw that cannot pull alone
static void run_pull(void) {
    etr_mrg_scan_t vs = {.ok = 1, .out_end = 5, .builtins = ETR_MRG_B_VERTEX, .in_locs = 0x000f}, fs = {.ok = 1, .in_end = 7};
    const etr_vkn_mdyn d[5] = {{2, 0, 0, 1}, {2, 4, 4, 1}, {2, 6, 0, 0}, {2, 10, 4, 1}, {2, 48, 0, 1}};
    etr_vkn_mprog mp; etr_mrg_plan pv, pf;
    const etr_vkn_mplan_in in = {NULL, 0, 1, 3, 0, 1, 1, 1, 1, 1, 3};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x000f, &vs, &fs, 32, &in, &mp, &pv, &pf), ETR_MRG_P_OK);
    CHECK_EQ(mp.pull, 1); CHECK_EQ(mp.pull_n, 3); CHECK_EQ(mp.vlocs, 0x000f);
    CHECK_EQ(mp.vid_word, -1); CHECK_EQ(mp.cond_word, 12); CHECK_EQ(mp.dword[0], 13); CHECK_EQ(mp.dword[4], 15); CHECK_EQ(mp.pull_word, 17);   // (FS deltas 8..11)
    CHECK_EQ(mp.nvec, 6); for (int v = 0; v < 6; v++) CHECK_EQ(mp.loc[v], v);   // (the inputs' locations 0..3 free: Private in the pulled VS)
    CHECK(pv.pull && !pv.vid && pv.pull_n == 3 && pv.pull_vec == 4 && pv.pull_comp == 1 && pv.pull_spec == ETR_MRG_PULL_SPEC && !pf.pull);
    // 16 VS textures: 34 words without pulling (9 vectors > 8: refused as before), 38 with 4 slots (10 vectors <= 12: planned)
    etr_vkn_mtex t16[16]; for (int k = 0; k < 16; k++) t16[k] = (etr_vkn_mtex){2, 30u + (uint32_t)k, 0, (uint8_t)k};
    const etr_vkn_mplan_in in16 = {t16, 16, 1, 3, 0, 1, 1, 1, 1, 0, 0}, in16p = {t16, 16, 1, 3, 0, 1, 1, 1, 1, 1, 4};
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x000f, &vs, &fs, 32, &in16, &mp, &pv, &pf), ETR_MRG_P_WORDS);
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x000f, &vs, &fs, 32, &in16p, &mp, &pv, &pf), ETR_MRG_P_OK); CHECK_EQ(mp.nvec, 10); CHECK_EQ(mp.pull_word, 33);
    CHECK_EQ(etr_vkn_merge_plan_prog2(d, 5, 0x000f, &vs, &fs, 32, &in, &mp, &pv, &pf), ETR_MRG_P_OK);
    memset(&g_mp, 0, sizeof g_mp); g_mp = mp; g_mp.ok = 1;
    etr_vkn_pkt a, b; etr_vkn_mx ax, bx; mk(&a, &ax); mk(&b, &bx);
    for (etr_vkn_pkt *p = &a; p; p = p == &a ? &b : NULL) { p->nvb = 3; p->vb[2] = (VkBuffer)(uintptr_t)0x42; p->vbo[2] = 0x30; }
    ax.addr[0] = 0x1234500001000ull; ax.addr[1] = 0x1234500008000ull; bx.addr[0] = 0x0ab0000300000ull; bx.addr[1] = 0x777000000040ull;
    b.dyn[0] = 0x300000; b.dyn[1] = 0x40;
    b.vb[0] = (VkBuffer)(uintptr_t)0x41; b.vbo[0] = 0x777; b.vbo[1] = 0x20000 + 6 * 12 + 2; b.vbo[2] = 0x2a;   // (another buffer; another base, not a whole stride)
    const uint64_t dev[3] = {0x00006ffffffff000ull, 0x0000700040000000ull, 0x00006fffc0000000ull};   // (slot 1: a carry past 32 bits; slot 2 below slot 0)
    for (etr_vkn_mx *x = &ax; x; x = x == &ax ? &bx : NULL) {
        const etr_vkn_pkt *p = x == &ax ? &a : &b; x->vn = 3; x->cset = (VkDescriptorSet)(uintptr_t)0x77;   // (the condition's set)
        for (int k = 0; k < 3; k++) { x->vstr[k] = (uint8_t)k; x->vdev[k] = dev[k]; x->vaddr[k] = dev[k] + p->vbo[k]; }
    }
    int32_t vo = -1;
    CHECK_EQ(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo), ETR_MRG_R_OK); CHECK_EQ(vo, 0);
    g_mp.pull = 0; CHECK(etr_vkn_merge_pair(&a, &ax, &b, &bx, &vo) == ETR_MRG_R_VB); g_mp.pull = 1;   // (the streams bound: another buffer ends it)
    uint32_t rec[4 * ETR_MRG_VECS], cmd[5]; memset(rec, 0, sizeof rec);
    etr_vkn_merge_record(&a, &b, &bx, vo, 3, rec, cmd);
    CHECK_EQ(cmd[3], 0);
    for (uint32_t k = 0; k < 3; k++) CHECK(etr_vkn_vtx_slot_addr(rec + 17, 3, k) == bx.vaddr[k]);
    CHECK_EQ(rec[17], (uint32_t)bx.vaddr[0]); CHECK_EQ(rec[18], (uint32_t)(bx.vaddr[0] >> 32));
    CHECK_EQ(etr_vkn_merge_check_pull(&b, &bx, rec), 0);
    CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 0);
    CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 3, NULL), 0);
    rec[20] ^= 4; CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 5); CHECK_EQ(etr_vkn_rec1_check(&a, &ax, &b, &bx, rec, cmd, 3, NULL), 5); rec[20] ^= 4;
    cmd[3] = 1; CHECK_EQ(etr_vkn_merge_check(&a, &ax, &b, &bx, rec, cmd, 3), 5); cmd[3] = 0;
    bx.vbad = ETR_VTX_D_NOADDR; CHECK_EQ(etr_vkn_merge_alone(&b, &bx), ETR_MRG_R_VTX); bx.vbad = 0;
    CHECK_EQ(etr_vkn_merge_alone(&b, &bx), ETR_MRG_R_OK);
}
int main(void) {
    run_plan();
    run_bda();   // [5.15c 30.11]
    run_pull();   // [5.15д 2.12]
    run_pair();
    run_random();
    run_rec1();   // [5.15 30.11]
    run_rec1_base();   // [5.15б 30.11]
    run_runs();
    run_fold();   // [2.2 27.11]
    run_bench();
    printf("etr_vkn_merge_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
