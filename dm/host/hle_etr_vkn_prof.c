// [ETERNAL route B 2.8 / 2.10] Measurement of our own driver, the game side (docs/NATIVE_PLAN_2026-11-25.md stage 2 rows 2.8 / 2.10, section
// 7a step 3). DM_VK_NATIVE=1 only. The core is dm/gfx/vkn/vkn_mprof.c (levels, line formats, threads: vkn_mprof.h); this file reads the
// switches, names the 13 contexts (work/re-native/ctx_names.tsv) and the passes (the fragment-stage key of the program the pass's first draw
// uses: package 2.5's binding table etr_vkn_ops_state(ctx)->gfx_prog -> the stage keys hle_etr_vkn_create.c keeps for every NVNprogram,
// the same 16-hex key the translator names its bundles <key>.xgs by and docs/native/ETR-SHADERS.md lists), and forwards the present.
// Hooks (minimal calls in the files of other packages): vkn_rpass.c begin_pass / end_pass / vkn_rp_inside (2.4), hle_etr_vkn_frame.c
// n_begin / n_end / n_present (2.1), hle_etr_vkn_comp.c etr_vkn_comp_dispatch (2.5); the draw path of 2.3 calls the draw-part probes
// (vkn_mprof_draw_begin / _mark / _end) itself.
// Switches (read once at install):
//   DM_VK_NATIVE_PROF       0 (default: diagnostic reports stay off; the 10 s "[vkn] PERF v=1" line from the always-on counters stays) /
//                           1 GPU per context + a detailed frame every 10 s + the canary / 2 every 2 s, every kind / 3 + draw parts and
//                           "top 20 by ms" (vkn_mprof.h). DM_VK_NATIVE_PROF_DETAIL_S overrides the seconds between detailed frames.
//   DM_VK_NATIVE_DUMP=N[,M..]  diagnostic: the colour targets of present #N (up to 4, 1-based count of presents) are dumped in the old
//                           path's format to <dir>/dump-vkn-<N>/; at DM_VK_NATIVE=0 the old path dumps the same present to <dir>/dump-old-<N>/
//                           (xbg_game.cpp). dir = DM_VK_NATIVE_DUMP_DIR, else the parent of the shader directory (where the old path's
//                           gfx-dump-now trigger lives), else "dm". Compare: tools/etr_dump_compare.py <dump-old-N> <dump-vkn-N>.
//   DM_GFX_GPUBENCH_CANARY  canary steps (default 4096, the old path's switch: the same program and count on both paths).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mprof.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_prof.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_ctx.h"   // [fps 29.11] the chunk recorders
_Static_assert((int)ETR_CTX_REC <= (int)VKN_MP_CTX, "[jobs2] the profiler holds every recorder (the chunk recorders too)");

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { CTX_N = 13, FS_STAGE = 4 };
static const char *const k_ctx_name[CTX_N] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION",
                                              "CLUSTER_SETUP_TILES", "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND",
                                              "POST_PROCESS_GUI", "END_FRAME"};
static int g_on, g_level;
const char *dm_vk_shader_directory(void) __attribute__((weak));   // android/vulkan_present.cpp

int etr_vkn_prof_level(void) { return g_level; }
// the pass being begun on ctx: its first draw's program (bound before the draw opened the pass) -> the fragment stage's key
// [хвосты 26.11] first the draw that is opening the pass (package 2.3: the program it really draws with - BindProgram or W_VtxLayout's,
// keys from its bundles; VKN_MP_KEY_NOFS for a vertex-only program); a pass begun outside a draw (a clear) falls back to 2.5's last
// graphics BindProgram and the module table of hle_etr_vkn_create.c.
uint64_t etr_vkn_draw_pass_key(int ctx) __attribute__((weak));   // hle_etr_vkn_draw.c
static uint64_t pass_key(uint32_t ctx) {
    const uint64_t k = etr_vkn_draw_pass_key ? etr_vkn_draw_pass_key((int)ctx) : 0;
    if (k) return k;
    const etr_vkn_ops_ctx *s = etr_vkn_ops_state((int)ctx);
    return s && s->gfx_prog ? etr_vkn_create_stage_key(s->gfx_prog, FS_STAGE) : 0;
}
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
int etr_vkn_prof_install(void) {
    if (g_on) return 0;
    const char *e = getenv("DM_VK_NATIVE_PROF");
    g_level = !e || !*e ? 0 : atoi(e);
    if (g_level < 0 || g_level > 3) { LOG(RED "[vkn] DM_VK_NATIVE_PROF=%s: not 0..3, using 0", e); g_level = 0; }
    // [fps 29.11] the P3 chunk recorders are profiler contexts too (level >= 1: hle_etr_vkn_frame.c chunk begin / end), booked to their parent
    static const char *names[ETR_CTX_REC]; static uint8_t parent[ETR_CTX_REC]; static char cn[ETR_CTX_REC - ETR_CTX_CHUNK0][32];
    for (int i = 0; i < ETR_CTX_REC; i++) {
        if (i < CTX_N) { names[i] = k_ctx_name[i]; parent[i] = (uint8_t)i; continue; }
        const int s = (i - ETR_CTX_CHUNK0) / ETR_PR_KMAX, k = (i - ETR_CTX_CHUNK0) % ETR_PR_KMAX;
        parent[i] = (uint8_t)(s ? 7 : 5);   // (hle_etr_vkn_parrec.c PARENT_OP / PARENT_PRE: OPAQUE's shading, DEPTH_OCCLUSION's pre-pass)
        snprintf(cn[i - ETR_CTX_CHUNK0], sizeof cn[0], "%s#%d", k_ctx_name[parent[i]], k); names[i] = cn[i - ETR_CTX_CHUNK0];
    }
    const vkn_mprof_cfg cfg = {.level = g_level, .nctx = ETR_CTX_REC, .ctx_names = names, .ctx_parent = parent, .pass_key = pass_key,
                               .canary_steps = (uint32_t)env_int("DM_GFX_GPUBENCH_CANARY", 4096), .canary_ref_us = 238.0, .detail_s = (uint32_t)env_int("DM_VK_NATIVE_PROF_DETAIL_S", 0),
                               .stamps0 = env_int("DM_VK_NATIVE_GPUTIME", 1) != 0};   // [3.14] the frame's GPU time at PROF=0 too (ADPF)
    if (vkn_mprof_init(&cfg)) return -1;
    // DM_VK_NATIVE_DUMP=N[,M,...]
    const char *dmp = getenv("DM_VK_NATIVE_DUMP");
    if (dmp && *dmp && strcmp(dmp, "0")) {
        uint64_t at[4] = {0, 0, 0, 0}; int n = 0; const char *p = dmp;
        while (*p && n < 4) { char *end = NULL; const unsigned long long v = strtoull(p, &end, 10); if (end == p) break; if (v) at[n++] = v; p = *end == ',' ? end + 1 : end; if (!*end || *end != ',') break; }
        char dir[400]; const char *dd = getenv("DM_VK_NATIVE_DUMP_DIR");
        if (dd && *dd) snprintf(dir, sizeof dir, "%s", dd);
        else if (dm_vk_shader_directory && dm_vk_shader_directory()) { snprintf(dir, sizeof dir, "%s", dm_vk_shader_directory()); char *s = strrchr(dir, '/'); if (s) *s = 0; }
        else snprintf(dir, sizeof dir, "dm");
        if (n) vkn_mprof_dump_arm(at, dir); else LOG(RED "[vkn] DM_VK_NATIVE_DUMP=%s: no present number in it (N[,M,...]): no dump", dmp);
    }
    g_on = 1;
    LOG("[vkn] prof (packages 2.8 / 2.10): DM_VK_NATIVE_PROF=%d%s; passes named by the fragment-stage key of their first draw's program and their targets", g_level,
        g_level ? "" : " (frame counters only: the PERF line; =1 GPU by context / pass, =3 + draw parts and top 20)");
    return 0;
}
// [3.14 26.11] The GPU time ADPF reports with each frame (dm/android/perf_android.c, weak): route B's last measured frame (vkn_mprof_gpu_last:
// the top .. bottom stamps of its recordings, at PROF=0 too while DM_VK_NATIVE_GPUTIME=1); -1 = none (not route B, nothing measured yet). The
// peanuts comparison found "with GPU time 0" in the ADPF line at =1: the old source (the translator's xbg_recent_gpu_ms) does not run there.
double dm_vk_native_gpu_ms(void);
double dm_vk_native_gpu_ms(void) {
    if (!g_on) return -1.0;
    double ms = -1.0;
    return vkn_mprof_gpu_last(&ms) && ms > 0 ? ms : -1.0;
}
void etr_vkn_prof_present(uint64_t frame, const struct vkn_img *presented) {
    if (!g_on) return;
    vkn_mprof_frame_end(frame);
    vkn_mprof_dump_present(frame, presented);
}
void etr_vkn_prof_census(void) { if (g_on) vkn_mprof_census(); }
#endif
