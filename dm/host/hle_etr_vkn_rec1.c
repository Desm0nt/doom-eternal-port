// [ETERNAL route B 5.15 30.11] The draw's record as data in our own loops - the rules and the switch in hle_etr_vkn_rec1.h. This file: the
// switch, the pure rules (which draw keeps the bound window set, the =2 decode), the counters and the census. The recording itself is in
// hle_etr_vkn_draw.c (rec1_draw: it owns the bound-state caches).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_rec1.h"
#pragma weak etr_ctx_name
#pragma weak etr_vkn_merge_dev_ok
#pragma weak etr_vkn_merge_rwhy
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
uint64_t etr_vkn_draw_stat(const char *name) __attribute__((weak));   // hle_etr_vkn_draw.c: every draw's program-set binds (the census)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, OLD_N = ETR_R1_O_ALONE + ETR_MRG_R_N, BAD_N = 16 };

static int g_inst, g_req = 1, g_mode;   // g_req: DM_VK_NATIVE_REC1 asked; g_mode: in effect
int etr_vkn_rec1_mode(void) { return g_mode; }

// ---------------------------------------------------------------- the counters (one writer a context: a store of load + v)
typedef struct { _Atomic uint64_t s[ETR_R1_S_N], old[OLD_N], bind[ETR_R1_N], bad[BAD_N]; } __attribute__((aligned(64))) r1stat;
static r1stat g_c[CTX_N];
static inline void cinc(_Atomic uint64_t *p, uint64_t v) { atomic_store_explicit(p, atomic_load_explicit(p, RLX) + v, RLX); }
void etr_vkn_rec1_note(int ctx, int k, uint64_t n) { if (ctx >= 0 && ctx < CTX_N && k >= 0 && k < ETR_R1_S_N) cinc(&g_c[ctx].s[k], n); }
void etr_vkn_rec1_note_old(int ctx, int why) { if (ctx >= 0 && ctx < CTX_N && why >= 0 && why < OLD_N) { cinc(&g_c[ctx].old[why], 1); cinc(&g_c[ctx].s[ETR_R1_S_OLD], 1); } }
void etr_vkn_rec1_note_bind(int ctx, int why) { if (ctx >= 0 && ctx < CTX_N && why >= 0 && why < ETR_R1_N) cinc(&g_c[ctx].bind[why], 1); }
void etr_vkn_rec1_note_bad(int ctx, int f) { if (ctx >= 0 && ctx < CTX_N) cinc(&g_c[ctx].bad[f > 0 && f < BAD_N ? f : 0], 1); }
static uint64_t tot_s(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_c[c].s[k], RLX); return v; }
static uint64_t tot_old(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_c[c].old[k], RLX); return v; }
static uint64_t tot_bind(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_c[c].bind[k], RLX); return v; }
static uint64_t tot_bad(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_c[c].bad[k], RLX); return v; }
static const char *const k_sname[ETR_R1_S_N] = {"draws", "fold", "binds", "chunks", "checks", "bad", "old", "shbinds", "t_r1n", "t_r1ns", "t_oldn", "t_oldns"};
uint64_t etr_vkn_rec1_stat(const char *n) {
    for (int k = 0; k < ETR_R1_S_N; k++) if (!strcmp(n, k_sname[k])) return tot_s(k);
    if (!strncmp(n, "old:", 4)) { const int w = atoi(n + 4); return w >= 0 && w < OLD_N ? tot_old(w) : 0; }
    if (!strncmp(n, "bind:", 5)) { const int w = atoi(n + 5); return w >= 0 && w < ETR_R1_N ? tot_bind(w) : 0; }
    if (!strncmp(n, "badf:", 5)) { const int w = atoi(n + 5); return w >= 0 && w < BAD_N ? tot_bad(w) : 0; }
    return 0;
}

// ---------------------------------------------------------------- [5.16 30.11] the series (DM_VK_NATIVE_RUNS)
static int g_rn_req = 1, g_rn_mode;
int etr_vkn_runs_mode(void) { return g_mode == 1 ? g_rn_mode : 0; }
typedef struct { _Atomic uint64_t s[ETR_RN_S_N], end[ETR_RN_W_N]; } __attribute__((aligned(64))) rnstat;
static rnstat g_rn[CTX_N];
void etr_vkn_runs_note(int ctx, int k, uint64_t n) {
    if (ctx < 0 || ctx >= CTX_N || k < 0 || k >= ETR_RN_S_N) return;
    if (k == ETR_RN_S_LONGEST) { if (n > atomic_load_explicit(&g_rn[ctx].s[k], RLX)) atomic_store_explicit(&g_rn[ctx].s[k], n, RLX); return; }
    cinc(&g_rn[ctx].s[k], n);
}
void etr_vkn_runs_note_end(int ctx, int why) { if (ctx >= 0 && ctx < CTX_N && why >= 0 && why < ETR_RN_W_N) cinc(&g_rn[ctx].end[why], 1); }
static uint64_t rn_tot(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) { const uint64_t x = atomic_load_explicit(&g_rn[c].s[k], RLX); if (k == ETR_RN_S_LONGEST) { if (x > v) v = x; } else v += x; } return v; }
static uint64_t rn_tend(int k) { uint64_t v = 0; for (int c = 0; c < CTX_N; c++) v += atomic_load_explicit(&g_rn[c].end[k], RLX); return v; }
static const char *const k_rnname[ETR_RN_S_N] = {"draws", "cmds", "series", "sdraws", "fold", "lost", "joins", "bad", "longest"};
uint64_t etr_vkn_runs_stat(const char *n) {
    for (int k = 0; k < ETR_RN_S_N; k++) if (!strcmp(n, k_rnname[k])) return rn_tot(k);
    if (!strncmp(n, "end:", 4)) { const int w = atoi(n + 4); return w >= 0 && w < ETR_RN_W_N ? rn_tend(w) : 0; }
    return 0;
}
static uint64_t lrn[ETR_RN_S_N], lrne[ETR_RN_W_N], lrnf;   // (the census: the last totals)
void etr_vkn_runs_test_set(int mode) { memset(g_rn, 0, sizeof g_rn); memset(lrn, 0, sizeof lrn); memset(lrne, 0, sizeof lrne); g_rn_req = mode; g_rn_mode = mode; }

// ---------------------------------------------------------------- the rules (pure)
static uint64_t isz(uint32_t itype) { return itype == VK_INDEX_TYPE_UINT32 ? 4 : 2; }
static uint32_t need_rows(const etr_vkn_mprog *mp, uint32_t q, uint32_t rows) { const uint32_t f = mp->foot[q]; return f < rows ? f : rows; }   // (as the merge's)
int etr_vkn_rec1_keep(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx) {
    const etr_vkn_mprog *mp = bx->mp;
    if (!mp || ax->mp != mp || a->pl != b->pl || a->si != b->si || a->hs[0] != b->hs[0] || a->hs[1] != b->hs[1]) return ETR_R1_PROG;
    if (ax->wset != bx->wset || a->ndyn != b->ndyn || b->ndyn > ETR_SORT_NDYN) return ETR_R1_SET;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) return ETR_R1_DYN; continue; }
        const int64_t dd = (int64_t)b->dyn[q] - (int64_t)a->dyn[q];
        if (dd < 0) return ETR_R1_BELOW;
        if (dd % 16) return ETR_R1_ALIGN;
        if (bx->win[q] != ax->win[q] || dd / 16 > 0xffff || dd / 16 + need_rows(mp, q, bx->rows[q]) > ax->win[q]) return ETR_R1_ABOVE;
    }
    return ETR_R1_OK;
}
int etr_vkn_rec1_check(const etr_vkn_pkt *a, const etr_vkn_mx *ax, const etr_vkn_pkt *b, const etr_vkn_mx *bx, const uint32_t *rec, const uint32_t cmd[5], uint32_t j,
                       const uint64_t *vbase) {
    const etr_vkn_mprog *mp = bx->mp;
    if (cmd[0] != b->count) return 1;
    if (cmd[1] != 1) return 2;
    if ((uint64_t)cmd[2] * isz(b->itype) != b->ibo) return 3;
    if (cmd[4] != j) return 4;
    const int32_t vo = (int32_t)cmd[3];
    if (vbase) for (uint32_t s = 0; s < ETR_SORT_NVB; s++) if ((bx->used >> s & 1) && bx->stride[s] && s < b->nvb && (int64_t)vbase[s] + (int64_t)vo * bx->stride[s] != (int64_t)b->vbo[s]) return 5;
    if (b->has_pc && memcmp(rec, b->pc, 16)) return 6;
    if (b->has_pc && !b->wpl && memcmp(rec + 4, b->pc + 16, 16)) return 7;
    if (b->wpl && rec[4] != bx->stamp) return 8;
    for (uint32_t q = 0; q < b->ndyn; q++) {
        if (mp->dword[q] < 0) { if (a->dyn[q] != b->dyn[q]) return 10; continue; }
        const uint32_t dw = rec[mp->dword[q]], dr = dw & 0xffff, nr = dw >> 16;
        if ((uint64_t)a->dyn[q] + 16ull * dr != b->dyn[q] || nr != bx->rows[q] || dr + need_rows(mp, q, nr) > ax->win[q]) return 9;
    }
    if (mp->vid_word >= 0 && (int32_t)rec[mp->vid_word] != vo) return 11;
    if (mp->cond_word >= 0 ? rec[mp->cond_word] != bx->cw && !(bx->fold && rec[mp->cond_word] == 0) : bx->cw != 0 && !bx->fold) return 12;
    for (uint32_t t = 0; t < mp->ntex && t < ETR_MRG_TEXN; t++) if (!(mp->tunused >> t & 1) && (rec[mp->tword[t]] != bx->th[t] || bx->tbad)) return 13;
    return 0;
}

// ---------------------------------------------------------------- install / census
void etr_vkn_rec1_install(void) {
    if (g_inst || etr_vkn_mode() != VKN_NATIVE) return;
    const char *e = getenv("DM_VK_NATIVE_REC1");
    g_req = e && *e ? (int)strtol(e, NULL, 0) : 1;
    if (g_req < 0 || g_req > 2) { LOG(RED "[vkn] DM_VK_NATIVE_REC1=%s: not 0 / 1 / 2: running 1", e); g_req = 1; }
    g_mode = g_req;   // (the device's multi-draw: asked at each draw - hle_etr_vkn_draw.c rec1_on - the device may not be there yet)
    g_inst = 1;
    static const char *const k_m[3] = {"off (the old path: the program set bound with every draw's offsets, as before 5.15)",
                                       "own-loop draws through the merged pipeline: their record in the ring, the window set bound once a program / 64 KB window",
                                       "verify (records made against a shadow binding and decoded back, the old path draws)"};
    LOG("[vkn] rec1 [5.15]: DM_VK_NATIVE_REC1=%d = %s (needs multiDrawIndirect + drawIndirectFirstInstance: the census says); census every 10 s", g_mode, k_m[g_mode]);
    const char *er = getenv("DM_VK_NATIVE_RUNS");   // [5.16 30.11]
    g_rn_req = er && *er ? (int)strtol(er, NULL, 0) : 1;
    if (g_rn_req < 0 || g_rn_req > 2) { LOG(RED "[vkn] DM_VK_NATIVE_RUNS=%s: not 0 / 1 / 2: running 1", er); g_rn_req = 1; }
    g_rn_mode = g_rn_req;
    static const char *const k_rm[3] = {"off (every record draw its own command, as 5.15)",
                                        "series: the commands of neighbouring record draws that bind nothing in between drawn as one vkCmdDrawIndexedIndirect(n)",
                                        "verify (single commands decoded from their series places; a draw =1 would join must bind nothing - MISMATCHES)"};
    LOG("[vkn] runs [5.16]: DM_VK_NATIVE_RUNS=%d = %s%s; census every 10 s", g_rn_mode, k_rm[g_rn_mode], g_mode == 1 ? "" : " - inactive: needs DM_VK_NATIVE_REC1=1");
}
static const char *const k_bind[ETR_R1_N] = {"-", "program / layout", "window set (the set's other descriptors)", "another dynamic offset", "a delta below the anchor's",
                                             "past the window", "not a 16-byte step", "first in the recording / chunk", "bound over (an old-path draw / a run)"};
static const char *const k_old[ETR_R1_O_N] = {"indirect", "geometry stage back", "program not merged", "other visibility work", "light / fog 4.4", "CEIL diagnostics",
                                              "MERGE runs", "no pipeline", "ring full", "counter record full"};   // ("other visibility work": none since the query draws go too)
static uint64_t ls[ETR_R1_S_N], lo[OLD_N], lb[ETR_R1_N], lbad[BAD_N], pf, lsb, ldr;   // (the census: the last totals)
void etr_vkn_rec1_census(void) {   // (at =0 too: the timed CPU of the old path - the A/B of the run table)
    if (!g_inst) return;
    uint64_t d[ETR_R1_S_N], o[OLD_N], b[ETR_R1_N], bd[BAD_N], sum = 0;
    for (int k = 0; k < ETR_R1_S_N; k++) { const uint64_t v = tot_s(k); d[k] = v - ls[k]; ls[k] = v; sum += d[k]; }
    for (int k = 0; k < OLD_N; k++) { const uint64_t v = tot_old(k); o[k] = v - lo[k]; lo[k] = v; }
    for (int k = 0; k < ETR_R1_N; k++) { const uint64_t v = tot_bind(k); b[k] = v - lb[k]; lb[k] = v; }
    for (int k = 0; k < BAD_N; k++) { const uint64_t v = tot_bad(k); bd[k] = v - lbad[k]; lbad[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const uint64_t sb = etr_vkn_draw_stat ? etr_vkn_draw_stat("set_bind") : 0, dr = etr_vkn_draw_stat ? etr_vkn_draw_stat("draws") : 0;   // (all passes, all draws)
    const uint64_t dsb = sb - lsb, ddr = dr - ldr; lsb = sb; ldr = dr;
    if (!sum) return;
    const double fr = df ? (double)df : 1.0;
    char ow[900]; int oa = 0; ow[0] = '-'; ow[1] = 0;
    for (int k = 0; k < OLD_N && oa < (int)sizeof ow - 90; k++) {
        if (!o[k]) continue;
        const char *nm = k < ETR_R1_O_N ? k_old[k] : k >= ETR_R1_O_ALONE && etr_vkn_merge_rwhy ? etr_vkn_merge_rwhy(k - ETR_R1_O_ALONE) : NULL;
        if (nm) oa += snprintf(ow + oa, sizeof ow - (size_t)oa, "%s%s %.1f", oa ? ", " : "", nm, (double)o[k] / fr);
    }
    char bw[700]; int ba = 0; bw[0] = '-'; bw[1] = 0;
    for (int k = 1; k < ETR_R1_N && ba < (int)sizeof bw - 90; k++) if (b[k]) ba += snprintf(bw + ba, sizeof bw - (size_t)ba, "%s%s %.1f", ba ? ", " : "", k_bind[k], (double)b[k] / fr);
    char fw[300]; int fa = 0; fw[0] = '-'; fw[1] = 0;
    for (int k = 0; k < BAD_N && fa < (int)sizeof fw - 30; k++) if (bd[k]) fa += snprintf(fw + fa, sizeof fw - (size_t)fa, "%sfield %d: %llu", fa ? ", " : "", k, (unsigned long long)bd[k]);
    const uint64_t own = d[ETR_R1_S_DRAWS] + d[ETR_R1_S_OLD], binds = g_mode == 2 ? d[ETR_R1_S_SHBINDS] : d[ETR_R1_S_BINDS];
    const double r1us = d[ETR_R1_S_T_R1N] ? (double)d[ETR_R1_S_T_R1NS] / 1e3 / (double)d[ETR_R1_S_T_R1N] : 0.0;
    const double olus = d[ETR_R1_S_T_OLDN] ? (double)d[ETR_R1_S_T_OLDNS] / 1e3 / (double)d[ETR_R1_S_T_OLDN] : 0.0;
    LOG("%s[vkn] rec1 [5.15]/10s (REC1=%d, device %s): own-loop draws %.1f a frame: %s %.1f (%.1f %%; from a counter record %.1f), old path %.1f (why, a frame: %s); "
        "window set binds %s %.1f a frame (%.3f a record draw; why: %s); record chunks %.1f a frame; program set binds of every draw %.1f a frame (%.2f a draw); "
        "CPU of the draw path a draw (1 of 64 timed): record %.2f us (%llu), old path %.2f us (%llu); [=2] records checked %llu, MISMATCHES %llu (%s)",
        d[ETR_R1_S_BAD] ? RED : "", g_mode, etr_vkn_merge_dev_ok && etr_vkn_merge_dev_ok() ? "ok" : "LACKS multi-draw: old path", (double)own / fr, g_mode == 2 ? "checked as records" : "through the record", (double)d[ETR_R1_S_DRAWS] / fr,
        own ? 100.0 * (double)d[ETR_R1_S_DRAWS] / (double)own : 0.0, (double)d[ETR_R1_S_FOLD] / fr, (double)d[ETR_R1_S_OLD] / fr, ow, g_mode == 2 ? "=1 would make" : "made",
        (double)binds / fr, d[ETR_R1_S_DRAWS] ? (double)binds / (double)d[ETR_R1_S_DRAWS] : 0.0, bw, (double)d[ETR_R1_S_CHUNKS] / fr, (double)dsb / fr, ddr ? (double)dsb / (double)ddr : 0.0, r1us, (unsigned long long)d[ETR_R1_S_T_R1N],
        olus, (unsigned long long)d[ETR_R1_S_T_OLDN], (unsigned long long)d[ETR_R1_S_CHECKS], (unsigned long long)d[ETR_R1_S_BAD], fw);
}
static const char *const k_rnend[ETR_RN_W_N] = {"pipeline / dynamic state", "window set bound again", "new record chunk", "other binds (heaps, writer / predicate set, streams, index buffer)",
                                                "not the next command (counter record / ring)", "other visibility work", "an old-path draw", "something else recorded (sort / PRE2 / visibility / pass end)"};
void etr_vkn_runs_census(void) {
    if (!g_inst) return;
    uint64_t d[ETR_RN_S_N], e[ETR_RN_W_N], sum = 0;
    for (int k = 0; k < ETR_RN_S_N; k++) { const uint64_t v = rn_tot(k); d[k] = k == ETR_RN_S_LONGEST ? v : v - lrn[k]; lrn[k] = v; if (k != ETR_RN_S_LONGEST) sum += d[k]; }
    for (int k = 0; k < ETR_RN_W_N; k++) { const uint64_t v = rn_tend(k); e[k] = v - lrne[k]; lrne[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > lrnf ? f - lrnf : 0; lrnf = f;
    if (!sum) return;
    const double fr = df ? (double)df : 1.0;
    char ew[900]; int ea = 0; ew[0] = '-'; ew[1] = 0;
    for (int k = 0; k < ETR_RN_W_N && ea < (int)sizeof ew - 120; k++) if (e[k]) ea += snprintf(ew + ea, sizeof ew - (size_t)ea, "%s%s %.1f", ea ? ", " : "", k_rnend[k], (double)e[k] / fr);
    const uint64_t dr = d[ETR_RN_S_DRAWS], cm = d[ETR_RN_S_CMDS];
    LOG("%s[vkn] runs [5.16]/10s (RUNS=%d, REC1=%d): record draws %.1f a frame -> draw commands %s %.1f (-%.1f %%); series of 2+ %.1f a frame holding %.1f draws (%.2f a series, "
        "longest since start %llu; from counter records %.1f), single %.1f; why a series ended (a frame): %s; [=2] joins checked %llu, MISMATCHES %llu; LOST %llu",
        d[ETR_RN_S_BAD] || d[ETR_RN_S_LOST] ? RED : "", g_rn_mode, g_mode, (double)dr / fr, g_rn_mode == 2 ? "=1 would make" : "made", (double)cm / fr,
        dr ? 100.0 * (1.0 - (double)cm / (double)dr) : 0.0, (double)d[ETR_RN_S_SERIES] / fr, (double)d[ETR_RN_S_SDRAWS] / fr,
        d[ETR_RN_S_SERIES] ? (double)d[ETR_RN_S_SDRAWS] / (double)d[ETR_RN_S_SERIES] : 0.0, (unsigned long long)d[ETR_RN_S_LONGEST], (double)d[ETR_RN_S_FOLD] / fr,
        (double)(cm > d[ETR_RN_S_SERIES] ? cm - d[ETR_RN_S_SERIES] : 0) / fr, ew, (unsigned long long)d[ETR_RN_S_JOINS], (unsigned long long)d[ETR_RN_S_BAD], (unsigned long long)d[ETR_RN_S_LOST]);
}
void etr_vkn_rec1_test_set(int mode) {
    memset(g_c, 0, sizeof g_c); memset(ls, 0, sizeof ls); memset(lo, 0, sizeof lo); memset(lb, 0, sizeof lb); memset(lbad, 0, sizeof lbad);
    lsb = etr_vkn_draw_stat ? etr_vkn_draw_stat("set_bind") : 0; ldr = etr_vkn_draw_stat ? etr_vkn_draw_stat("draws") : 0;
    g_req = mode; g_mode = mode; g_inst = 1;
}
#endif
