// [ETERNAL route B] Package 2.6 (docs/NATIVE_PLAN_2026-11-25.md 4.1 / 4.5 - 4.7, row 2.6 of the stage 2 table; docs/native/ETR-MAP-3.md 4,
// ETR-PC-FRAME.md 5): visibility of our own driver - the NVN counter / condition entries as NATIVE functions at DM_VK_NATIVE=1, the
// D <-> E interface (hle_etr_vkn_vis.h). The core is dm/gfx/vkn/vkn_vis.c (queries, results, conditional rendering, the "в" fold).
// main = main.raw of update v983040.
//
// What the engine does (ETR-MAP-3 4; all counters SAMPLES_PASSED, all conditions RENDER_IF_NOT_EQUAL):
//   surfaces   pre-pass 0x3313f20: ResetCounter -> W_Draw_C -> ReportCounter(*(main+0x76a2978) + slot * 32) (2081..4340 a frame);
//              shading 0x334cb80: SetRenderEnableConditional(1, the same address) -> W_DrawInd, SetRenderEnable(1) after the groups.
//              The CPU never reads the array; the second word of the 32-byte pair (+16) stays 0, so "not equal" = counter != 0.
//   views      0x32d6a30: Reset -> draws -> Report(the view's record) -> FenceSync -> Barrier -> WaitSync -> condition on the same address,
//              0x33551f0: a viewport and a compute dispatch under it.
//   CPU reads  the ring 0x3302870.. (models, lights; ~50 a frame): Report + FenceSync, the CPU reads the result after SyncWait (0x33029d0).
//   timestamps ReportValue(0x10) in W_BeginRec, ReportValue(0) in W_EndSubmit (+4 more sites): a 16-byte {value, GPU time} report; the
//              dynamic resolution takes the GPU time of a frame from such pairs (hle_nvn.c report_value_ts: time in NVN ticks).
//
// The schemes (DM_VK_NATIVE_VIS; plan 4.5 / 4.6 / row 2.6), decided at the first recording with a device:
//   0 "б"  the PC engine's way (ETR-PC-FRAME 5): surface counters are not measured, conditions are not applied - the shading pass draws
//          what Umbra gave. Default on the stock Qualcomm driver, Mali, PowerVR and unknown GPUs.
//   1 "а"  the Switch scheme repeated: an occlusion query per bracket (begun at the bracket's first draw, inside the pass), the 64-bit
//          count copied into the report address (pool memory) at the end of the recording, the condition = conditional rendering on
//          the low word of that address (VK_EXT_conditional_rendering on the pool buffer). Default on Turnip and Xclipse when the
//          extension is enabled. Without the extension: "б" (the plan's rule: no CPU verdict from an older frame - DOS2 tried four).
//   3 "в"  the pre-pass flag (plan 4.5): a surface bracket gets a stamp, its draws write it through the writer fragment shader
//          (etr_vkn_vis_writer_get: package 2.3 builds the variant pipeline), a fold after the recording turns it into pred[slot], the
//          shading condition reads pred[slot]. Without the extension or fragment stores: "а" / "б".
//   2 "в" + the queries of "а" next to it: the fold counts slots whose query is non-zero while the flag says hidden (violations; the
//          gate of stage 3 wants 0) and the draws "в" makes for nothing.
// In every scheme the view and CPU-read counters are real queries (DM_VK_NATIVE_VIS_CPUQ=1; default 0 only on the stock Qualcomm driver,
// where a vkCmdBeginQuery crash is reported - KB ADR-08 - and "visible" is written at record time instead), and the timestamps are
// real (DM_VK_NATIVE_VIS_TS=1: vkCmdWriteTimestamp, converted to NVN ticks by a compute pass, copied into the report; 0 = {value, 0}).
// [1.2 27.11] Roadmap 1.2 (docs/NATIVE_ROADMAP_2026-11-27.md): the source of those times, DM_VK_NATIVE_TS -
//   1 (default) from the CPU: the {value, time} report is written into the game's memory at record time, the time = CLOCK_MONOTONIC in NVN
//     ticks (vkn_vis_cpu_ticks); nothing goes into the command buffer - no vkCmdWriteTimestamp, no copy, no conversion pass, no flush with
//     its four barriers (AUDIT-1127 Т4: 13 conversion passes + 52 barriers a frame for the engine profiler's 28 stamps), and the draws the
//     sort of 3.8 / the shadow cache hold are not flushed for a stamp. The engine reads these reports only after its fence (profiler slots,
//     the DRS's frame pair) and never on the GPU; the times are then the recording's, not the GPU's. So while the game's dynamic resolution
//     is on (DM_ETERNAL_DRS / the gear's DRS: it takes the frame's GPU time from the pair) the default is 0.
//   0 the old way above (DM_VK_NATIVE_VIS_TS decides real / {value, 0}); also the default under DM_VK_NATIVE_OPS_VIS=1.
//   2 the old way (the game gets the GPU times) + the CPU time of each stamp kept; when the slot comes round (its GPU work done) the
//     converted GPU times are read back and compared: order and monotonicity inside a recording and between consecutive recordings of
//     a context, the first-to-last span of both (census line "vis timestamps [1.2]").
//
// Prediction: whether a bracket is a surface is only known at its Report (the address); its draws come first. The bracket is taken to
// be of the same kind as the context's last one (brackets come in long runs); a wrong guess is safe either way (a surface measured
// for nothing, or a non-surface without a query: "visible" written, counted).
//
// [3.5 26.11] Defaults (plan 4.6, row 3.5, C5 fast30): Turnip with conditional rendering and fragment stores - "в" (C5: 21.6 fps against
// "а" 18.25 and "б" 20.1); Xclipse with the extension - "а"; the stock Qualcomm driver, Mali, PowerVR, unknown - "б". The writer and the
// A/B inside one run (plan 4.7 В2 on the game itself): DM_VK_NATIVE_VIS_W = the writer kind (0 every fragment stores, 1 stores only
// when the flag lacks the stamp, 2 one store per subgroup - needs ballot in the fragment stage; vkn_vis.h VKN_VIS_W_*), default 0;
// DM_VK_NATIVE_VIS_WMIN = N: direct pre-pass draws of fewer than N indices get no writer (their brackets "unknown" = visible), default 0;
// DM_VK_NATIVE_VIS_AB = a mask of classes the frames rotate through (presents count modulo the classes; scheme "в" only, diagnostic,
// default 0): bit 1 "в" with writer 0, bit 2 "в" writer 1, bit 3 "в" writer 2, bit 4 "б" (no writer, no surface conditions: the
// shading draws everything; its brackets listed "unknown" so pred = visible), bit 5 "б" with the sort of package 3.8 off (its effect on
// the pre-pass alone). Each recording is tagged with its class for the
// profiler (vkn_mprof_rec_tag; DM_VK_NATIVE_PROF >= 1: the line "gpu by class/10s"). A pre-pass and a shading recording of one engine
// frame may fall into different classes when a present lands between their begins: harmless either way (an unflagged pre-pass lists
// its slots visible; a shading pass of "б" draws all).
// [2.2 27.11] Roadmap 2.2 (docs/NATIVE_ROADMAP_2026-11-27.md): the "в" visibility into the indirect counter, DM_VK_NATIVE_VIS_FOLD -
//   1 (default, every class) a shading draw under a "в" condition (pred[slot]) is drawn INDIRECTLY from a record of the recording's counter
//     region (vkn_vis.h "the counter"): a direct draw's record is the command it would be ({count, 1, 0, 0, 0}), an indirect draw's is a
//     copy of the engine's record (3.15б's cull kernel wrote it in the pre-pass context; by device address); the apply dispatch at the
//     very begin of the recording sets instanceCount = 0 where pred says hidden - no conditional-rendering block, no vertex work for a
//     hidden draw. Merged runs of 3.6б (DM_VK_NATIVE_MERGE) put their commands into the region too (their records' condition word becomes
//     0: the merged VS no longer reads pred), and a single draw a run hands back is drawn the same way. "в" then needs no conditional
//     rendering at all: on Mali / PowerVR (and DM_GFX_SIM_GPU=mali) "в" runs with the counter alone, the policy table makes it Mali's
//     default. A recording is armed only when its context took records lately: the first one after a quiet stretch draws as before
//     (conditional rendering where there is one, else everything) and arms the next.
//   2 verify: the records and the apply as 1, but the condition stays as before (conditional rendering / the merged VS); the apply writes
//     only its verdict, and a check at the recording's end compares it with pred then (mismatch) and each copy with its source then
//     (stale) - census "vis fold [2.2]", both must be 0.
//   0 off: conditions as before (and "в" again needs conditional rendering).
// Switches (read once at install; the GPU-class defaults at the first recording): DM_VK_NATIVE_VIS (above), DM_VK_NATIVE_VIS_CPUQ,
// DM_VK_NATIVE_VIS_TS, DM_VK_NATIVE_VIS_DISP (1: conditions also hold compute dispatches - the view pass's 0x33551f0; 0: dispatches always
// run), DM_VK_NATIVE_QVIS (the "visible" sample count, 1 << 20), DM_VK_NATIVE_VISCHECK (mode 2, diagnostic: count / classify the
// entries next to the old path). The old bisect DM_VK_NATIVE_OPS_VIS=1 of package 2.5 maps to VIS=0, CPUQ=0, TS=0 (its "б" stub).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_policy.h"
#include "../gfx/vkn/vkn_pcnt.h"   // [mrg3 27.11]
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_vis.h"
#include "../gfx/vkn/vkn_mprof.h"   // [3.5 26.11] the A/B class tags
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_vis.h"
#include "hle_etr_vkn_ctx.h"   // [P3]
#include "hle_etr_vkn_state.h"   // [3.5b 26.11] the pipeline word of the bracket's draw
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_mt.h"
#pragma weak etr_vkn_state_key   // [3.5b 26.11] (a host test may link this file without hle_etr_vkn_state.c)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = ETR_CTX_REC, VCTX_N = ETR_CTX_ALL, SURF_GLOBAL = 0x76a2978, SURF_REC = 32 };   // [P3] the 13 + chunks; [fast40] VCTX_N adds P3 tail buffers
extern int dm_vk_cond_render __attribute__((weak));   // android/vulkan_present.cpp: VK_EXT_conditional_rendering enabled
void etr_vkn_comp_new_recording(int ctx) __attribute__((weak));   // hle_etr_vkn_comp.c: our compute pass took the compute bindings
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));       // [3.5 26.11] hle_etr_vkn_frame.c: presents so far (the A/B class)
// [3.5b 26.11] hle_etr_vkn_draw.c: the draw being written on ctx (its program's key, kind 0 none / 1 writer / 2 own fragment stage, count,
// indirect) - the VIS=2 check names a violating bracket by it; hle_etr_vkn_state.c: the pipeline word of the context's last draw
void etr_vkn_draw_cur(int ctx, uint64_t *key, int *kind, uint32_t *count, int *indirect) __attribute__((weak));
void etr_vkn_sort_flush(int ctx) __attribute__((weak));            // [3.8 26.11] hle_etr_vkn_sort.c: held draws go first (before anything recorded here)
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why) __attribute__((weak));   // [4.2 27.11] hle_etr_vkn_pass.c (a host test stubs the plain end only)
void dm_eternal_res_policy(float *forced, int *drs_on) __attribute__((weak));        // [1.2 27.11] hle_args.c: the game's DRS on (it reads the stamps)
extern int dm_vk_indirect_count __attribute__((weak));   // [5.4б 30.11] android/vulkan_present.cpp: VK_KHR_draw_indirect_count enabled
extern int dm_vk_bda_vkn __attribute__((weak));                                      // [2.2 27.11] android/vulkan_present.cpp: bufferDeviceAddress for route B

// ---------------------------------------------------------------- switches, decision
static int g_mode, g_inst, g_env_vis = -1, g_env_cpuq = -1, g_env_ts = -1, g_disp = 1, g_opsvis, g_check;
// [3.5 26.11] the writer kind, the small-draw threshold, the A/B classes (DM_VK_NATIVE_VIS_W / _WMIN / _AB; the header)
enum { CL_NONE, CL_V_STORE, CL_V_CHECK, CL_V_ONE, CL_B, CL_B_NOSORT, CL_N };
static const char *const k_cl_name[VKN_MP_TAGS] = {"", "в store", "в check", "в one", "б", "б unsorted"};
static int g_env_w, g_wkind, g_wmin, g_ab, g_ab_list[CL_N], g_ab_n;
static uint64_t g_qvis = 1u << 20;
static const uint8_t *g_base; static uint64_t g_size;
static pthread_mutex_t g_dmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_decided;
static int g_scheme = -1, g_cpuq = 1, g_ts = 1, g_cond;   // in effect after the decision
static const char *g_why = "";
static int g_env_tsrc = -1, g_tsrc = 1; static const char *g_tsrc_why = "";   // [1.2 27.11] DM_VK_NATIVE_TS: 1 CPU, 0 GPU (old), 2 both + check
static int g_env_cached = 1;   // [5.15е 1.12] DM_VK_NATIVE_VIS_CACHED (1 the counter regions in cached memory, 0 the old write-combined type)
static int g_env_cnt = 1;   // [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT (0 off, 1 the visible records of a series compacted on the GPU, 2 verify)
static int g_env_fold = 1, g_fold;   // [2.2 27.11] DM_VK_NATIVE_VIS_FOLD as set / in effect (0 off, 1 the counter, 2 verify)
static int g_env_wpc = 1, g_wpc;     // [5.13 30.11] DM_VK_NATIVE_VIS_WPC as set / in effect (0 the ring entry, 1 push constants, 2 verify)
static const char *g_wpc_why = "";
int etr_vkn_draw_pc16_layouts(void) __attribute__((weak));   // [5.13] hle_etr_vkn_draw.c: every graphics layout has the VS | FS push range 0..31
static int g_vis_split = 1;          // [fast40] DM_VK_NATIVE_VIS_SPLIT: 1 = P3 tail buffer uses its own vkn_vis_rec (keeps part A's fold header intact)
int etr_vkn_vis_scheme(void) { return atomic_load_explicit(&g_decided, memory_order_acquire) ? g_scheme : -1; }

enum { C_RESET, C_REPORT, C_VALUE, C_ENABLE, C_COND, C_NOREC, C_SURF, C_OTHER, C_SURF_B, C_Q_PUT, C_ZERO, C_SPLIT, C_NORESET, C_NOROOM, C_UNMAPPED, C_CPUW,
       C_MISS_SURF, C_MISS_OTHER, C_TS, C_TS_FAIL, C_V_LIST, C_V_KNOWN, C_V_UNKNOWN, C_V_FULL, C_W_ASK, C_W_YES, C_W_DONE, C_W_NO, C_DRAWS, C_DRAW_SKIP,
       C_DRAW_COND, C_COND_A, C_COND_V, C_COND_ALWAYS, C_COND_NOEXT, C_COND_PAIR, C_COND_NOPOOL, C_COND_MODE, C_COND_FLUSH, C_DISP, C_DISP_SKIP,
       C_DISP_COND, C_FLUSH_COMP, C_TYPE_OTHER, C_NOQ, C_W_SMALL, C_W_KIND0, C_W_KIND1, C_W_KIND2, C_AB_B, C_COND_AB, C_V_DUP, C_V_DUP_LATE, C_DRAW_MCOND, C_TS_CPU,
       C_F_ARMED, C_F_ASK, C_F_ONE, C_F_IND, C_F_NOSRC, C_F_NOREC, C_F_RUN, C_F_RUNREC, C_F_RUNNO, C_F_BACK, C_N };   // [2.2 27.11] the counter
static const char *const k_cname[C_N] = {"reset", "report", "value", "enable", "cond", "norec", "surf", "other", "surf_b", "q_put", "zero", "split",
    "noreset", "noroom", "unmapped", "cpuw", "miss_surf", "miss_other", "ts", "ts_fail", "v_list", "v_known", "v_unknown", "v_full", "w_ask",
    "w_yes", "w_done", "w_no", "draws", "draw_skip", "draw_cond", "cond_a", "cond_v", "cond_always", "cond_noext", "cond_pair", "cond_nopool",
    "cond_mode", "cond_flush", "disp", "disp_skip", "disp_cond", "flush_comp", "type_other", "noq", "w_small", "w_kind0", "w_kind1", "w_kind2", "ab_b", "cond_ab", "v_dup", "v_dup_late", "draw_mcond",
    "ts_cpu", "f_armed", "f_ask", "f_one", "f_ind", "f_nosrc", "f_norec", "f_run", "f_runrec", "f_runno", "f_back"};
// [mrg3 27.11] per-thread shards (../gfx/vkn/vkn_pcnt.h): every draw counts here several times, from three recording threads at once
VKN_PCNT(c_, C_N);
#define CNT(k) VKN_PCNT_ADD(c_, k, 1)
// [5.15ж 1.12] CC: the per-draw ones on the visibility context (one recording thread writes it: a plain load + store, no TLS, no atomic
// add); no context - the shards. CGET sums both.
#define CC(k) vcnt(c, (k))
static uint64_t vcnt_sum(int k);
#define CGET(k) (VKN_PCNT_GET(c_, k) + vcnt_sum(k))
static uint64_t vc_stat(const char *n);   // [3.5b 26.11] the VIS=2 check's counters ("vc_checked", "vc_viol", ...)
// [1.2 27.11] the DM_VK_NATIVE_TS=2 check: recordings / stamps compared, backwards steps (CPU, GPU) and steps of a different direction inside
// a recording, the same between consecutive recordings of a context, stamps without a GPU result, the first-to-last spans (NVN ticks)
enum { VT_REC, VT_STAMPS, VT_CPU_BACK, VT_GPU_BACK, VT_ORDER, VT_X, VT_X_CPU_BACK, VT_X_GPU_BACK, VT_X_ORDER, VT_NORES, VT_CPU_SPAN, VT_GPU_SPAN, VT_N };
static const char *const k_vtname[VT_N] = {"rec", "stamps", "cpu_back", "gpu_back", "order", "x", "x_cpu_back", "x_gpu_back", "x_order", "nores", "cpu_span", "gpu_span"};
static _Atomic uint64_t g_vt[VT_N];
uint64_t etr_vkn_vis_stat(const char *n) {
    for (int k = 0; k < C_N; k++) if (!strcmp(n, k_cname[k])) return CGET(k);
    if (!strncmp(n, "vc_", 3)) return vc_stat(n + 3);
    if (!strncmp(n, "vt_", 3)) { for (int k = 0; k < VT_N; k++) if (!strcmp(n + 3, k_vtname[k])) return atomic_load(&g_vt[k]); return 0; }   // [1.2 27.11]
    if (!strcmp(n, "tssrc")) return (uint64_t)g_tsrc;
    if (!strcmp(n, "scheme")) return (uint64_t)(int64_t)etr_vkn_vis_scheme();
    if (!strcmp(n, "cpuq")) return (uint64_t)g_cpuq;
    if (!strcmp(n, "tsmode")) return (uint64_t)g_ts;
    if (!strcmp(n, "fold")) return (uint64_t)g_fold;   // [2.2 27.11]
    if (!strcmp(n, "wpc")) return (uint64_t)g_wpc;     // [5.13 30.11]
    return 0;
}

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
// The GPU class: the vendor rule of vkn_policy.h (DM_GFX_SIM_GPU included) and the driverID (Vulkan 1.2 VkPhysicalDeviceDriverProperties;
// 0 = unknown: neither Turnip nor the stock driver is assumed).
static void gpu_class(int *family, uint32_t *driver_id) {
    // [4.1 27.11] the driver class of hle_etr_vkn_policy.c (driverID, never the name; DM_GFX_SIM_GPU's class and its driverID)
    if (etr_vkn_pol_info && etr_vkn_pol_info()->resolved) { *family = etr_vkn_pol_info()->family; *driver_id = etr_vkn_pol_info()->driver; return; }
    const vkn_dev *d = vkn_device();
    *family = d ? vkn_policy_family_from(d->props.vendorID, d->props.deviceName, getenv("DM_GFX_SIM_GPU")) : VKN_FAM_OTHER; *driver_id = 0;
    if (d && d->props.apiVersion >= VK_MAKE_VERSION(1, 2, 0)) {
        VkPhysicalDeviceDriverProperties dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
        vkGetPhysicalDeviceProperties2(d->phys, &p2);
        *driver_id = (uint32_t)dp.driverID;
    }
}
enum { DRV_QCOM = 8, DRV_TURNIP = 18 };
static void decide_locked(void) {
    if (atomic_load(&g_decided) || !vkn_device()) return;
    vkn_vis_init(&dm_vk_cond_render && dm_vk_cond_render > 0 && !etr_vkn_pol_lacksv(VKN_MODEL_NOCOND));   // [4.1] the model of a class without it
    const vkn_vis_caps *c = vkn_vis_caps_get();
    int fam; uint32_t drv; gpu_class(&fam, &drv);
    g_cond = c && c->cond;
    // [2.2 27.11] the counter, configured before "в" is made (with it "в" needs no conditional rendering); sources by device address
    g_fold = g_opsvis ? 0 : g_env_fold;
    vkn_vis_c_config(g_fold, &dm_vk_bda_vkn && dm_vk_bda_vkn > 0);
    vkn_vis_c_cnt_config(g_fold ? g_env_cnt : 0, &dm_vk_indirect_count && dm_vk_indirect_count > 0);   // [5.4б 30.11]
    vkn_vis_c_cached_config(g_env_cached);   // [5.15е 1.12]
    int s = g_env_vis;
    if (s < 0) {
        // [3.5 26.11] Turnip: "в" (the pre-pass flag; C5 fast30 its best run); Xclipse: "а"; the rest "б" (plan 4.6)
        const int tu = fam == VKN_FAM_ADRENO && drv == DRV_TURNIP;
        // [4.1 27.11] the class column of the policy table (vkn_policy.h VKN_RB_VIS: turnip 3, xclipse 1, the rest 0); no conditional rendering -> 0
        const int pd = etr_vkn_pol_defv(VKN_RB_VIS, tu ? 3 : fam == VKN_FAM_XCLIPSE ? 1 : 0);
        s = g_opsvis ? 0 : g_cond || (g_fold && pd >= 2) ? pd : 0;   // [2.2 27.11] "в" with the counter needs no conditional rendering
        g_why = g_opsvis ? "DM_VK_NATIVE_OPS_VIS=1 (package 2.5's bisect)" : s >= 2 && !g_cond ? "the class's \"в\" through the counter (2.2: no conditional rendering)" :
                s == 3 ? "Turnip with conditional rendering (package 3.5)" : s ? "Xclipse with conditional rendering" : pd ? "no conditional rendering" : "GPU class default (plan 4.6)";
    } else g_why = "DM_VK_NATIVE_VIS";
    if (s >= 1 && !g_cond && !(s >= 2 && g_fold)) { LOG(RED "[vkn] vis: DM_VK_NATIVE_VIS=%d needs VK_EXT_conditional_rendering - not enabled on this device: scheme \"б\" instead", s); s = 0; g_why = "no conditional rendering"; }
    if (s >= 2 && vkn_vis_v_ready() < 0) {
        if (g_cond) { LOG(RED "[vkn] vis: scheme \"в\" needs fragment stores (fragmentStoresAndAtomics %d): scheme \"а\" instead", c ? c->frag_stores : 0); s = 1; g_why = "no fragment stores"; }
        else { LOG(RED "[vkn] vis: scheme \"в\" through the counter needs fragment stores (fragmentStoresAndAtomics %d), and \"а\" needs conditional rendering: scheme \"б\"", c ? c->frag_stores : 0); s = 0; g_why = "no fragment stores, no conditional rendering"; }
    }
    if (s >= 2 && !g_cond && !vkn_vis_c_mode()) { LOG(RED "[vkn] vis: the counter (2.2) could not be made and there is no conditional rendering: scheme \"б\""); s = 0; g_why = "no counter, no conditional rendering"; }
    if (s < 2 && g_fold) { g_fold = 0; vkn_vis_c_config(0, 0); }   // [2.2] (only "в" has the predicates the counter reads)
    g_scheme = s;
    etr_vkn_pol_notev(VKN_RB_VIS, s, g_env_vis >= 0);   // [4.1]
    // [3.5 26.11] the writer kind and the A/B list (only meaningful with "в")
    g_wkind = g_env_w;
    if (s >= 2 && !vkn_vis_v_kind_ok(g_wkind)) { LOG(RED "[vkn] vis: writer kind %d (DM_VK_NATIVE_VIS_W) not available on this device (ballot in the fragment stage %d): kind 0", g_wkind, c ? c->frag_ballot : 0); g_wkind = VKN_VIS_W_STORE; }
    g_ab_n = 0;
    if (g_ab && s >= 2) {
        for (int k = 1; k < CL_N; k++) {
            if (!(g_ab >> k & 1)) continue;
            if (k >= CL_V_STORE && k <= CL_V_ONE && !vkn_vis_v_kind_ok(k - CL_V_STORE)) { LOG(RED "[vkn] vis: A/B class %d (%s) not available on this device: left out", k, k_cl_name[k]); continue; }
            g_ab_list[g_ab_n++] = k;
        }
        if (g_ab_n) vkn_mprof_tag_names(k_cl_name);
    } else if (g_ab) LOG(RED "[vkn] vis: DM_VK_NATIVE_VIS_AB=%#x needs scheme \"в\" (in effect %d): no A/B", g_ab, s);
    // [4.1 27.11] the table (VKN_RB_VIS_CPUQ: stock Qualcomm 0, PowerVR 0, the rest 1); where 0, real queries again when VIS is set to 1 / 2
    g_cpuq = g_env_cpuq >= 0 ? g_env_cpuq != 0 : g_opsvis ? 0 : etr_vkn_pol_defv(VKN_RB_VIS_CPUQ, drv != DRV_QCOM) ? 1 : (g_env_vis == 1 || g_env_vis == 2);
    etr_vkn_pol_notev(VKN_RB_VIS_CPUQ, g_cpuq, g_env_cpuq >= 0);
    g_ts = g_env_ts >= 0 ? g_env_ts != 0 : !g_opsvis;
    if (g_ts && (!c || !c->ts_bits || etr_vkn_pol_lacksv(VKN_MODEL_NOTS))) g_ts = 0;   // [4.1] the PowerVR model: no timestamps
    // [1.2 27.11] the source of the times: the CPU unless asked, the old bisect, or the game's DRS (it takes the frame's GPU time from them)
    { int drs = 0; float forced = 0; if (dm_eternal_res_policy) dm_eternal_res_policy(&forced, &drs);
      if (g_env_tsrc >= 0) { g_tsrc = g_env_tsrc; g_tsrc_why = "DM_VK_NATIVE_TS"; }
      else if (g_opsvis) { g_tsrc = 0; g_tsrc_why = "DM_VK_NATIVE_OPS_VIS=1 (the old bisect)"; }
      else if (drs) { g_tsrc = 0; g_tsrc_why = "the game's dynamic resolution is on (it reads the GPU time of a frame from these stamps)"; }
      else { g_tsrc = 1; g_tsrc_why = "default"; }
      if (g_tsrc == 2 && !g_ts) LOG(RED "[vkn] vis: DM_VK_NATIVE_TS=2 compares against GPU timestamps, and there are none here (DM_VK_NATIVE_VIS_TS / the GPU class): "
                                        "the game gets {value, 0}, nothing is compared"); }
    vkn_vis_v_set_compare(s == 2);
    // [5.13 30.11] the writer's stamp: push constants need the 32-byte range in every draw layout (package 3.7, DM_VK_NATIVE_PC16=1)
    g_wpc = s >= 2 ? g_env_wpc : 0; g_wpc_why = s >= 2 ? "DM_VK_NATIVE_VIS_WPC" : "no \"в\"";
    if (g_wpc && !(etr_vkn_draw_pc16_layouts && etr_vkn_draw_pc16_layouts())) { g_wpc = 0; g_wpc_why = "the draw layouts have no push range (DM_VK_NATIVE_PC16 != 1 or no device room): the ring entry"; }
    vkn_vis_v_pc_config(g_wpc);
    if (s >= 2) LOG("%s[vkn] vis \"в\" writer stamp [5.13]: DM_VK_NATIVE_VIS_WPC=%d in effect %d = %s [%s]", g_wpc != g_env_wpc ? RED : "", g_env_wpc, g_wpc,
                    g_wpc == 1 ? "push constants (bytes 16..19), the writer's set bound with offset 0 and kept while the program's layout stays" :
                    g_wpc == 2 ? "verify: pushed and bound per bracket, the flag written with the pushed stamp, fragments with pushed != ring counted" : "the stamp ring entry (a set bind per bracket)", g_wpc_why);
    static const char *const k_sn[4] = {"\"б\" (draw what Umbra gave)", "\"а\" (queries + conditional rendering, the Switch scheme)", "\"в\" compared against \"а\"", "\"в\" (the pre-pass flag)"};
    LOG("[vkn] vis (package 2.6): scheme %d = %s [%s; GPU family %s, driver %u]; CPU-read / view counters: %s; timestamps: %s (valid bits %u, %.3f ns a tick); "
        "conditional rendering %s; precise queries %d; conditions on dispatches %d; \"visible\" = %llu samples; [3.5] writer kind %d (ballot in the fragment stage %d), "
        "small draws without a writer below %d indices, A/B classes %d (mask %#x)",
        s, k_sn[s], g_why, vkn_policy_family_name(fam), drv, g_cpuq ? "real queries" : "\"visible\" written at record time (DM_VK_NATIVE_VIS_CPUQ=0)",
        g_tsrc == 1 ? "from the CPU at record time (DM_VK_NATIVE_TS=1: nothing on the GPU)" : g_tsrc == 2 && g_ts ? "real on the GPU, compared with the CPU's (DM_VK_NATIVE_TS=2)" :
        g_ts ? "real, converted to NVN ticks" : "value + time 0", c ? c->ts_bits : 0, c ? (double)c->ts_period : 0.0, g_cond ? "on" : "off", c ? c->precise : 0, g_disp,
        (unsigned long long)g_qvis, g_wkind, c ? c->frag_ballot : 0, g_wmin, g_ab_n, g_ab);
    LOG("[vkn] vis fold [2.2]: DM_VK_NATIVE_VIS_FOLD=%d = %s; sources (indirect draws) by device address %s; conditional rendering %s",
        g_fold, g_fold == 1 ? "\"в\" shading draws drawn indirectly, instanceCount from pred by one dispatch at the recording's begin (no conditional block)" :
        g_fold == 2 ? "verify: the records and the apply, the condition stays as before, a check at the recording's end" : s >= 2 ? "off (conditions as before)" : "off (no \"в\")",
        vkn_vis_c_bda() ? "yes" : "no (indirect conditional draws as before)", g_cond ? "on" : "off");
    LOG("[vkn] vis timestamps [1.2]: DM_VK_NATIVE_TS=%d = %s [%s]", g_tsrc,
        g_tsrc == 1 ? "from the CPU (written into the report at record time; no timestamp, copy, conversion pass or flush on the GPU)" :
        g_tsrc == 2 ? "on the GPU as before + the CPU's kept and compared when the slot comes round" : "on the GPU as before (DM_VK_NATIVE_VIS_TS)", g_tsrc_why);
    atomic_store_explicit(&g_decided, 1, memory_order_release);
}
static void decide(void) { if (atomic_load_explicit(&g_decided, memory_order_acquire)) return; pthread_mutex_lock(&g_dmu); decide_locked(); pthread_mutex_unlock(&g_dmu); }

// ---------------------------------------------------------------- per context
enum { BR_NONE, BR_OPEN, BR_CLOSED };
enum { CU_ALWAYS, CU_NEVER, CU_COND };
typedef struct {
    vkn_vis_rec *v;
    int br, segs, q, split, qfail, last_surf;   // the counter bracket: queries begun, the single one, a pass ended inside it, a query refused (no
                                            // reset one left); the last bracket's kind
    int use_q, use_w;                       // this bracket: measured with a query / flagged with the writer ("в")
    int draws, wrote, wask;                 // draws of the bracket, of them with the writer; the writer was asked for the coming draw
    uint32_t stamp, sdyn;                   // "в": the bracket's stamp and its ring entry
    int cu; VkBuffer cbuf; uint64_t coff; int cinv;   // the condition in force: always / never / on (cbuf, coff)
    int cslot, creq;                        // [С4/1 fast30] its surface slot (-1 = not a surface address): the stale census names it
    int disp_cond;                          // a block begun around a dispatch
    int cls, wkind, wsmall;                 // [3.5 26.11] this recording's A/B class (CL_*; 0 = none), its writer kind; the coming draw is small
    // [3.5b 26.11] the bracket as the VIS=2 check names it: its first draw (program key, count, pipeline word), the kinds of its draws
    // (bit per kind), pass ends inside it; the recording's serial (the duplicate-slot table), the ring slot
    uint64_t bkey, bword; uint32_t bcount, bkinds, bends, bind; uint32_t gen, rslot;
    uint64_t cnt[C_N] __attribute__((aligned(64)));   // [5.15ж 1.12] the census counters this context's recordings move (CC)
} vctx;
// [3.5b 26.11] a slot listed twice in one recording: the later entry decides pred (vkn_vis_v_supersede); per context, by slot, lazily
typedef struct { uint32_t gen, ent; } vseen;
static vseen *g_seen[VCTX_N];
// [3.5b 26.11] VIS=2: what each list entry of a (context, ring slot) was, read back when the slot comes round again (its GPU work done)
typedef struct { uint64_t key, word; uint32_t slot, count, kinds, ends, draws, ind, frame, prev_q; } vinfo;
static vinfo *g_inf[VCTX_N][VKN_MT_RING]; static uint32_t g_ninf[VCTX_N][VKN_MT_RING];
enum { VC_CHECKED, VC_VIOL, VC_GPUVIS, VC_VIOL_W, VC_VIOL_MULTI, VC_VIOL_ENDS, VC_VIOL_IND, VC_VIOL_PREVVIS, VC_VIOL_SAMEPREV, VC_VIOL_SMALL, VC_VIOL_FIRST,
       VC_VIOL_LEQ, VC_VIOL_GEQ, VC_VIOL_ALW, VC_VIOL_EQ, VC_VIOL_NOWRITE, VC_VIOL_BIAS, VC_VIOL_NOTEST, VC_N };
static _Atomic uint64_t g_vc[VC_N]; static _Atomic uint32_t g_vlog;
static uint64_t vc_stat(const char *n) {
    static const char *const k[VC_N] = {"checked", "viol", "gpuvis", "viol_w", "viol_multi", "viol_ends", "viol_ind", "viol_prevvis", "viol_sameprev", "viol_small",
                                        "viol_first", "viol_leq", "viol_geq", "viol_alw", "viol_eq", "viol_nowrite", "viol_bias", "viol_notest"};
    for (int i = 0; i < VC_N; i++) if (!strcmp(n, k[i])) return atomic_load(&g_vc[i]);
    return 0;
}
static vctx g_c[VCTX_N];
static inline void vcnt(vctx *c, int k) {   // [5.15ж]
    if (__builtin_expect(!c, 0)) { CNT(k); return; }
    __atomic_store_n(&c->cnt[k], __atomic_load_n(&c->cnt[k], __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
}
static uint64_t vcnt_sum(int k) { uint64_t n = 0; for (int i = 0; i < VCTX_N; i++) n += __atomic_load_n(&g_c[i].cnt[k], __ATOMIC_RELAXED); return n; }
static int g_vidx[CTX_N];   // [fast40] active vctx slot for recorder ctx (ctx itself before a P3 split, tail after)
// [1.2 27.11] DM_VK_NATIVE_TS=2: the CPU time of each GPU timestamp of a (context, ring slot) recording (its index there), the recording's
// serial (c->gen); per context the last stamp of the last compared recording (the step between recordings)
typedef struct { uint32_t q; uint64_t cpu; } vtsl;
static vtsl *g_tsl[VCTX_N][VKN_MT_RING]; static uint32_t g_ntsl[VCTX_N][VKN_MT_RING], g_tsl_gen[VCTX_N][VKN_MT_RING];
static struct { uint64_t cpu, gpu; uint32_t gen; int have; } g_tsx[VCTX_N];
static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER;
static int vidx(int ctx) {
    if (ctx < 0 || ctx >= CTX_N) return -1;
    const int vi = g_vidx[ctx];
    return vi > 0 && vi < VCTX_N ? vi : ctx;
}
static vctx *cx(etr_vkn_rec *r) {
    const int vi = vidx(etr_vkn_rec_ctx_index(r));
    if (vi < 0 || !g_c[vi].v || !vkn_vis_rec_cb(g_c[vi].v)) return NULL;
    return &g_c[vi];
}
// [3.8 26.11] an entry of this file may record into the pass (a query end, a conditional block end, a timestamp): the sort's held draws first
void etr_vkn_shc_event(int ctx, int ev) __attribute__((weak));   // [4.6 27.11] hle_etr_vkn_shcache.c: the held shadow draws first too
void etr_vkn_pre2_flush(int ctx, int why) __attribute__((weak));   // [5.4 30.11] hle_etr_vkn_pre2.c: its held draws came before this entry too
void etr_vkn_pre2_feedback(int vctx, uint32_t *words, uint32_t cap, int fold_mode) __attribute__((weak));   // [5.4 30.11] the slot's verdicts
void etr_vkn_hiz_rec_begin(int ctx, int vi, VkCommandBuffer cb, uint32_t slot, uint64_t serial) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c
void etr_vkn_hiz_rec_end(int ctx) __attribute__((weak));
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r) __attribute__((weak));
static void sort_first(etr_vkn_rec *r) {
    if (etr_vkn_shc_event) etr_vkn_shc_event(etr_vkn_rec_ctx_index(r), 6 /* ETR_SHC_EV_VIS */);
    if (etr_vkn_sort_flush) etr_vkn_sort_flush(etr_vkn_rec_ctx_index(r));
    if (etr_vkn_pre2_flush) etr_vkn_pre2_flush(etr_vkn_rec_ctx_index(r), 2 /* ETR_PRE2_W_VIS */);
}
// [4.6 27.11] 1 = a "РІ" writer could be asked for the coming draw (an open bracket that writes flags): the shadow cache does not hold it
int etr_vkn_vis_writer_would(etr_vkn_rec *r);
static uint64_t surf_base(void) { return g_base ? __atomic_load_n((const uint64_t *)(g_base + SURF_GLOBAL), __ATOMIC_RELAXED) : 0; }
static int surf_slot(uint64_t a) {   // the slot of a surface report address, -1 = not one
    const uint64_t b = surf_base();
    if (!b || a < b || a >= b + (uint64_t)VKN_VIS_SLOTS * SURF_REC || ((a - b) % SURF_REC)) return -1;
    return (int)((a - b) / SURF_REC);
}
static int resolve(uint64_t a, uint64_t n, VkBuffer *b, uint64_t *off) {
    const vkn_pool *p = a ? vkn_pool_find((const void *)(uintptr_t)a, n) : NULL;
    return p && !p->wrapped && !vkn_pool_resolve((const void *)(uintptr_t)a, n, b, off) ? 0 : -1;
}
static void cpu_words(uint64_t a, uint64_t lo, uint64_t hi, int n) {   // record-time write (memory the CPU reads after the fence)
    if (!a || (a & 7) || !vkn_pool_find((const void *)(uintptr_t)a, (uint64_t)n * 8)) { CNT(C_UNMAPPED); return; }
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)a; p[0] = lo; if (n > 1) p[1] = hi;
    CNT(C_CPUW);
}
// 8 bytes {lo, hi} at a when the GPU gets there (pool memory), else now
static void gpu_words(vctx *c, uint64_t a, uint32_t lo, uint32_t hi) {
    VkBuffer b; uint64_t off;
    if ((a & 7) || resolve(a, 8, &b, &off)) { cpu_words(a, (uint64_t)hi << 32 | lo, 0, 1); return; }
    vkn_vis_put_words(c->v, b, off, lo, hi);
}

// ---------------------------------------------------------------- recording hooks
void etr_vkn_fsprog_pass_end(int ctx) __attribute__((weak));   // [5.20 V0 1.12] hle_etr_vkn_fsprog.c: its query spans end with the pass
void etr_vkn_fsprog_yield(int ctx) __attribute__((weak));
static void pass_end_hook(uint32_t ctx) {   // vkn_rpass, before vkCmdEndRenderPass of this context
    if (etr_vkn_fsprog_pass_end) etr_vkn_fsprog_pass_end((int)ctx);   // [5.20 V0 1.12] (any context; nothing unless armed)
    const int vi = vidx((int)ctx);
    if (vi < 0 || !g_c[vi].v || !vkn_vis_rec_cb(g_c[vi].v)) return;
    vctx *c = &g_c[vi];
    if (c->br == BR_OPEN) c->bends++;   // [3.5b 26.11]
    if (vkn_vis_q_active(c->v)) { vkn_vis_q_end(c->v); if (c->br == BR_OPEN) c->split = 1; }   // the next draw of the bracket begins another
    vkn_vis_pass_end(c->v);
}
// [3.5b 26.11] VIS=2: the entries the slot's previous recording listed, now that its GPU work is done (vkn_mtf_begin waited for it): the
// query count (cnt) against the flag, on the CPU, with what each bracket was - a violation (count > 0, flag not set) is named: context,
// surface slot, count, the bracket's first draw (program key, kind, indices, depth state), its draws / kinds, pass ends inside, and the
// entry before it in the list (a count leaking from the previous bracket into this query looks like: previous visible, this count small).
static void check_slot(int ctx, uint32_t rs) {
    const vinfo *inf = g_inf[ctx][rs]; const uint32_t n = g_ninf[ctx][rs];
    const uint32_t *list = vkn_vis_test_buf("list"), *cnt = vkn_vis_test_buf("cnt"), *flag = vkn_vis_test_buf("flag");
    if (!inf || !n || !list || !cnt || !flag) return;
    const uint64_t base = ((uint64_t)ctx * VKN_MT_RING + rs) * VKN_VIS_LIST_MAX;
    int prev = -1;
    for (uint32_t k = 0; k < n && k < VKN_VIS_LIST_MAX; k++) {
        const uint32_t *e = list + (base + k) * 4;
        if (!(e[3] & 1u) || !e[2]) { if (e[3] & 1u) prev = (int)k; continue; }
        const uint32_t q = cnt[base + k], vis = flag[e[1] & (VKN_VIS_RING - 1)] == e[1];
        atomic_fetch_add_explicit(&g_vc[VC_CHECKED], 1, RLX);
        if (vis) atomic_fetch_add_explicit(&g_vc[VC_GPUVIS], 1, RLX);
        if (q && !vis) {
            const vinfo *x = &inf[k];
            vkn_pso_nvn d; vkn_pso_decode(x->word, &d);
            const int pv = prev >= 0 && cnt[base + (uint32_t)prev] != 0;
            atomic_fetch_add_explicit(&g_vc[VC_VIOL], 1, RLX);
            if (x->kinds & 2) atomic_fetch_add_explicit(&g_vc[VC_VIOL_W], 1, RLX);
            if (x->draws > 1) atomic_fetch_add_explicit(&g_vc[VC_VIOL_MULTI], 1, RLX);
            if (x->ends) atomic_fetch_add_explicit(&g_vc[VC_VIOL_ENDS], 1, RLX);
            if (x->ind) atomic_fetch_add_explicit(&g_vc[VC_VIOL_IND], 1, RLX);
            if (pv) atomic_fetch_add_explicit(&g_vc[VC_VIOL_PREVVIS], 1, RLX);
            if (prev >= 0 && inf[prev].slot == x->slot) atomic_fetch_add_explicit(&g_vc[VC_VIOL_SAMEPREV], 1, RLX);
            if (q <= 16) atomic_fetch_add_explicit(&g_vc[VC_VIOL_SMALL], 1, RLX);
            if (prev < 0) atomic_fetch_add_explicit(&g_vc[VC_VIOL_FIRST], 1, RLX);
            if (!d.depth_test) atomic_fetch_add_explicit(&g_vc[VC_VIOL_NOTEST], 1, RLX);
            else {
                const int f = d.depth_func;
                atomic_fetch_add_explicit(&g_vc[f == 4 ? VC_VIOL_LEQ : f == 7 ? VC_VIOL_GEQ : f == 8 ? VC_VIOL_ALW : VC_VIOL_EQ], 1, RLX);
                if (!d.depth_write) atomic_fetch_add_explicit(&g_vc[VC_VIOL_NOWRITE], 1, RLX);
            }
            if (d.poly_offset) atomic_fetch_add_explicit(&g_vc[VC_VIOL_BIAS], 1, RLX);
            if (atomic_fetch_add_explicit(&g_vlog, 1, RLX) < 12)
                LOG(RED "[vkn] vis VIS=2 violation [3.5b]: context %d, surface slot %u, query %u samples, flag not set (stamp %u, entry %u of %u); its first draw: program "
                    "%016llx, %s, %u indices%s, depth test %d write %d func %d bias %d stencil %d; draws %u, kinds %#x (1 none, 2 writer, 4 own fragment stage), pass ends "
                    "inside %u; the entry before it: %s slot %u query %u flag %s; frame %u",
                    ctx, x->slot, q, e[1], k, n, (unsigned long long)x->key, x->kinds & 2 ? "writer variant" : x->kinds & 4 ? "own fragment stage" : "no fragment stage", x->count,
                    x->ind ? " (indirect)" : "", d.depth_test, d.depth_write, d.depth_func, d.poly_offset, d.stencil_test, x->draws, x->kinds, x->ends, prev >= 0 ? "measured," : "none,",
                    prev >= 0 ? inf[prev].slot : 0, prev >= 0 ? cnt[base + (uint32_t)prev] : 0,
                    prev >= 0 ? (flag[list[(base + (uint32_t)prev) * 4 + 1] & (VKN_VIS_RING - 1)] == list[(base + (uint32_t)prev) * 4 + 1] ? "set" : "not set") : "-", x->frame);
        }
        prev = (int)k;
    }
}
// [1.2 27.11] the slot's last recording is done on the GPU: its converted timestamps against the CPU times kept for them
static void ts_check(int i, uint32_t slot) {
    const uint32_t n = g_ntsl[i][slot]; g_ntsl[i][slot] = 0;
    const vtsl *e = g_tsl[i][slot];
    if (!n || !e || !g_c[i].v) return;
    uint64_t pc = 0, pg = 0, fc = 0, fg = 0; uint32_t got = 0;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t gv = 0;
        if (vkn_vis_ts_result(g_c[i].v, slot, e[k].q, &gv) || !gv) { atomic_fetch_add_explicit(&g_vt[VT_NORES], 1, RLX); continue; }
        if (got) {
            const int cb = e[k].cpu < pc, gb = gv < pg;
            if (cb) atomic_fetch_add_explicit(&g_vt[VT_CPU_BACK], 1, RLX);
            if (gb) atomic_fetch_add_explicit(&g_vt[VT_GPU_BACK], 1, RLX);
            if (cb != gb) atomic_fetch_add_explicit(&g_vt[VT_ORDER], 1, RLX);
        } else {
            fc = e[k].cpu; fg = gv;
            if (g_tsx[i].have && g_tsx[i].gen + 1 == g_tsl_gen[i][slot]) {   // the context's previous recording was compared too
                const int cb = fc < g_tsx[i].cpu, gb = fg < g_tsx[i].gpu;
                atomic_fetch_add_explicit(&g_vt[VT_X], 1, RLX);
                if (cb) atomic_fetch_add_explicit(&g_vt[VT_X_CPU_BACK], 1, RLX);
                if (gb) atomic_fetch_add_explicit(&g_vt[VT_X_GPU_BACK], 1, RLX);
                if (cb != gb) atomic_fetch_add_explicit(&g_vt[VT_X_ORDER], 1, RLX);
            }
        }
        pc = e[k].cpu; pg = gv; got++;
    }
    if (!got) { g_tsx[i].have = 0; return; }
    atomic_fetch_add_explicit(&g_vt[VT_REC], 1, RLX); atomic_fetch_add_explicit(&g_vt[VT_STAMPS], got, RLX);
    atomic_fetch_add_explicit(&g_vt[VT_CPU_SPAN], pc >= fc ? pc - fc : 0, RLX); atomic_fetch_add_explicit(&g_vt[VT_GPU_SPAN], pg >= fg ? pg - fg : 0, RLX);
    g_tsx[i].cpu = pc; g_tsx[i].gpu = pg; g_tsx[i].gen = g_tsl_gen[i][slot]; g_tsx[i].have = 1;
}
static void ts_note(vctx *c, uint32_t q) {   // [1.2 27.11] (q < VKN_VIS_TS_MAX: the core resets no more)
    const int ci = (int)(c - g_c); if (ci < 0 || ci >= VCTX_N || c->rslot >= VKN_MT_RING || q >= VKN_VIS_TS_MAX) return;
    vtsl **t = &g_tsl[ci][c->rslot];
    if (!*t) *t = calloc(VKN_VIS_TS_MAX, sizeof **t);
    uint32_t *n = &g_ntsl[ci][c->rslot];
    if (!*t || *n >= VKN_VIS_TS_MAX) return;
    (*t)[(*n)++] = (vtsl){q, vkn_vis_cpu_ticks()};
}
static void rec_begin_on(int ctx, int vi, VkCommandBuffer cb, uint32_t slot) {
    decide();
    vctx *c = &g_c[vi];
    if (!c->v) { pthread_mutex_lock(&g_cmu); if (!c->v) c->v = vkn_vis_rec_new((uint32_t)vi); pthread_mutex_unlock(&g_cmu); if (!c->v) return; }
    if (g_scheme == 2 && slot < VKN_MT_RING) check_slot(vi, slot);   // [3.5b 26.11] before the list of this slot is written again
    if (g_tsrc == 2 && slot < VKN_MT_RING) ts_check(vi, slot);       // [1.2 27.11] (the same moment: the slot's GPU work is done)
    if (g_fold && etr_vkn_pre2_feedback && slot < VKN_MT_RING) {   // [5.4 30.11] the verdicts of the slot's last recording (its GPU work is done) before the region is used again
        uint32_t cap = 0; uint32_t *w = vkn_vis_c_words(c->v, slot, &cap);
        if (w && cap) etr_vkn_pre2_feedback(vi, w, cap, g_fold);
    }
    vkn_vis_rec_begin(c->v, cb, slot);
    if (g_fold && vkn_vis_c_begin(c->v)) { CC(C_F_ARMED); if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(ctx); }   // [2.2 27.11] the apply (compute)
    c->gen++; c->rslot = slot < VKN_MT_RING ? slot : 0; if (g_scheme == 2 && slot < VKN_MT_RING) g_ninf[vi][slot] = 0;
    if (g_tsrc == 2 && slot < VKN_MT_RING) { g_ntsl[vi][slot] = 0; g_tsl_gen[vi][slot] = c->gen; }   // [1.2 27.11]
    c->br = BR_NONE; c->segs = 0; c->q = -1; c->split = 0; c->use_q = c->use_w = 0; c->draws = c->wrote = c->wask = 0; c->cu = CU_ALWAYS; c->disp_cond = 0; c->creq = 0; c->cslot = -1;
    // [3.5 26.11] the A/B class of this recording: the frame (presents so far) modulo the classes; the profiler gets it as a tag
    c->cls = CL_NONE; c->wkind = g_wkind; c->wsmall = 0;
    if (g_ab_n) {
        const uint64_t p = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0;
        c->cls = g_ab_list[p % (uint64_t)g_ab_n];
        if (c->cls >= CL_V_STORE && c->cls <= CL_V_ONE) c->wkind = c->cls - CL_V_STORE;
        vkn_mprof_rec_tag((uint32_t)ctx, (uint32_t)c->cls);
    }
}
void etr_vkn_vis_rec_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot) {
    if (!g_inst || g_mode != VKN_NATIVE) return;
    const int i = etr_vkn_rec_ctx_index(r); if (i < 0 || i >= CTX_N) return;
    g_vidx[i] = i;
    rec_begin_on(i, i, cb, slot);
    if (etr_vkn_hiz_rec_begin) etr_vkn_hiz_rec_begin(i, i, cb, slot, etr_vkn_rec_serial ? etr_vkn_rec_serial(r) : 0);   // [5.4г]
}
void etr_vkn_vis_rec_split_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot, uint32_t tail) {
    if (!g_inst || g_mode != VKN_NATIVE) return;
    const int i = etr_vkn_rec_ctx_index(r); if (i < 0 || i >= CTX_N) return;
    const uint64_t ser = etr_vkn_rec_serial ? etr_vkn_rec_serial(r) : 0;
    if (!g_vis_split || tail >= VCTX_N) { g_vidx[i] = i; rec_begin_on(i, i, cb, slot); if (etr_vkn_hiz_rec_begin) etr_vkn_hiz_rec_begin(i, i, cb, slot, ser); return; }
    g_vidx[i] = (int)tail;
    rec_begin_on(i, (int)tail, cb, slot);
    if (etr_vkn_hiz_rec_begin) etr_vkn_hiz_rec_begin(i, (int)tail, cb, slot, ser);   // [5.4г] (the tail's own region: part A's waits for the submit)
}
static void flush_now(vctx *c, int ctx) {
    if (vkn_vis_flush(c->v)) { CC(C_FLUSH_COMP); if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(ctx); }
}
void etr_vkn_vis_rec_end(etr_vkn_rec *r) {
    if (etr_vkn_hiz_rec_end && r) etr_vkn_hiz_rec_end(etr_vkn_rec_ctx_index(r));   // [5.4г] (outside any pass: the check of a verified boundary)
    vctx *c = cx(r); if (!c) return;
    if (c->br == BR_OPEN && vkn_vis_q_active(c->v)) vkn_vis_q_end(c->v);
    vkn_vis_rec_end(c->v);   // (flushes; no compute bindings of ours or 2.5's survive vkEndCommandBuffer anyway)
}

// ---------------------------------------------------------------- the counter entries
typedef void (*fn_reset)(NVNcommandBuffer *, NVNcounterType);
typedef void (*fn_report)(NVNcommandBuffer *, NVNcounterType, NVNbufferAddress);
typedef void (*fn_value)(NVNcommandBuffer *, uint32_t, NVNbufferAddress);
typedef void (*fn_enable)(NVNcommandBuffer *, uint32_t);
typedef void (*fn_cond)(NVNcommandBuffer *, NVNconditionalRenderMode, NVNbufferAddress);
#define OLD(T, name) ((T)etr_vkn_old(name))

static void n_reset(NVNcommandBuffer *cb, NVNcounterType t) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); vctx *c = r ? cx(r) : NULL; CC(C_RESET);   // [5.15ж] (after the lookup: on the context)
    if (!c) { CNT(C_NOREC); fn_reset o = OLD(fn_reset, "nvnCommandBufferResetCounter"); if (o) o(cb, t); return; }
    if (vkn_vis_q_active(c->v)) sort_first(r);   // [3.8 26.11] (a query end goes after the held draws; nothing else is recorded here)
    if (t != NVN_COUNTER_TYPE_SAMPLES_PASSED) { CC(C_TYPE_OTHER); return; }
    if (vkn_vis_q_active(c->v)) vkn_vis_q_end(c->v);   // (counted samples before a reset are thrown away, as NVN zeroes the counter)
    c->br = BR_OPEN; c->segs = 0; c->q = -1; c->split = 0; c->qfail = 0; c->draws = c->wrote = c->wask = 0;
    c->bkey = c->bword = 0; c->bcount = c->bkinds = c->bends = c->bind = 0;   // [3.5b 26.11]
    // the guess of the bracket's kind (its address comes at the Report): the context's last bracket
    const int surf = c->last_surf;
    c->use_q = surf ? g_scheme == 1 || g_scheme == 2 : g_cpuq;
    c->use_w = surf && g_scheme >= 2 && c->cls != CL_B && c->cls != CL_B_NOSORT;   // [3.5 26.11] (classes "б" of the A/B: no writer)
    if (c->use_w) c->stamp = vkn_vis_v_stamp(&c->sdyn);
}
// [3.5b 26.11] a list entry was written: a slot listed before in this recording is superseded (the later bracket decides pred, as the
// Switch's last report of a counter decides its condition); VIS=2 keeps what the bracket was for check_slot
static void list_note(vctx *c, uint32_t slot) {
    const int ci = (int)(c - g_c); if (ci < 0 || ci >= VCTX_N) return;
    const uint32_t ent = vkn_vis_v_listed(c->v) - 1; slot %= VKN_VIS_SLOTS;
    if (!g_seen[ci]) g_seen[ci] = calloc(VKN_VIS_SLOTS, sizeof *g_seen[ci]);
    vseen *sv = g_seen[ci] ? &g_seen[ci][slot] : NULL;
    if (sv) {
        if (sv->gen == c->gen) { CC(C_V_DUP); if (vkn_vis_v_supersede(c->v, sv->ent)) CC(C_V_DUP_LATE); }
        sv->gen = c->gen; sv->ent = ent;
    }
    if (g_scheme != 2 || c->rslot >= VKN_MT_RING || ent >= VKN_VIS_LIST_MAX) return;
    vinfo **t = &g_inf[ci][c->rslot];
    if (!*t) *t = calloc(VKN_VIS_LIST_MAX, sizeof **t);
    if (!*t) return;
    vinfo *x = &(*t)[ent];
    x->slot = slot; x->key = c->bkey; x->word = c->bword; x->count = c->bcount; x->kinds = c->bkinds; x->ends = c->bends; x->draws = (uint32_t)c->draws; x->ind = c->bind;
    x->frame = etr_vkn_frame_presents ? (uint32_t)etr_vkn_frame_presents() : 0;
    g_ninf[ci][c->rslot] = ent + 1;
}
// [1.2 27.11] DM_VK_NATIVE_TS=1: {value, CPU time in NVN ticks} into the report now (pool memory; the engine reads it after its fence)
static void ts_cpu(uint64_t a, uint64_t value) {
    if (!a || (a & 7) || !vkn_pool_find((const void *)(uintptr_t)a, 16)) { CNT(C_UNMAPPED); return; }
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)a; p[0] = value; p[1] = vkn_vis_cpu_ticks();
    CNT(C_TS_CPU);
}
static void report_ts(vctx *c, uint64_t a, uint64_t value) {
    if (g_tsrc == 1) { ts_cpu(a, value); return; }
    VkBuffer b; uint64_t off;
    if ((a & 7) || resolve(a, 16, &b, &off)) { cpu_words(a, value, 0, 2); return; }
    if (g_ts) { const int q = vkn_vis_put_ts_q(c->v, b, off, value); if (q >= 0) { CC(C_TS); if (g_tsrc == 2) ts_note(c, (uint32_t)q); return; } }
    if (g_ts) CC(C_TS_FAIL);
    vkn_vis_put_words(c->v, b, off, (uint32_t)value, (uint32_t)(value >> 32));
    vkn_vis_put_words(c->v, b, off + 8, 0, 0);
}
void etr_vkn_vbr_bracket(uint32_t stamp, int slot, int one) __attribute__((weak));   // [5.20 V1 2.12] hle_etr_vkn_vbr.c
static void n_report(NVNcommandBuffer *cb, NVNcounterType t, NVNbufferAddress a) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); vctx *c = r ? cx(r) : NULL; CC(C_REPORT);   // [5.15ж] (after the lookup: on the context)
    if (!c) { CNT(C_NOREC); fn_report o = OLD(fn_report, "nvnCommandBufferReportCounter"); if (o) o(cb, t, a); return; }
    const int ts = t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP;
    if (ts ? g_tsrc != 1 : vkn_vis_q_active(c->v)) sort_first(r);   // [3.8 26.11] a stamp / a query end ([1.2 27.11] a CPU stamp records nothing)
    if (ts) { report_ts(c, a, 0); return; }
    if (t != NVN_COUNTER_TYPE_SAMPLES_PASSED) { CC(C_TYPE_OTHER); gpu_words(c, a, 0, 0); return; }
    const int slot = surf_slot(a), surf = slot >= 0, open = c->br == BR_OPEN;
    CC(surf ? C_SURF : C_OTHER);
    if (open && surf != c->last_surf) CC(surf ? C_MISS_SURF : C_MISS_OTHER);
    if (open) c->last_surf = surf;
    int q = -1;
    if (vkn_vis_q_active(c->v)) q = vkn_vis_q_end(c->v);
    const int single = open && c->segs == 1 && !c->split && !c->qfail && q >= 0;
    c->br = BR_CLOSED;
    if (surf && g_scheme == 0) { CC(C_SURF_B); return; }   // "б": nobody reads it (the conditions are not applied)
    if (surf && g_scheme >= 2) {   // "в": the fold decides pred[slot]
        const int known = open && c->use_w && c->wrote == c->draws;   // (no draw: known, nothing passed -> hidden, as "а" gives 0)
        int listed = 0;
        if (open && c->use_w) {
            if (!vkn_vis_v_list(c->v, (uint32_t)slot, c->stamp, known, g_scheme == 2 && single ? c->q : -1)) { CC(C_V_LIST); CC(known ? C_V_KNOWN : C_V_UNKNOWN); listed = 1; }
            else CC(C_V_FULL);
            if (etr_vkn_vbr_bracket) etr_vkn_vbr_bracket(c->stamp, slot, known && c->draws == 1);   // [5.20 V1 2.12] the stamp map: the id's stamp -> this slot
        } else if (!vkn_vis_v_list(c->v, (uint32_t)slot, 0, 0, -1)) { CC(C_V_LIST); CC(c->cls == CL_B || c->cls == CL_B_NOSORT ? C_AB_B : C_V_UNKNOWN); listed = 1; }   // not flagged (a wrong guess / A/B "б"): visible
        else CC(C_V_FULL);
        if (listed) list_note(c, (uint32_t)slot);
        return;
    }
    // "а" surfaces, views and CPU-read counters: the count of the bracket's query at the address (64 bits), or a value we know
    if (!surf && !g_cpuq) { cpu_words(a, g_qvis, 0, 1); return; }
    VkBuffer b; uint64_t off;
    if ((a & 7) || resolve(a, 8, &b, &off)) { CC(C_UNMAPPED); cpu_words(a, g_qvis, 0, 1); return; }
    if (!open) { CC(C_NORESET); vkn_vis_put_words(c->v, b, off, (uint32_t)g_qvis, 0); return; }
    if (c->qfail) CC(C_NOROOM);                                                            // no reset query left (the slot grows)
    else if (c->use_q && c->segs == 0) { CC(C_ZERO); vkn_vis_put_words(c->v, b, off, 0, 0); return; }   // no draw since the reset
    else if (single) { CC(C_Q_PUT); vkn_vis_put_occ(c->v, c->q, b, off); return; }
    else CC(c->use_q ? C_SPLIT : C_NOQ);                                                   // split by a pass end / not measured (a wrong guess)
    vkn_vis_put_words(c->v, b, off, (uint32_t)g_qvis, 0);
}
static void n_value(NVNcommandBuffer *cb, uint32_t v, NVNbufferAddress a) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); vctx *c = r ? cx(r) : NULL; CC(C_VALUE);   // [5.15ж] (after the lookup: on the context)
    if (!c) { CNT(C_NOREC); fn_value o = OLD(fn_value, "nvnCommandBufferReportValue"); if (o) o(cb, v, a); return; }
    if (g_tsrc != 1) sort_first(r);   // [1.2 27.11] (a CPU stamp records nothing: the held draws stay held)
    report_ts(c, a, v);
}
static void cond_off(vctx *c) { c->cu = CU_ALWAYS; c->creq = 0; if (vkn_vis_cond_open(c->v)) vkn_vis_cond_end(c->v); }
static void n_enable(NVNcommandBuffer *cb, uint32_t en) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); vctx *c = r ? cx(r) : NULL; CC(C_ENABLE);   // [5.15ж] (after the lookup: on the context)
    if (!c) { CNT(C_NOREC); fn_enable o = OLD(fn_enable, "nvnCommandBufferSetRenderEnable"); if (o) o(cb, en); return; }
    if (vkn_vis_cond_open(c->v)) sort_first(r);   // [3.8 26.11] (a conditional block end)
    cond_off(c);
    if (!(en & 0xff)) c->cu = CU_NEVER;   // (NVNboolean: the low byte)
}
static void n_cond(NVNcommandBuffer *cb, NVNconditionalRenderMode m, NVNbufferAddress a) {
    etr_vkn_rec *r = etr_vkn_rec_cur(cb); vctx *c = r ? cx(r) : NULL; CC(C_COND);   // [5.15ж] (after the lookup: on the context)
    if (!c) { CNT(C_NOREC); fn_cond o = OLD(fn_cond, "nvnCommandBufferSetRenderEnableConditional"); if (o) o(cb, m, a); return; }
    if (vkn_vis_cond_open(c->v)) sort_first(r);   // [3.8 26.11]
    cond_off(c);
    if (m != NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_EQUAL && m != NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL) { CC(C_COND_MODE); return; }
    const int slot = surf_slot(a), inv = m == NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_EQUAL;
    c->cslot = slot; c->creq = 1;
    if (slot >= 0 && g_scheme == 0) { CC(C_COND_ALWAYS); return; }
    if (slot >= 0 && g_scheme >= 2 && (c->cls == CL_B || c->cls == CL_B_NOSORT)) { CC(C_COND_AB); return; }   // [3.5 26.11] A/B "б": the shading draws everything
    // [2.2 27.11] (before the extension check: "в" without it is applied by the counter / the merged VS; a block that cannot begin draws)
    if (slot >= 0 && g_scheme >= 2) { c->cu = CU_COND; c->cbuf = vkn_vis_pred_buffer(); c->coff = (uint64_t)slot * 4; c->cinv = inv; CC(C_COND_V); return; }
    if (!g_cond) { CC(C_COND_NOEXT); return; }
    if (slot < 0 && !g_cpuq) { CC(C_COND_ALWAYS); return; }   // (its report was written "visible")
    VkBuffer b; uint64_t off;
    if ((a & 7) || resolve(a, 32, &b, &off) || !vkn_pool_cond_usage()) { CC(C_COND_NOPOOL); return; }
    // the pair: NVN compares the counters at +0 and +16; the engine leaves +16 at 0 (GAMEPATCH 2.3), so the predicate is the low word
    // of +0. A non-zero +16 cannot be expressed with one predicate: draw (counted).
    if (*(const volatile uint64_t *)(uintptr_t)(a + 16)) { CC(C_COND_PAIR); return; }
    if (vkn_vis_pending_at(c->v, b, off)) {   // reported in this very recording (the view pass): its result must land first
        if (etr_vkn_rec_outside_pass_why) etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_VIS); else etr_vkn_rec_outside_pass(r);   // [4.2] (the census names it)
        flush_now(c, etr_vkn_rec_ctx_index(r)); CC(C_COND_FLUSH);
    }
    c->cu = CU_COND; c->cbuf = b; c->coff = off; c->cinv = inv; CC(C_COND_A);
}

// [С4/1 fast30] the condition in force on context ctx for the draw being resolved: 0 none, 1 render disabled, 2 a condition our scheme
// applies (*slot = its surface slot, -1 = another address), 3 a condition we do not apply ("б" surface / no extension / not a pool)
int etr_vkn_vis_ctx_cond(int ctx, int *slot);
int etr_vkn_vis_ctx_cond(int ctx, int *slot) {
    *slot = -1;
    const int vi = vidx(ctx);
    if (vi < 0 || !g_c[vi].v) return 0;
    const vctx *c = &g_c[vi];
    if (c->cu == CU_NEVER) return 1;
    *slot = c->cslot;
    return c->cu == CU_COND ? 2 : c->creq ? 3 : 0;
}
// ---------------------------------------------------------------- package 2.3 / 2.5 interface
int etr_vkn_vis_draw_begin(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c) return 0;
    CC(C_DRAWS);
    if (c->cu == CU_NEVER) { CC(C_DRAW_SKIP); return 1; }
    if (c->cu == CU_COND) { if (!vkn_vis_cond_begin(c->v, c->cbuf, c->coff, c->cinv, 1)) CC(C_DRAW_COND); }
    else if (vkn_vis_cond_open(c->v)) vkn_vis_cond_end(c->v);
    if (c->br == BR_OPEN) {
        c->draws++;
        if (g_scheme == 2 && etr_vkn_draw_cur) {   // [3.5b 26.11] ([5.15ж] ==: only list_note at scheme 2 reads it)
            uint64_t key = 0; int kind = 0, ind = 0; uint32_t n = 0; const int ci = etr_vkn_rec_ctx_index(r);
            etr_vkn_draw_cur(ci, &key, &kind, &n, &ind);
            if (c->draws == 1) { c->bkey = key; c->bcount = n; c->bind = (uint32_t)ind; const vkn_pso_key *pk = etr_vkn_state_key ? etr_vkn_state_key(ci) : NULL; c->bword = pk ? pk->word : 0; }
            c->bkinds |= 1u << (kind & 3);
        }
        if (c->wask) c->wask = 0; else if (c->use_w) CC(C_W_NO);   // a draw of a flagged bracket nobody asked the writer for
        if (c->use_q && !vkn_vis_q_active(c->v) && !c->qfail && etr_vkn_fsprog_yield) etr_vkn_fsprog_yield(etr_vkn_rec_ctx_index(r));   // [5.20 V0 1.12] (one occlusion query at a time)
        if (c->use_q && !vkn_vis_q_active(c->v) && !c->qfail) { const int q = vkn_vis_q_begin(c->v); if (q >= 0) { c->segs++; c->q = q; } else c->qfail = 1; }
    }
    return 0;
}
void etr_vkn_vis_draw_end(etr_vkn_rec *r) { (void)r; }
// [3.8 26.11] etr_vkn_vis_draw_begin would record nothing for the coming draw: no condition in force, no conditional block open, no query
// active or to begin (the sort may then hold the draw and record it later in the same pass; the bracket's counters move at draw_begin)
int etr_vkn_vis_draw_plain(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c) return 1;
    if (c->cu != CU_ALWAYS || vkn_vis_cond_open(c->v) || vkn_vis_q_active(c->v)) return 0;
    return !(c->br == BR_OPEN && c->use_q && !c->qfail);
}
// [3.6б-2] hle_etr_vkn_merge.h: a draw whose only visibility work is a "в" predicate condition (no query, no open bracket) - the merge carries
// the condition in its record (*cw = (pred slot + 1) | inverted << 31) and the merged VS reads the predicate; taken: the draw is counted as a
// conditional draw, an open block of an earlier draw ends now (the merged run is recorded after it, outside any block)
int etr_vkn_vis_draw_cond(etr_vkn_rec *r, uint32_t *cw);
void etr_vkn_vis_draw_cond_taken(etr_vkn_rec *r);
int etr_vkn_vis_draw_cond(etr_vkn_rec *r, uint32_t *cw) {
    vctx *c = cx(r); if (!c || !cw) return 0;
    if (c->cu != CU_COND || g_scheme < 2 || !c->cbuf || c->cbuf != vkn_vis_pred_buffer() || (c->coff & 3) || c->coff / 4 >= VKN_VIS_SLOTS || vkn_vis_q_active(c->v) || c->br == BR_OPEN) return 0;
    *cw = (uint32_t)(c->coff / 4 + 1) | (c->cinv ? 1u << 31 : 0u);
    return 1;
}
void etr_vkn_vis_draw_cond_taken(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c) return;
    CC(C_DRAWS); CC(C_DRAW_COND); CC(C_DRAW_MCOND);
    if (vkn_vis_cond_open(c->v)) vkn_vis_cond_end(c->v);
}
// [2.2 27.11] the counter (hle_etr_vkn_vis.h): the draw path and the merge's runs
int etr_vkn_vis_fold_mode(int ctx) { const int vi = vidx(ctx); return g_fold && vi >= 0 && g_c[vi].v && vkn_vis_rec_cb(g_c[vi].v) ? g_fold : 0; }
int etr_vkn_vis_fold_armed(int ctx) { const int vi = vidx(ctx); return etr_vkn_vis_fold_mode(ctx) && vkn_vis_c_armed(g_c[vi].v); }
int etr_vkn_vis_draw_fold(etr_vkn_rec *r, uint32_t *cw) {
    vctx *c = cx(r); if (!c || !cw || !g_fold) return 0;
    if (c->cu != CU_COND || g_scheme < 2 || !c->cbuf || c->cbuf != vkn_vis_pred_buffer() || (c->coff & 3) || c->coff / 4 >= VKN_VIS_SLOTS || vkn_vis_q_active(c->v) || c->br == BR_OPEN) return 0;
    *cw = (uint32_t)(c->coff / 4 + 1) | (c->cinv ? 1u << 31 : 0u);
    CC(C_F_ASK);
    return g_fold;
}
void etr_vkn_vis_draw_fold_taken(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c) return;
    CC(C_DRAWS); CC(C_DRAW_COND);
    if (vkn_vis_cond_open(c->v)) vkn_vis_cond_end(c->v);   // (an earlier draw's block: this one is not under it)
}
int etr_vkn_vis_fold_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    const int vi = vidx(ctx);
    if (!etr_vkn_vis_fold_mode(ctx)) return -1;
    if (vkn_vis_c_take(g_c[vi].v, n, buf, off, cmd, first)) { CNT(C_F_NOREC); return -1; }
    return 0;
}
void etr_vkn_vis_fold_cond(int ctx, uint32_t rec, uint32_t cw, uint64_t src) { const int vi = vidx(ctx); if (etr_vkn_vis_fold_mode(ctx)) vkn_vis_c_cond(g_c[vi].v, rec, cw, src); }
int etr_vkn_vis_fold_run(int ctx, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n) { const int vi = vidx(ctx); return etr_vkn_vis_fold_mode(ctx) ? vkn_vis_c_draw_run(g_c[vi].v, cb, buf, off, n) : -1; }   // [5.4б]
void etr_vkn_vis_fold_tag(int ctx, uint32_t rec, uint32_t tag) { const int vi = vidx(ctx); if (tag && etr_vkn_vis_fold_mode(ctx)) vkn_vis_c_tag(g_c[vi].v, rec, tag); }   // [5.4 30.11]
void etr_vkn_vis_cond_close(int ctx) { const int vi = vidx(ctx); if (vi >= 0 && g_c[vi].v && vkn_vis_rec_cb(g_c[vi].v) && vkn_vis_cond_open(g_c[vi].v)) vkn_vis_cond_end(g_c[vi].v); }
int etr_vkn_vis_cond_opened(int ctx) { const int vi = vidx(ctx); return vi >= 0 && g_c[vi].v && vkn_vis_rec_cb(g_c[vi].v) && vkn_vis_cond_open(g_c[vi].v); }   // [5.16 30.11]
int etr_vkn_vis_q_busy(int ctx) { const int vi = vidx(ctx); return vi >= 0 && g_c[vi].v && vkn_vis_rec_cb(g_c[vi].v) && vkn_vis_q_active(g_c[vi].v); }
uint64_t etr_vkn_vis_fold_src(VkBuffer b, VkDeviceSize off) { const uint64_t a = vkn_vis_c_addr(b); if (!a) CNT(C_F_NOSRC); return a ? a + off : 0; }
void etr_vkn_vis_fold_note(int kind, uint32_t n) {
    static const int k[ETR_VIS_F_N] = {C_F_ONE, C_F_IND, C_F_RUN, C_F_RUNREC, C_F_RUNNO, C_F_BACK};
    if (kind >= 0 && kind < ETR_VIS_F_N) VKN_PCNT_ADD(c_, k[kind], n);
}
int etr_vkn_vis_writer_would(etr_vkn_rec *r) { vctx *c = cx(r); return c && c->br == BR_OPEN && c->use_w; }
int etr_vkn_vis_writer_get(etr_vkn_rec *r, uint32_t set_index, etr_vkn_vis_writer *w) {
    vctx *c = cx(r); if (!c || !w) return 0;
    CC(C_W_ASK);
    if (c->br != BR_OPEN || !c->use_w) return 0;
    if (c->wsmall) { c->wsmall = 0; c->wask = 1; CC(C_W_SMALL); return 0; }   // [3.5 26.11] DM_VK_NATIVE_VIS_WMIN: no writer, the bracket stays unknown
    int k = c->wkind;
    w->fs = vkn_vis_v_module_kind(set_index, k);
    if (!w->fs && k != VKN_VIS_W_STORE) { k = VKN_VIS_W_STORE; w->fs = vkn_vis_v_module_kind(set_index, k); }
    w->dsl = vkn_vis_v_dsl(); w->set = vkn_vis_v_set(); w->dyn = c->sdyn; w->variant = (uint8_t)(1 + k); w->stamp = c->stamp;   // [3.6б] (the stamp too)
    w->pc = g_wpc != 0; if (g_wpc == 1) w->dyn = 0;   // [5.13 30.11] the stamp in push constants; at =1 one set for every bracket
    if (!w->fs || !w->dsl || !w->set) return 0;
    c->wask = 1; CC(C_W_YES); CC(C_W_KIND0 + k);
    return 1;
}
// [3.8 26.11] the A/B class "б unsorted" of the context's recording: the sort leaves its draws in place (DM_VK_NATIVE_VIS_AB bit 5)
int etr_vkn_vis_sort_off(int ctx) { const int vi = vidx(ctx); return vi >= 0 && g_c[vi].v && g_c[vi].cls == CL_B_NOSORT; }
void etr_vkn_vis_draw_size(etr_vkn_rec *r, int count, int indirect) {   // [3.5 26.11]
    vctx *c = cx(r); if (!c) return;
    c->wsmall = g_wmin > 0 && !indirect && count < g_wmin && c->br == BR_OPEN && c->use_w;
}
void etr_vkn_vis_writer_done(etr_vkn_rec *r, int written) {
    vctx *c = cx(r); if (!c || c->br != BR_OPEN) return;
    CC(C_W_DONE);
    if (written) c->wrote++;
    c->wask = 1;   // (asked for the coming draw either way)
}
int etr_vkn_vis_dispatch_begin(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c) return 0;
    CC(C_DISP);
    if (!g_disp) return 0;
    if (c->cu == CU_NEVER) { CC(C_DISP_SKIP); return 1; }
    if (c->cu == CU_COND && !vkn_vis_cond_begin(c->v, c->cbuf, c->coff, c->cinv, 0)) { c->disp_cond = 1; CC(C_DISP_COND); }
    return 0;
}
void etr_vkn_vis_dispatch_end(etr_vkn_rec *r) {
    vctx *c = cx(r); if (!c || !c->disp_cond) return;
    vkn_vis_cond_end(c->v); c->disp_cond = 0;
}

// ---------------------------------------------------------------- mode 2: counting wrappers (DM_VK_NATIVE_VISCHECK=1)
static void *o_rep, *o_cond;
static _Atomic uint64_t c_m2_surf, c_m2_other, c_m2_unres, c_m2_cond_surf, c_m2_cond_other, c_m2_pair, c_m2_slot_max;
static void w_report(NVNcommandBuffer *cb, NVNcounterType t, NVNbufferAddress a) {
    if (o_rep) ((fn_report)o_rep)(cb, t, a);
    if (t != NVN_COUNTER_TYPE_SAMPLES_PASSED) return;
    const int s = surf_slot(a); VkBuffer b; uint64_t off;
    atomic_fetch_add_explicit(s >= 0 ? &c_m2_surf : &c_m2_other, 1, RLX);
    if (resolve(a, 8, &b, &off)) atomic_fetch_add_explicit(&c_m2_unres, 1, RLX);
    for (uint64_t m = atomic_load(&c_m2_slot_max); s >= 0 && (uint64_t)s > m && !atomic_compare_exchange_weak(&c_m2_slot_max, &m, (uint64_t)s);) {}
}
static void w_cond(NVNcommandBuffer *cb, NVNconditionalRenderMode m, NVNbufferAddress a) {
    if (o_cond) ((fn_cond)o_cond)(cb, m, a);
    atomic_fetch_add_explicit(surf_slot(a) >= 0 ? &c_m2_cond_surf : &c_m2_cond_other, 1, RLX);
    if (a && !(a & 7) && vkn_pool_find((const void *)(uintptr_t)a, 32) && *(const volatile uint64_t *)(uintptr_t)(a + 16)) atomic_fetch_add_explicit(&c_m2_pair, 1, RLX);
}

// ---------------------------------------------------------------- install / census
static const struct { const char *name; void *fn; } k_nat[] = {
    {"nvnCommandBufferReportCounter", (void *)n_report}, {"nvnCommandBufferReportValue", (void *)n_value}, {"nvnCommandBufferResetCounter", (void *)n_reset},
    {"nvnCommandBufferSetRenderEnable", (void *)n_enable}, {"nvnCommandBufferSetRenderEnableConditional", (void *)n_cond}};
void *etr_vkn_vis_native_fn(const char *name) { for (unsigned i = 0; i < sizeof k_nat / sizeof *k_nat; i++) if (!strcmp(k_nat[i].name, name)) return k_nat[i].fn; return NULL; }
void etr_vkn_vis_install(const void *main_base, uint64_t main_size) {
    if (g_inst) return;
    g_mode = etr_vkn_mode(); g_base = main_base; g_size = main_size;
    if (g_mode != VKN_NATIVE && g_mode != VKN_ALONGSIDE) return;
    if (g_base && g_size < SURF_GLOBAL + 8) { LOG(RED "[vkn] vis: main image too small (not this build): package 2.6 off"); return; }
    const char *e = getenv("DM_VK_NATIVE_VIS");
    g_env_vis = e && *e ? env_int("DM_VK_NATIVE_VIS", -1) : -1;
    if (g_env_vis > 3 || (e && *e && g_env_vis < 0)) { LOG(RED "[vkn] DM_VK_NATIVE_VIS=%s: not 0 / 1 / 2 / 3, the GPU-class default is used", e); g_env_vis = -1; }
    e = getenv("DM_VK_NATIVE_VIS_CPUQ"); g_env_cpuq = e && *e ? env_int("DM_VK_NATIVE_VIS_CPUQ", 1) : -1;
    e = getenv("DM_VK_NATIVE_VIS_TS"); g_env_ts = e && *e ? env_int("DM_VK_NATIVE_VIS_TS", 1) : -1;
    e = getenv("DM_VK_NATIVE_TS"); g_env_tsrc = e && *e ? env_int("DM_VK_NATIVE_TS", 1) : -1;   // [1.2 27.11]
    if (g_env_tsrc > 2 || (e && *e && g_env_tsrc < 0)) { LOG(RED "[vkn] DM_VK_NATIVE_TS=%s: not 0 / 1 / 2, the default is used", e); g_env_tsrc = -1; }
    g_disp = env_int("DM_VK_NATIVE_VIS_DISP", 1) != 0;
    g_opsvis = env_int("DM_VK_NATIVE_OPS_VIS", 0) == 1;
    { const char *q = getenv("DM_VK_NATIVE_QVIS"); if (q && *q) g_qvis = strtoull(q, NULL, 0); if (!g_qvis) g_qvis = 1; }
    g_check = env_int("DM_VK_NATIVE_VISCHECK", 0);
    g_env_w = env_int("DM_VK_NATIVE_VIS_W", 0); if (g_env_w < 0 || g_env_w >= VKN_VIS_W_KINDS) g_env_w = 0;   // [3.5 26.11]
    g_wmin = env_int("DM_VK_NATIVE_VIS_WMIN", 0); if (g_wmin < 0) g_wmin = 0;
    g_ab = env_int("DM_VK_NATIVE_VIS_AB", 0) & (((1 << CL_N) - 1) & ~1);
    g_env_fold = env_int("DM_VK_NATIVE_VIS_FOLD", 1); if (g_env_fold < 0 || g_env_fold > 2) { LOG(RED "[vkn] DM_VK_NATIVE_VIS_FOLD=%d: not 0 / 1 / 2, 1 is used", g_env_fold); g_env_fold = 1; }   // [2.2 27.11]
    g_env_cnt = env_int("DM_VK_NATIVE_RUNS_CNT", 1); if (g_env_cnt < 0 || g_env_cnt > 2) { LOG(RED "[vkn] DM_VK_NATIVE_RUNS_CNT=%d: not 0 / 1 / 2, 1 is used", g_env_cnt); g_env_cnt = 1; }   // [5.4б 30.11]
    g_vis_split = env_int("DM_VK_NATIVE_VIS_SPLIT", 1) != 0;   // [fast40]
    g_env_cached = env_int("DM_VK_NATIVE_VIS_CACHED", 1) != 0;   // [5.15е 1.12]
    g_env_wpc = env_int("DM_VK_NATIVE_VIS_WPC", 1); if (g_env_wpc < 0 || g_env_wpc > 2) { LOG(RED "[vkn] DM_VK_NATIVE_VIS_WPC=%d: not 0 / 1 / 2, 1 is used", g_env_wpc); g_env_wpc = 1; }   // [5.13 30.11]
    int bad = 0, n = 0;
    if (g_mode == VKN_NATIVE) {
        for (unsigned i = 0; i < sizeof k_nat / sizeof *k_nat; i++) { bad |= etr_vkn_native(k_nat[i].name, k_nat[i].fn) != 0; n++; }
        vkn_rp_set_end_hook(pass_end_hook);
    } else if (g_check) {
        bad |= etr_vkn_alongside("nvnCommandBufferReportCounter", (void *)w_report, &o_rep) != 0;
        bad |= etr_vkn_alongside("nvnCommandBufferSetRenderEnableConditional", (void *)w_cond, &o_cond) != 0; n = 2;
    }
    g_inst = 1;
    LOG("%s[vkn] vis (package 2.6): %d entries %s; DM_VK_NATIVE_VIS=%s (decided at the first recording), CPUQ=%s, VIS_TS=%s, DISP=%d, [1.2] DM_VK_NATIVE_TS=%s%s",
        bad ? RED : "", n, g_mode == VKN_NATIVE ? "native (ResetCounter, ReportCounter, ReportValue, SetRenderEnable(Conditional))" : g_check ? "counted next to the old path (DM_VK_NATIVE_VISCHECK=1)" : "untouched",
        g_env_vis < 0 ? "GPU-class default" : (const char *[]){"0", "1", "2", "3"}[g_env_vis], g_env_cpuq < 0 ? "default" : g_env_cpuq ? "1" : "0",
        g_env_ts < 0 ? "default" : g_env_ts ? "1" : "0", g_disp, g_env_tsrc < 0 ? "default" : (const char *[]){"0", "1", "2"}[g_env_tsrc], g_opsvis ? "; DM_VK_NATIVE_OPS_VIS=1: the old \"б\" bisect of package 2.5" : "");
}
void etr_vkn_vis_census(void) {
    if (!g_inst) return;
    static uint64_t last;
    uint64_t sum = 0; for (int k = 0; k < C_N; k++) sum += CGET(k);
    sum += atomic_load(&c_m2_surf) + atomic_load(&c_m2_other) + atomic_load(&c_m2_cond_surf) + atomic_load(&c_m2_cond_other);
    if (sum == last) return;
    last = sum;
    if (g_mode == VKN_ALONGSIDE) {
        const uint64_t base = surf_base();
        LOG("%s[vkn] vis (mode 2, counted): surface reports %llu (highest slot %llu), other reports %llu, not in our pools %llu; conditions on surfaces %llu, "
            "on others %llu, with a non-zero second word %llu; surface array main+%#x -> %#llx",
            atomic_load(&c_m2_unres) || atomic_load(&c_m2_pair) ? RED : "", (unsigned long long)atomic_load(&c_m2_surf), (unsigned long long)atomic_load(&c_m2_slot_max),
            (unsigned long long)atomic_load(&c_m2_other), (unsigned long long)atomic_load(&c_m2_unres), (unsigned long long)atomic_load(&c_m2_cond_surf),
            (unsigned long long)atomic_load(&c_m2_cond_other), (unsigned long long)atomic_load(&c_m2_pair), SURF_GLOBAL, (unsigned long long)base);
        return;
    }
#define V(k) (unsigned long long)CGET(k)
    const int red = CGET(C_UNMAPPED) || CGET(C_COND_PAIR) || CGET(C_COND_NOPOOL) || CGET(C_COND_MODE) || CGET(C_TYPE_OTHER);
    LOG("%s[vkn] vis since start (scheme %d): resets %llu, reports %llu (surfaces %llu, others %llu; guess missed %llu / %llu), values %llu (timestamps %llu, without %llu); "
        "results: query %llu, zero %llu, \"visible\" for a split / no reset query left / not measured %llu / %llu / %llu, without a reset %llu, \"б\" surfaces not measured %llu, written by the CPU %llu, "
        "not in our pools %llu; conditions %llu (\"а\" %llu, \"в\" %llu, always %llu, no extension %llu, second word set %llu, not a pool %llu, flushed first %llu), "
        "enables %llu; draws %llu (skipped %llu, under a condition %llu), dispatches %llu (skipped %llu, conditional %llu); no recorder %llu; other counter types %llu",
        red ? RED : "", g_scheme, V(C_RESET), V(C_REPORT), V(C_SURF), V(C_OTHER), V(C_MISS_SURF), V(C_MISS_OTHER), V(C_VALUE), V(C_TS), V(C_TS_FAIL), V(C_Q_PUT), V(C_ZERO),
        V(C_SPLIT), V(C_NOROOM), V(C_NOQ), V(C_NORESET), V(C_SURF_B), V(C_CPUW), V(C_UNMAPPED), V(C_COND), V(C_COND_A), V(C_COND_V), V(C_COND_ALWAYS), V(C_COND_NOEXT), V(C_COND_PAIR),
        V(C_COND_NOPOOL), V(C_COND_FLUSH), V(C_ENABLE), V(C_DRAWS), V(C_DRAW_SKIP), V(C_DRAW_COND), V(C_DISP), V(C_DISP_SKIP), V(C_DISP_COND), V(C_NOREC), V(C_TYPE_OTHER));
    vkn_vis_stats s; vkn_vis_stats_get(&s);
    LOG("[vkn] vis core: queries begun %llu (no room %llu, chunks grown %llu), resets %llu, copies %llu in %llu commands, fills %llu, timestamps %llu (no room %llu, "
        "conversion passes %llu), flushes %llu (barriers %llu), conditional blocks %llu (kept for the next draw %llu, no extension %llu), ended by a pass end: queries %llu / blocks %llu; "
        "pending list full %llu",
        (unsigned long long)s.q_begun, (unsigned long long)s.q_noroom, (unsigned long long)s.q_grown, (unsigned long long)s.resets, (unsigned long long)s.copies,
        (unsigned long long)s.copy_runs, (unsigned long long)s.fills, (unsigned long long)s.ts, (unsigned long long)s.ts_noroom, (unsigned long long)s.ts_dispatches,
        (unsigned long long)s.flushes, (unsigned long long)s.flush_barriers, (unsigned long long)s.cond_begins, (unsigned long long)s.cond_kept, (unsigned long long)s.cond_noext,
        (unsigned long long)s.pass_end_q, (unsigned long long)s.pass_end_cond, (unsigned long long)s.pend_full);
    {   // [1.2 27.11]
        uint64_t t[VT_N]; for (int k = 0; k < VT_N; k++) t[k] = atomic_load(&g_vt[k]);
        const double us = 625.0 / 384.0 / 1000.0;   // (an NVN tick in microseconds)
        const int bad = g_tsrc == 2 && (t[VT_CPU_BACK] || t[VT_GPU_BACK] || t[VT_ORDER] || t[VT_X_CPU_BACK] || t[VT_X_GPU_BACK] || t[VT_X_ORDER]);
        LOG("%s[vkn] vis timestamps [1.2]: DM_VK_NATIVE_TS=%d (%s); from the CPU %llu, on the GPU %llu (no room %llu), conversion passes %llu",
            bad ? RED : "", g_tsrc, g_tsrc_why, V(C_TS_CPU), V(C_TS), V(C_TS_FAIL), (unsigned long long)s.ts_dispatches);
        if (g_tsrc == 2)
            LOG("%s[vkn] vis timestamps [1.2] check (DM_VK_NATIVE_TS=2, each recording when its slot comes round): recordings %llu (stamps %llu, without a GPU "
                "result %llu); inside a recording backwards CPU %llu / GPU %llu, order differs %llu; between consecutive recordings of a context %llu: "
                "backwards CPU %llu / GPU %llu, order differs %llu; first-to-last span a recording CPU %.1f us, GPU %.1f us",
                bad ? RED : "", (unsigned long long)t[VT_REC], (unsigned long long)t[VT_STAMPS], (unsigned long long)t[VT_NORES], (unsigned long long)t[VT_CPU_BACK],
                (unsigned long long)t[VT_GPU_BACK], (unsigned long long)t[VT_ORDER], (unsigned long long)t[VT_X], (unsigned long long)t[VT_X_CPU_BACK],
                (unsigned long long)t[VT_X_GPU_BACK], (unsigned long long)t[VT_X_ORDER], t[VT_REC] ? (double)t[VT_CPU_SPAN] * us / (double)t[VT_REC] : 0.0,
                t[VT_REC] ? (double)t[VT_GPU_SPAN] * us / (double)t[VT_REC] : 0.0);
    }
    if (g_scheme >= 2 && g_fold) {   // [2.2 27.11]
        vkn_vis_cst q; memset(&q, 0, sizeof q); const int have = !vkn_vis_c_gpu(&q);
        LOG("%s[vkn] vis fold [2.2] (DM_VK_NATIVE_VIS_FOLD=%d): recordings armed %llu (dispatches %llu, regions grown %llu, disarmed after a quiet stretch %llu, made failed %llu); "
            "draws asked %llu: drawn from a record %llu (indirect, copied from the engine's record %llu; no device address %llu), no record %llu (not armed %llu, full %llu); "
            "merged runs %llu (records %llu with a condition, runs without a record %llu), single draws of a run %llu; GPU: visible %u, HIDDEN (instanceCount 0) %u, copies %u; "
            "[5.1] indices visible %llu, hidden %llu (hidden %.1f %% of the indices)%s",
            have && (q.mismatch || q.stale) ? RED : "", g_fold, V(C_F_ARMED), (unsigned long long)s.c_disp, (unsigned long long)s.c_grown, (unsigned long long)s.c_disarm,
            (unsigned long long)s.c_made_fail, V(C_F_ASK), V(C_F_ONE), V(C_F_IND), V(C_F_NOSRC), V(C_F_NOREC), (unsigned long long)s.c_noarm, (unsigned long long)s.c_full,
            V(C_F_RUN), V(C_F_RUNREC), V(C_F_RUNNO), V(C_F_BACK), q.vis, q.hidden, q.copied, (unsigned long long)q.vis_idx, (unsigned long long)q.hid_idx,
            q.vis_idx + q.hid_idx ? 100.0 * (double)q.hid_idx / (double)(q.vis_idx + q.hid_idx) : 0.0, "");
        if (g_fold == 2)
            LOG("%s[vkn] vis fold [2.2] verify (the condition stayed; each recording's end): checks %llu, entries checked %u, MISMATCH (pred changed after the apply) %u, "
                "STALE (a source written after its copy) %u", have && (q.mismatch || q.stale) ? RED : "", (unsigned long long)s.c_checks, q.checked, q.mismatch, q.stale);
        if (g_env_cnt) {   // [5.4б 30.11]
            static uint64_t lr, lp, lrc, lo, lcp, lcr, lcv, lcb;
            const int nm = vkn_vis_c_cnt_mode();
            const uint64_t dr = s.n_runs - lr, dp = s.n_pieces - lp, drc = s.n_recs - lrc, dO = s.n_other - lo, dcp = s.n_chk_pieces - lcp, dcr = s.n_chk_recs - lcr, dcv = s.n_chk_vis - lcv, dcb = s.n_chk_bad - lcb;
            lr = s.n_runs; lp = s.n_pieces; lrc = s.n_recs; lo = s.n_other; lcp = s.n_chk_pieces; lcr = s.n_chk_recs; lcv = s.n_chk_vis; lcb = s.n_chk_bad;
            LOG("%s[vkn] runs cnt [5.4б] (DM_VK_NATIVE_RUNS_CNT=%d, in effect %d%s) since the last line: series of counter records %llu (%llu records) in %llu pieces "
                "(vkCmdDrawIndexedIndirectCount%s); not from a counter region %llu; GPU said (checked at the slot's next begin): pieces %llu holding %llu records, "
                "VISIBLE %llu (%.1f %%: the command processor skips the rest), BAD pieces (count / commands differ from the records) %llu",
                dcb ? RED : "", g_env_cnt, nm, nm ? "" : " - off: no VK_KHR_draw_indirect_count", (unsigned long long)dr, (unsigned long long)drc, (unsigned long long)dp,
                nm == 2 ? " made but not used: =2 draws every record" : "", (unsigned long long)dO, (unsigned long long)dcp, (unsigned long long)dcr, (unsigned long long)dcv,
                dcr ? 100.0 * (double)dcv / (double)dcr : 0.0, (unsigned long long)dcb);
        }
    }
    if (g_scheme >= 2) {
        vkn_vis_cmp m; memset(&m, 0, sizeof m);
        const int have = !vkn_vis_v_cmp(&m);
        LOG("%s[vkn] vis \"в\": brackets listed %llu (flagged by every draw %llu, unknown = visible %llu, list full %llu), folds %llu (%llu entries); writer asked %llu, "
            "given %llu, done %llu, draws without it %llu%s",
            have && m.violations ? RED : "", V(C_V_LIST), V(C_V_KNOWN), V(C_V_UNKNOWN), V(C_V_FULL), (unsigned long long)s.folds, (unsigned long long)s.fold_entries, V(C_W_ASK),
            V(C_W_YES), V(C_W_DONE), V(C_W_NO), "");
        if (g_wpc == 2) {   // [5.13 30.11] (=1: the decision's line; the binds kept are in the draws' census)
            uint32_t bad = 0, bp = 0, br = 0; const int hv = !vkn_vis_v_pc_check(&bad, &bp, &br);
            if (!hv) LOG(RED "[vkn] vis \"в\" writer stamp verify [5.13]: the flag buffer is not readable");
            else LOG("%s[vkn] vis \"в\" writer stamp verify [5.13]: fragments whose pushed stamp differs from the ring's %u (last pair pushed %u / ring %u)%s",
                     bad ? RED : "", bad, bp, br, bad ? "" : " - the push carries what the old path bound");
        }
        LOG("[vkn] vis \"в\" writer [3.5]: kind %d (DM_VK_NATIVE_VIS_W), given by kind store / check / one %llu / %llu / %llu; small draws without it %llu (DM_VK_NATIVE_VIS_WMIN=%d); "
            "A/B (DM_VK_NATIVE_VIS_AB=%#x, %d classes): \"б\" brackets listed visible %llu, conditions not applied %llu",
            g_wkind, V(C_W_KIND0), V(C_W_KIND1), V(C_W_KIND2), V(C_W_SMALL), g_wmin, g_ab, g_ab_n, V(C_AB_B), V(C_COND_AB));
        if (g_scheme == 2) {   // [3.5b 26.11]
            uint64_t v[VC_N]; for (int k = 0; k < VC_N; k++) v[k] = atomic_load(&g_vc[k]);
            LOG("%s[vkn] vis VIS=2 check on the CPU [3.5b] (each list entry when its ring slot comes round): checked %llu (flag set %llu), VIOLATIONS %llu; of them: with the "
                "writer %llu, several draws %llu, a pass end inside %llu, indirect %llu, the entry before visible %llu (a count leaking from it would look so), the entry before "
                "of the same slot %llu, count <= 16 %llu, first in its list %llu; depth func LEQUAL %llu / GEQUAL %llu / ALWAYS %llu / other %llu, no depth write %llu, no depth "
                "test %llu, depth bias %llu; slots listed twice in one recording %llu (the later decides; too late to mark %llu)",
                v[VC_VIOL] ? RED : "", (unsigned long long)v[VC_CHECKED], (unsigned long long)v[VC_GPUVIS], (unsigned long long)v[VC_VIOL], (unsigned long long)v[VC_VIOL_W],
                (unsigned long long)v[VC_VIOL_MULTI], (unsigned long long)v[VC_VIOL_ENDS], (unsigned long long)v[VC_VIOL_IND], (unsigned long long)v[VC_VIOL_PREVVIS],
                (unsigned long long)v[VC_VIOL_SAMEPREV], (unsigned long long)v[VC_VIOL_SMALL], (unsigned long long)v[VC_VIOL_FIRST], (unsigned long long)v[VC_VIOL_LEQ],
                (unsigned long long)v[VC_VIOL_GEQ], (unsigned long long)v[VC_VIOL_ALW], (unsigned long long)v[VC_VIOL_EQ], (unsigned long long)v[VC_VIOL_NOWRITE],
                (unsigned long long)v[VC_VIOL_NOTEST], (unsigned long long)v[VC_VIOL_BIAS], V(C_V_DUP), V(C_V_DUP_LATE));
            const char *tu = getenv("TU_DM_OPT");
            if (v[VC_VIOL] && tu && (strstr(tu, "occ") || !strcmp(tu, "all")))
                LOG(RED "[vkn] vis VIS=2: TU_DM_OPT=%s has \"occ\" (the patched Turnip ends occlusion queries without a WFI each): the \"а\" counts may carry samples of the "
                    "previous bracket; repeat with TU_DM_OPT without occ before reading the violations as errors of \"в\"", tu);
        }
        if (have && g_scheme == 2)
            LOG("%s[vkn] vis \"в\" against \"а\" (GPU counters since start): both visible %u, both hidden %u, drawn by \"в\" for nothing %u, VIOLATIONS %u (query > 0, flag hidden; "
                "first slots %u %u %u %u), unknown %u", m.violations ? RED : "", m.both_vis, m.both_hidden, m.flag_only, m.violations, m.first_bad[0], m.first_bad[1],
                m.first_bad[2], m.first_bad[3], m.unknown);
    }
#undef V
}
void *etr_vkn_vis_test_rec(int ctx) { return ctx >= 0 && ctx < VCTX_N ? (void *)g_c[ctx].v : NULL; }   // [2.2 27.11] (the counter's region)
void etr_vkn_vis_test_reset(void) {
    atomic_store(&g_decided, 0); g_scheme = -1; g_ab_n = 0; g_fold = 0;
    for (int k = 0; k < VC_N; k++) atomic_store(&g_vc[k], 0);
    for (int k = 0; k < VT_N; k++) atomic_store(&g_vt[k], 0);   // [1.2 27.11]
    for (int i = 0; i < VCTX_N; i++) { for (int s = 0; s < VKN_MT_RING; s++) g_ntsl[i][s] = 0; g_tsx[i].have = 0; }
    atomic_store(&g_vlog, 0);
    for (int i = 0; i < VCTX_N; i++) for (int s = 0; s < VKN_MT_RING; s++) g_ninf[i][s] = 0;
    for (int i = 0; i < CTX_N; i++) g_vidx[i] = i;
    for (int i = 0; i < VCTX_N; i++) { vkn_vis_rec *v = g_c[i].v; memset(&g_c[i], 0, sizeof g_c[i]); g_c[i].v = v; if (v) vkn_vis_rec_begin(v, VK_NULL_HANDLE, 0); }
    VKN_PCNT_CLEAR(c_, C_N);
}
#endif
