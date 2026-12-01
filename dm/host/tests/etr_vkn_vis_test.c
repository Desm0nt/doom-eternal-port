// [ETERNAL route B] Host test of package 2.6 (dm/host/hle_etr_vkn_vis.c + dm/gfx/vkn/vkn_vis.c), x86 Linux (WSL gcc), on the mock Vulkan
// (dm/gfx/vkn/tests/vkn_mock_vk.h) with its COMMAND JOURNAL and its validator (mk_validate_on: every submitted buffer replayed - queries
// only inside a pass and never across its end, conditional blocks ended in the state they began, copies / fills / dispatches outside a
// pass, compute pipeline and set layouts matching). The mock runs queries as recorded (a draw adds mk_draw_samples to the active query,
// a conditional block reads its predicate when it begins and discards the draws of a false one) and executes the copies / fills of a
// submitted buffer on the CPU copies (mk_exec_xfer). The two compute shaders and the "в" writer fragment shader do not run in the mock:
// the test plays them with the C models of vkn_vis.h (vkn_vis_ts_convert, vkn_vis_fold_model) between the recording and the submit.
//   pure      the NVN tick conversion (Adreno 52.083 ns = x32 exactly, Mali 1 ns, valid bits); the fold model; THE MODEL "the flag covers
//             every non-zero counter": random brackets, random samples per draw, the writer on every draw -> 0 violations and pred ==
//             (counter != 0); unknown brackets -> visible; a broken writer (a visible draw without its flag) -> counted violations;
//   a         DM_VK_NATIVE_VIS=1: first recording of a slot without reset queries ("visible" written, the slot grows), the second one with
//             real queries: surface counts / zero / no-draw zero / CPU-read count land in pool memory; a bracket split by a pass end ->
//             "visible"; the shading context's conditions on those addresses (drawn / discarded by the mock's predicate), RenderEnable(0)
//             skips, RenderEnable(1) ends the block; the view pass (report + condition in ONE recording: flushed first); a dispatch under a
//             condition (a block outside the pass) and one under RenderEnable(0) (skipped); ReportValue {value, GPU time in NVN ticks};
//             validator errors 0;
//   b         DM_VK_NATIVE_VIS=0: no surface queries after the first guess, no conditional blocks, every draw made; CPU-read counters real;
//   v         DM_VK_NATIVE_VIS=2: the writer contract (module with the set number patched, set, dynamic offset), list entries, cnt copies,
//             the fold dispatch, pred conditions; playing the GPU: pred == the counts of "а", the comparison counters, 0 violations;
//   noext     VIS=1 on a device without conditional rendering -> scheme "б"; OPS_VIS=1 (package 2.5's old bisect) -> "б", CPU writes
//             "visible", timestamps {value, 0}; the GPU-class defaults (Turnip -> "а", stock Qualcomm -> "б" + no CPU-read queries);
//   check     DM_VK_NATIVE=2 + DM_VK_NATIVE_VISCHECK=1: counting wrappers around the old functions.
//   [3.5 26.11] w   the writer kinds (DM_VK_NATIVE_VIS_W=1: the CHECK module, variant byte 2; =2 without ballot in the fragment stage: kind 0;
//             with it: the ONE module, variant 3), DM_VK_NATIVE_VIS_WMIN (a small direct draw: no writer, its bracket unknown = visible; an
//             indirect one keeps it), etr_vkn_vis_draw_plain (a pre-pass bracket of "в": plain; a shading condition: not);
//   ab        DM_VK_NATIVE_VIS_AB=0x12: frames alternate "в" (writer, conditions on pred) and "б" (no writer, brackets listed visible,
//             conditions not applied), the recordings tagged for the profiler; the GPU-class default on Turnip is now "в".
//   ts [1.2]  DM_VK_NATIVE_TS: 1 (default) the {value, time} report written at record time from the CPU clock (NVN ticks, monotone,
//             following the clock) with nothing in the command buffer (no timestamp, copy, dispatch, barrier, no flush, the sort's held
//             draws and the pass untouched), an address outside our pools counted; 0 = the old GPU path (scheme "а" above runs with it);
//             2 = the GPU path + the check when the slot comes round (no step backwards, the order the same, spans; a broken GPU result
//             counted); the game's DRS on -> 0 by default, an explicit 1 still wins.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>   // [1.2 27.11] nanosleep
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/vkn/vkn_pool.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_vis.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_vis.h"
#ifdef ETR_VKN_POL41
#include "../hle_etr_vkn_policy.h"   // [4.1 27.11]
#pragma GCC diagnostic ignored "-Wunused-function"   // (this build runs the class cases only)
#endif

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---------------------------------------------------------------- mock additions / the front end
static uint32_t g_driver_id; static int g_ballot;   // [3.5 26.11] g_ballot: subgroup ballot in the fragment stage
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) ((VkPhysicalDeviceDriverProperties *)s)->driverID = (VkDriverId)g_driver_id;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES && g_ballot) {
            VkPhysicalDeviceSubgroupProperties *sp = (VkPhysicalDeviceSubgroupProperties *)s;
            sp->subgroupSize = 64; sp->supportedStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT; sp->supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
        }
    }
}
// [3.5 26.11] the profiler's class tags and the frame counter (hle_etr_vkn_frame.c / vkn_mprof.c are not linked here)
int vkn_mprof_on = 1;
static uint32_t g_tag[13];
void vkn_mprof_rec_tag_(uint32_t ctx, uint32_t tag) { if (ctx < 13) g_tag[ctx] = tag; }
static int g_tag_names;
void vkn_mprof_tag_names(const char *const names[8]) { g_tag_names += names && names[1] && names[4]; }
static uint64_t g_presents;
uint64_t etr_vkn_frame_presents(void) { return g_presents; }
// [3.5b 26.11] the draw path's "draw being written" (a writer draw of program 0x1234, 3 indices)
void etr_vkn_draw_cur(int ctx, uint64_t *key, int *kind, uint32_t *count, int *ind) { (void)ctx; *key = 0x1234; *kind = 1; *count = 3; *ind = 0; }
int dm_vk_cond_render = 1;
int dm_vk_indirect_count;   // [5.4б 30.11]
static int g_comp_reset;
void etr_vkn_comp_new_recording(int ctx) { (void)ctx; g_comp_reset++; }
static int g_sortf;   // [1.2 27.11] hle_etr_vkn_sort.c: held draws flushed before something this file records
void etr_vkn_sort_flush(int ctx) { (void)ctx; g_sortf++; }
static int g_drs;     // [1.2 27.11] hle_args.c: the game's DRS
void dm_eternal_res_policy(float *forced, int *drs_on) { *forced = 0; *drs_on = g_drs; }

// ---------------------------------------------------------------- the neighbours
static int g_mode_t = 1;
int etr_vkn_mode(void) { return g_mode_t; }
typedef struct { const char *name; void *fn, *wrap; void **old; } reg;
static reg g_reg[32]; static int g_nreg;
int etr_vkn_native(const char *name, void *fn) { g_reg[g_nreg++] = (reg){name, fn, NULL, NULL}; return 0; }
int etr_vkn_alongside(const char *name, void *fn, void **old) { g_reg[g_nreg++] = (reg){name, NULL, fn, old}; return 0; }
static reg *find(const char *name) { for (int i = 0; i < g_nreg; i++) if (!strcmp(g_reg[i].name, name)) return &g_reg[i]; return NULL; }
static int g_old_calls;
static void old_report(void *c, int t, uint64_t a) { (void)c; (void)t; (void)a; g_old_calls++; }
static void old_cond(void *c, int m, uint64_t a) { (void)c; (void)m; (void)a; g_old_calls++; }
void *etr_vkn_old(const char *name) { return !strcmp(name, "nvnCommandBufferReportCounter") ? (void *)old_report : NULL; }
// the pass layer (vkn_rpass.c): the hook package 2.6 sets, called before every vkCmdEndRenderPass
static void (*g_hook)(uint32_t);
void vkn_rp_set_end_hook(void (*fn)(uint32_t ctx)) { g_hook = fn; }
// the recorder (package 2.1): 13 contexts, a mock render pass the draws open and the outside calls end
struct etr_vkn_rec { VkCommandBuffer cb; int ctx, in_pass; };
static struct etr_vkn_rec g_rec[13]; static uint8_t g_nvncb[13][64];
static VkRenderPass g_rp; static VkFramebuffer g_fb; static VkCommandPool g_cpool; static VkPipeline g_gp;
etr_vkn_rec *etr_vkn_rec_cur(void *c) { for (int i = 0; i < 13; i++) if (c == g_nvncb[i]) return g_rec[i].cb ? &g_rec[i] : NULL; return NULL; }
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { return r->cb; }
int etr_vkn_rec_ctx_index(etr_vkn_rec *r) { return r->ctx; }
void etr_vkn_rec_outside_pass(etr_vkn_rec *r) { if (r->in_pass) { if (g_hook) g_hook((uint32_t)r->ctx); vkCmdEndRenderPass(r->cb); r->in_pass = 0; } }
int etr_vkn_rec_inside_pass(etr_vkn_rec *r) {
    if (!r->in_pass) {
        const VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = g_rp, .framebuffer = g_fb, .renderArea = {{0, 0}, {64, 64}}};
        vkCmdBeginRenderPass(r->cb, &bi, VK_SUBPASS_CONTENTS_INLINE); r->in_pass = 1;
    }
    return 0;
}

// ---------------------------------------------------------------- device, pool, fake main
static vkn_pool *g_pool; static uint8_t *g_mem, *g_main;
enum { MAIN_SZ = 0x7700000, SURF = 0x10000, OTHER = 0xa0000, VIEW = 0xa0100, TSA = 0xb0000, TSB = 0xb0010 };   // (surfaces: SURF .. SURF + 16384 * 32)
#define A(off) ((uint64_t)(uintptr_t)(g_mem + (off)))
static void setup(int feat, int cond_ext) {
    mk_feat_vis = feat; mk_cond_ext = cond_ext; dm_vk_cond_render = cond_ext; mk_ts_period = 52.083333f; mk_exec_xfer = 1;
    const vkn_pool_cfg pc = {.family = 0, .cached = -1, .selftest = 0, .cond_render = cond_ext};
    CHECK_EQ(vkn_pool_init(&pc), 0);
    const char *why = NULL;
    g_pool = vkn_pool_create(1 << 20, 4096, VKN_PU_READBACK, 1, &why); CHECK(g_pool != NULL); g_mem = g_pool->cpu;
    CHECK_EQ(vkn_pool_cond_usage(), cond_ext);
    g_main = mmap(NULL, MAIN_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); CHECK(g_main != MAP_FAILED);
    *(uint64_t *)(g_main + 0x76a2978) = A(SURF);   // the engine's surface report array (slot * 32)
    const vkn_dev *d = vkn_device();
    const VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS};
    const VkRenderPassCreateInfo rc = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .subpassCount = 1, .pSubpasses = &sp};
    vkCreateRenderPass(d->dev, &rc, NULL, &g_rp);
    const VkFramebufferCreateInfo fc = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = g_rp, .width = 64, .height = 64, .layers = 1};
    vkCreateFramebuffer(d->dev, &fc, NULL, &g_fb);
    const VkCommandPoolCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family};
    vkCreateCommandPool(d->dev, &cp, NULL, &g_cpool);
    // the draws' pipeline (package 2.2's; here an empty one for the test pass)
    VkPipelineLayout pl; const VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; vkCreatePipelineLayout(d->dev, &pli, NULL, &pl);
    const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkViewport vp0 = {0, 0, 64, 64, 0, 1}; const VkRect2D sc0 = {{0, 0}, {64, 64}};
    const VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp0, .scissorCount = 1, .pScissors = &sc0};
    const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendStateCreateInfo cbs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
                                              .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cbs, .layout = pl, .renderPass = g_rp};
    vkCreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &gci, NULL, &g_gp);
    mk_validate_on = 1;
}
static VkCommandBuffer new_cb(void) {
    VkCommandBuffer cb; const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    vkAllocateCommandBuffers(vkn_device()->dev, &ai, &cb);
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}
static uint64_t g_since;
static etr_vkn_rec *rec_begin(int ctx, uint32_t slot) {   // what package 2.1's n_begin does
    etr_vkn_rec *r = &g_rec[ctx]; r->ctx = ctx; r->cb = new_cb(); r->in_pass = 0; g_since = mk_seq;
    vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gp);
    etr_vkn_vis_rec_begin(r, r->cb, slot);
    return r;
}
static void rec_end_submit(etr_vkn_rec *r, void (*gpu)(void)) {   // n_end: the pass closes (hook), 2.6 flushes, vkEndCommandBuffer; the GPU runs it
    etr_vkn_rec_outside_pass(r);
    etr_vkn_vis_rec_end(r);
    vkEndCommandBuffer(r->cb);
    if (gpu) gpu();   // (the compute shaders / the writer, played by the test before the transfers execute at the submit)
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &r->cb};
    vkn_queue_lock(); vkQueueSubmit(vkn_device()->queue, 1, &si, VK_NULL_HANDLE); vkn_queue_unlock();
    r->cb = VK_NULL_HANDLE;
}
static int count_ops(VkCommandBuffer cb, int op) { int n = 0; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op) n++; } return n; }
static const mk_ev *last_op(VkCommandBuffer cb, int op) { const mk_ev *l = NULL; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op) l = e; } return l; }

// ---------------------------------------------------------------- the game's calls
typedef void (*f_reset)(void *, int); typedef void (*f_rep)(void *, int, uint64_t); typedef void (*f_val)(void *, uint32_t, uint64_t);
typedef void (*f_en)(void *, uint32_t); typedef void (*f_cond)(void *, int, uint64_t);
#define NAT(name, T) ((T)find(name)->fn)
static void reset(int ctx) { NAT("nvnCommandBufferResetCounter", f_reset)(g_nvncb[ctx], NVN_COUNTER_TYPE_SAMPLES_PASSED); }
static void report(int ctx, uint64_t a) { NAT("nvnCommandBufferReportCounter", f_rep)(g_nvncb[ctx], NVN_COUNTER_TYPE_SAMPLES_PASSED, a); }
static void value(int ctx, uint32_t v, uint64_t a) { NAT("nvnCommandBufferReportValue", f_val)(g_nvncb[ctx], v, a); }
static void enable(int ctx, uint32_t on) { NAT("nvnCommandBufferSetRenderEnable", f_en)(g_nvncb[ctx], on); }
static void cond(int ctx, int mode, uint64_t a) { NAT("nvnCommandBufferSetRenderEnableConditional", f_cond)(g_nvncb[ctx], mode, a); }
// a draw as package 2.3 writes it: the pass, the visibility call, the draw (samples = what the mock's query adds), the end
static int draw(etr_vkn_rec *r, uint32_t samples) {
    etr_vkn_rec_inside_pass(r);
    if (etr_vkn_vis_draw_begin(r)) return 0;
    mk_draw_samples = samples; vkCmdDraw(r->cb, 3, 1, 0, 0);
    etr_vkn_vis_draw_end(r);
    return 1;
}
static int drawn_last(VkCommandBuffer cb) { const mk_ev *e = last_op(cb, MK_E_DRAW); return e && !e->u[7]; }   // the mock's predicate kept it
static uint64_t u64(uint32_t off) { uint64_t v; memcpy(&v, g_mem + off, 8); return v; }
static void install(void) { etr_vkn_vis_install(g_main, MAIN_SZ); }

// ================================================================================================================ pure
static void test_pure(void) {
    CHECK_EQ(vkn_vis_ts_k(52.083333f), 32u << 16);   // Adreno 19.2 MHz -> NVN 614.4 MHz: x32
    const uint32_t km = vkn_vis_ts_k(1.0f);          // Mali: 1 ns ticks
    uint64_t x = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < 2000; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        const uint64_t raw = x >> (i % 24);
        const unsigned __int128 ref = (unsigned __int128)raw * km >> 16;
        CHECK(vkn_vis_ts_convert(raw, km, 64) == (uint64_t)ref);
        CHECK(vkn_vis_ts_convert(raw, 32u << 16, 64) == raw * 32);
        CHECK(vkn_vis_ts_convert(raw, 32u << 16, 36) == (raw & ((1ull << 36) - 1)) * 32);
    }
    // the fold model: known / unknown, a stale stamp in the flag
    uint32_t flag[VKN_VIS_RING]; memset(flag, 0, sizeof flag);
    static uint32_t pred[VKN_VIS_SLOTS]; for (int i = 0; i < VKN_VIS_SLOTS; i++) pred[i] = 7;
    flag[5] = 5; flag[6] = 6 + VKN_VIS_RING;   // stamp 6's entry holds a newer bracket's stamp: 6 itself wrote nothing
    const uint32_t sl[4] = {10, 11, 12, 13}, st[4] = {5, 6, 9, 9}, kn[4] = {1, 1, 0, 1}, cn[4] = {3, 0, 0, 2};
    vkn_vis_cmp m; memset(&m, 0, sizeof m);
    vkn_vis_fold_model(sl, st, kn, cn, NULL, 4, flag, VKN_VIS_RING - 1, pred, &m);
    CHECK(pred[10] == 1 && pred[11] == 0 && pred[12] == 1 && pred[13] == 0 && pred[14] == 7);
    CHECK(m.both_vis == 1 && m.both_hidden == 1 && m.unknown == 1 && m.violations == 1 && m.first_bad[0] == 13);
    // THE MODEL: the flag covers every non-zero counter. Brackets of random draws, each draw passing samples or not; the writer runs on
    // every draw of a known bracket (its fragment shader writes the stamp for each passing fragment: the same fragments the query counts)
    for (int broken = 0; broken < 2; broken++) {
        memset(flag, 0, sizeof flag); memset(&m, 0, sizeof m);
        enum { NB = 6000 };
        static uint32_t bs[NB], bt[NB], bk[NB], bc[NB];
        uint32_t stamp = 1, bad_expected = 0;
        for (int b = 0; b < NB; b++) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            bs[b] = (uint32_t)(x % VKN_VIS_SLOTS); bt[b] = stamp++; bk[b] = (x >> 20) % 10 != 0; bc[b] = 0;
            const int nd = (int)((x >> 24) % 4);   // 0..3 draws
            for (int d = 0; d < nd; d++) {
                const uint32_t samples = ((x >> (30 + d * 3)) & 7) < 3 ? (uint32_t)((x >> (40 + d)) & 63) + 1 : 0;
                bc[b] += samples;
                const int writes = bk[b] && !(broken && d == 0);   // broken: the first draw of a bracket lost its writer
                if (samples && writes) flag[bt[b] & (VKN_VIS_RING - 1)] = bt[b];
            }
            if (broken && bk[b] && bc[b] && flag[bt[b] & (VKN_VIS_RING - 1)] != bt[b]) bad_expected++;
        }
        vkn_vis_fold_model(bs, bt, bk, bc, NULL, NB, flag, VKN_VIS_RING - 1, pred, &m);
        if (!broken) {
            CHECK_EQ(m.violations, 0);
            // every listed slot: pred covers the counter of its last bracket; known brackets exactly
            static int last[VKN_VIS_SLOTS]; for (int i = 0; i < VKN_VIS_SLOTS; i++) last[i] = -1;
            for (int b = 0; b < NB; b++) last[bs[b]] = b;
            int cover = 1, exact = 1;
            for (int i = 0; i < VKN_VIS_SLOTS; i++) { const int b = last[i]; if (b < 0) continue; if (bc[b] && !pred[i]) cover = 0; if (bk[b] && pred[i] != (bc[b] != 0)) exact = 0; }
            CHECK(cover); CHECK(exact);
            CHECK(m.both_vis > 0 && m.both_hidden > 0 && m.unknown > 0 && m.flag_only == 0);
        } else { CHECK(m.violations > 0); CHECK_EQ(m.violations, bad_expected); }
    }
}

// ================================================================================================================ "а"
static void ts_gpu(void) {   // the conversion pass: raw (copied at record time by the mock) -> out.zw, for every region
    uint64_t *raw = vkn_vis_test_buf("raw"); uint32_t *out = vkn_vis_test_buf("out");
    if (!raw || !out) return;
    for (uint32_t i = 0; i < VKN_MT_CTX_MAX * VKN_MT_RING * VKN_VIS_TS_MAX; i++) {
        if (!raw[i]) continue;
        const uint64_t t = vkn_vis_ts_convert(raw[i], vkn_vis_ts_k(52.083333f), 64); out[i * 4 + 2] = (uint32_t)t; out[i * 4 + 3] = (uint32_t)(t >> 32);
    }
}
static void test_a(void) {
    setenv("DM_VK_NATIVE_VIS", "1", 1);
    setenv("DM_VK_NATIVE_TS", "0", 1);   // [1.2 27.11] the GPU timestamps of package 2.6 (the default is now the CPU's: test_ts_cpu)
    setup(1, 1); install();
    CHECK(find("nvnCommandBufferReportCounter") && find("nvnCommandBufferResetCounter") && find("nvnCommandBufferReportValue") && find("nvnCommandBufferSetRenderEnable") &&
          find("nvnCommandBufferSetRenderEnableConditional"));
    CHECK(g_hook != NULL);
    // frame 1 on slot 0 of the pre-pass context (5): no query reset yet -> "visible" written, the slot grows; no timestamp yet -> {value, 0}
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 1);
    value(5, 0x10, A(TSA));
    reset(5); draw(r, 4); report(5, A(SURF + 7 * 32));
    reset(5); draw(r, 4); report(5, A(SURF + 8 * 32));
    CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_Q), 0);
    rec_end_submit(r, ts_gpu);
    CHECK_EQ(u64(SURF + 7 * 32), 1u << 20); CHECK_EQ(u64(SURF + 8 * 32), 1u << 20);
    CHECK_EQ(u64(TSA), 0x10); CHECK_EQ(u64(TSA + 8), 0);
    CHECK_EQ(etr_vkn_vis_stat("noroom"), 2);
    // frame 3 on slot 0: real queries and timestamps
    memset(g_mem + SURF, 0xee, 32 * 16); memset(g_mem + OTHER, 0xee, 64); memset(g_mem + TSA, 0xee, 32);
    for (int i = 0; i < 16; i++) memset(g_mem + SURF + i * 32 + 16, 0, 16);   // (the second word of the pair: the engine keeps it 0)
    r = rec_begin(5, 0);
    CHECK(count_ops(r->cb, MK_E_RESET_QP) >= 2);   // occlusion + timestamps, before anything else
    value(5, 0x10, A(TSA));
    reset(5); draw(r, 4); draw(r, 3); report(5, A(SURF + 7 * 32));    // 7 samples
    reset(5); draw(r, 0); report(5, A(SURF + 8 * 32));                 // drawn, nothing passed
    reset(5); report(5, A(SURF + 9 * 32));                             // no draw: 0 (a fill)
    reset(5); draw(r, 2); etr_vkn_rec_outside_pass(r); draw(r, 2); report(5, A(SURF + 10 * 32));   // split by a pass end: "visible"
    reset(5); draw(r, 5); report(5, A(SURF + 11 * 32));                // the last surface: 5
    reset(5); draw(r, 9); report(5, A(OTHER));                         // a CPU-read counter (guessed a surface: in "а" measured all the same)
    reset(5); draw(r, 9); report(5, A(OTHER + 16));                    // the next one is measured
    value(5, 0, A(TSB));
    CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_Q), 7);
    CHECK_EQ(etr_vkn_vis_stat("miss_other"), 1);
    rec_end_submit(r, ts_gpu);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    CHECK_EQ(u64(SURF + 7 * 32), 7); CHECK_EQ(u64(SURF + 8 * 32), 0); CHECK_EQ(u64(SURF + 9 * 32), 0); CHECK_EQ(u64(SURF + 10 * 32), 1u << 20);
    CHECK_EQ(u64(SURF + 11 * 32), 5); CHECK_EQ(u64(OTHER), 9); CHECK_EQ(u64(OTHER + 16), 9);
    CHECK_EQ(u64(TSA), 0x10); CHECK_EQ(u64(TSB), 0);
    CHECK(u64(TSA + 8) != 0 && u64(TSB + 8) > u64(TSA + 8) && (u64(TSB + 8) - u64(TSA + 8)) % 32 == 0);   // NVN ticks (x32 of the mock's 1000-tick steps)
    CHECK_EQ(etr_vkn_vis_stat("split"), 1); CHECK_EQ(etr_vkn_vis_stat("zero"), 1); CHECK_EQ(etr_vkn_vis_stat("q_put"), 5);
    // the journal of the flush: copies outside a pass, the conversion pass between two barriers, a host barrier last
    {
        uint64_t ts_copy = 0; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_COPY_Q && e->u[2] == 8 && e->u[3] == (VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) && e->u[1] == 2) ts_copy = s; }
        CHECK(ts_copy != 0);
        int pushed_k = 0; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_PUSH && e->u[2] == (32u << 16)) pushed_k = 1; }
        CHECK(pushed_k);
        const mk_ev *hb = NULL; for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_BARRIER && (e->u[1] & VK_PIPELINE_STAGE_HOST_BIT)) hb = e; }
        CHECK(hb && (hb->u[3] & VK_ACCESS_HOST_READ_BIT));
    }
    // the shading context (7): conditions on those reports; the mock's predicate keeps / discards
    r = rec_begin(7, 0);
    cond(7, 1, A(SURF + 7 * 32)); CHECK(draw(r, 1) && drawn_last(r->cb)); draw(r, 1); CHECK(drawn_last(r->cb));
    CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_COND), 1);   // one block for both draws under the same condition
    cond(7, 1, A(SURF + 8 * 32)); draw(r, 1); CHECK(!drawn_last(r->cb));
    cond(7, 1, A(SURF + 9 * 32)); draw(r, 1); CHECK(!drawn_last(r->cb));
    cond(7, 0, A(SURF + 9 * 32)); draw(r, 1); CHECK(drawn_last(r->cb));   // RENDER_IF_EQUAL: inverted
    cond(7, 1, A(SURF + 10 * 32)); draw(r, 1); CHECK(drawn_last(r->cb));
    enable(7, 1); draw(r, 1); CHECK(drawn_last(r->cb));
    CHECK_EQ(count_ops(r->cb, MK_E_END_COND), count_ops(r->cb, MK_E_BEGIN_COND));
    enable(7, 0); { const int n = count_ops(r->cb, MK_E_DRAW); CHECK_EQ(draw(r, 1), 0); CHECK_EQ(count_ops(r->cb, MK_E_DRAW), n); }
    // a dispatch under the engine's condition: a block outside the pass around it; under RenderEnable(0): skipped
    etr_vkn_rec_outside_pass(r); CHECK_EQ(etr_vkn_vis_dispatch_begin(r), 1);
    enable(7, 1); cond(7, 1, A(SURF + 7 * 32));
    etr_vkn_rec_outside_pass(r); CHECK_EQ(etr_vkn_vis_dispatch_begin(r), 0); etr_vkn_vis_dispatch_end(r);   // (the dispatch itself: package 2.5)
    CHECK_EQ(etr_vkn_vis_stat("disp_cond"), 1);
    // a condition still open when the pass ends (draw, then the pass closes): the hook ends the block first
    draw(r, 1);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    // the view pass: Reset -> draws -> Report -> WaitSync (outside) -> condition on the same address in ONE recording: flushed first
    r = rec_begin(1, 0);
    reset(1); draw(r, 1); report(1, A(VIEW)); rec_end_submit(r, NULL);   // (a first recording of the slot grows its pools)
    r = rec_begin(1, 0); memset(g_mem + VIEW, 0, 32);
    reset(1); draw(r, 6); report(1, A(VIEW));
    const int comp0 = g_comp_reset;
    cond(1, 1, A(VIEW));
    CHECK_EQ(etr_vkn_vis_stat("cond_flush"), 1); CHECK(!r->in_pass);
    CHECK_EQ(u64(VIEW), 6);   // (the mock copies query results at record time)
    CHECK(draw(r, 1) && drawn_last(r->cb));
    CHECK(g_comp_reset >= comp0);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    // a non-zero second word of the pair: drawn (counted)
    r = rec_begin(7, 1); { const uint64_t one = 1; memcpy(g_mem + SURF + 8 * 32 + 16, &one, 8); }
    cond(7, 1, A(SURF + 8 * 32)); CHECK(draw(r, 1) && drawn_last(r->cb)); CHECK_EQ(etr_vkn_vis_stat("cond_pair"), 1);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_vis_stats st; vkn_vis_stats_get(&st); CHECK(st.pass_end_cond >= 1);   // (the split query was ended by the hook before the core's own check)
    etr_vkn_vis_census();
}

// ================================================================================================================ "б"
static void test_b(void) {
    setenv("DM_VK_NATIVE_VIS", "0", 1);
    setup(1, 1); install();
    for (int f = 0; f < 2; f++) {
        etr_vkn_rec *r = rec_begin(5, 0);
        for (int s = 0; s < 6; s++) { reset(5); draw(r, 3); report(5, A(SURF + (uint32_t)s * 32)); }
        if (f) CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_Q), 0);   // (frame 0: the first guess "other" measured one, with no reset query: none)
        rec_end_submit(r, NULL);
    }
    CHECK_EQ(etr_vkn_vis_stat("surf_b"), 12);
    etr_vkn_rec *r = rec_begin(7, 0);
    for (int s = 0; s < 6; s++) { cond(7, 1, A(SURF + (uint32_t)s * 32)); CHECK(draw(r, 1) && drawn_last(r->cb)); }
    CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_COND), 0);
    // CPU-read counters: real (a run of them: the first is guessed a surface)
    for (int f = 0; f < 2; f++) { reset(7); draw(r, 4); report(7, A(OTHER)); reset(7); draw(r, 4); report(7, A(OTHER + 8)); }
    rec_end_submit(r, NULL);
    r = rec_begin(7, 0);
    reset(7); draw(r, 4); report(7, A(OTHER)); reset(7); draw(r, 5); report(7, A(OTHER + 8));
    rec_end_submit(r, NULL);
    CHECK_EQ(u64(OTHER + 8), 5);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 0);
}

// ================================================================================================================ "в" (compared)
static uint32_t g_vstamp[64], g_vvis[64]; static int g_nv;
static void v_gpu(void) {   // the writer (flags of the brackets whose draws passed samples), then the fold of region (5, 0)
    uint32_t *flag = vkn_vis_test_buf("flag"), *list = vkn_vis_test_buf("list"), *cnt = vkn_vis_test_buf("cnt"), *pred = vkn_vis_test_buf("pred"), *stats = vkn_vis_test_buf("stats");
    if (!flag || !list || !cnt || !pred || !stats) return;
    for (int i = 0; i < g_nv; i++) if (g_vvis[i]) flag[g_vstamp[i] & (VKN_VIS_RING - 1)] = g_vstamp[i];
    const uint32_t base = (5 * VKN_MT_RING + 0) * VKN_VIS_LIST_MAX;
    uint32_t sl[64], st[64], kn[64], cn[64], ms[64]; int n = 0;
    for (; n < 64 && list[(base + n) * 4 + 1]; n++) { sl[n] = list[(base + n) * 4]; st[n] = list[(base + n) * 4 + 1]; kn[n] = list[(base + n) * 4 + 2]; ms[n] = list[(base + n) * 4 + 3]; cn[n] = cnt[base + n]; }
    vkn_vis_cmp m; memset(&m, 0, sizeof m);
    vkn_vis_fold_model(sl, st, kn, cn, ms, (uint32_t)n, flag, VKN_VIS_RING - 1, pred, &m);
    stats[0] += m.both_vis; stats[1] += m.both_hidden; stats[2] += m.flag_only; stats[3] += m.violations; stats[4] += m.unknown;
}
// a pre-pass draw as package 2.3 writes it under "в": the writer first (the variant pipeline), then the draw
static void vdraw(etr_vkn_rec *r, uint32_t samples, int *asked) {
    etr_vkn_vis_writer w; memset(&w, 0, sizeof w);
    if (etr_vkn_vis_writer_get(r, 3, &w)) {
        CHECK(w.fs && w.dsl && w.set);
        etr_vkn_vis_writer_done(r, 1);
        if (!*asked) { memcpy(&g_vstamp[g_nv], (uint8_t *)vkn_vis_test_buf("stamp") + w.dyn, 4); *asked = 1; }
    }
    draw(r, samples);
}
static void test_v(void) {
    setenv("DM_VK_NATIVE_VIS", "2", 1);
    setup(1, 1); install();
    static const uint32_t samples[6] = {1, 3, 0, 2, 0, 1}; static const int nd[6] = {1, 2, 1, 1, 0, 3};
    for (int f = 0; f < 2; f++) {   // frame 0 grows the slot's query pool (and its first bracket is guessed "other"); frame 1 is the real one
        etr_vkn_rec *r = rec_begin(5, 0);
        CHECK_EQ(etr_vkn_vis_scheme(), 2);
        g_nv = 0;
        for (int b = 0; b < 6; b++) {
            reset(5); g_vstamp[g_nv] = 0; int asked = 0;
            for (int d = 0; d < nd[b]; d++) vdraw(r, samples[b], &asked);
            g_vvis[g_nv++] = samples[b] != 0 && nd[b];
            report(5, A(SURF + (uint32_t)b * 32));
        }
        CHECK(count_ops(r->cb, MK_E_DISPATCH) == 0);   // (the fold runs at the end of the recording)
        memset((uint8_t *)vkn_vis_test_buf("list") + ((5 * VKN_MT_RING) * VKN_VIS_LIST_MAX + 6) * 16, 0, 16);   // (end marker for the test's fold)
        rec_end_submit(r, f ? v_gpu : NULL);
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    CHECK_EQ(etr_vkn_vis_stat("v_known"), 11); CHECK_EQ(etr_vkn_vis_stat("w_no"), 0);
    vkn_vis_stats s; vkn_vis_stats_get(&s); CHECK(s.folds == 2 && s.fold_entries == 12);
    const uint32_t *pred = vkn_vis_test_buf("pred");
    CHECK(pred[0] == 1 && pred[1] == 1 && pred[2] == 0 && pred[3] == 1 && pred[4] == 0 && pred[5] == 1 && pred[6] == 1);
    vkn_vis_cmp m; CHECK_EQ(vkn_vis_v_cmp(&m), 0); CHECK_EQ(m.violations, 0); CHECK_EQ(m.both_vis, 4); CHECK_EQ(m.both_hidden, 1);   // (the no-draw bracket: no query, not compared)
    // the shading context reads pred[slot]
    etr_vkn_rec *r = rec_begin(7, 0);
    cond(7, 1, A(SURF + 1 * 32)); CHECK(draw(r, 1) && drawn_last(r->cb));
    cond(7, 1, A(SURF + 2 * 32)); draw(r, 1); CHECK(!drawn_last(r->cb));
    const mk_ev *bc = last_op(r->cb, MK_E_BEGIN_COND); CHECK(bc && bc->a[0] == (uint64_t)(uintptr_t)vkn_vis_pred_buffer() && bc->off[0] == 8);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    // the writer module: the DescriptorSet decoration patched to the asked set (one module per set number)
    CHECK(vkn_vis_v_module(3) == vkn_vis_v_module(3) && vkn_vis_v_module(2) != vkn_vis_v_module(3));
    etr_vkn_vis_census();
}

// ================================================================================================================ no extension, old bisect, GPU-class defaults
static void test_noext(void) {
    setenv("DM_VK_NATIVE_VIS", "1", 1);
    setup(1, 0); install();
    etr_vkn_rec *r = rec_begin(7, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 0);
    cond(7, 1, A(SURF)); CHECK(draw(r, 1) && drawn_last(r->cb)); CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_COND), 0);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0);
}
static void test_opsvis(void) {
    unsetenv("DM_VK_NATIVE_VIS"); setenv("DM_VK_NATIVE_OPS_VIS", "1", 1); setenv("DM_VK_NATIVE_QVIS", "77", 1);
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 0); CHECK_EQ(etr_vkn_vis_stat("cpuq"), 0); CHECK_EQ(etr_vkn_vis_stat("tsmode"), 0);
    CHECK_EQ(etr_vkn_vis_stat("tssrc"), 0);   // [1.2 27.11] the bisect keeps the old {value, 0}
    memset(g_mem + OTHER, 0, 32);
    reset(5); draw(r, 1); report(5, A(OTHER)); CHECK_EQ(u64(OTHER), 77);   // written at record time, as package 2.5's stub did
    value(5, 0x10, A(TSA));
    CHECK_EQ(count_ops(r->cb, MK_E_BEGIN_Q) + count_ops(r->cb, MK_E_TIMESTAMP), 0);
    rec_end_submit(r, NULL);
    CHECK_EQ(u64(TSA), 0x10); CHECK_EQ(u64(TSA + 8), 0);
    // a buffer of no context: the old function
    const int o = g_old_calls; NAT("nvnCommandBufferReportCounter", f_rep)((void *)&g_old_calls, 1, A(OTHER)); CHECK_EQ(g_old_calls, o + 1);
}
static void test_class(uint32_t driver, int want_scheme, int want_cpuq) {
    unsetenv("DM_VK_NATIVE_VIS");
    mk_api_version = VK_API_VERSION_1_2; g_driver_id = driver;
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), want_scheme); CHECK_EQ(etr_vkn_vis_stat("cpuq"), want_cpuq);
    rec_end_submit(r, NULL);
}
static void t_turnip(void) { test_class(18, 3, 1); }   // [3.5 26.11] Turnip: "в"
static void t_stock(void) { test_class(8, 0, 0); }
static void t_unknown(void) { test_class(0, 0, 1); }
#ifdef ETR_VKN_POL41
// [4.1 27.11] the class cases again with hle_etr_vkn_policy.c linked (the table decides), an emulator's driver, and the DM_GFX_SIM_GPU models
// on a Turnip / stock device: the scheme, the CPU-read queries, the timestamps and conditional rendering the model allows
static void t_ldplayer(void) { test_class(4, 0, 1); }   // vendor 0x5143 "Adreno"-like, driverID of the host's driver: unknown class, "б"
static void test_sim(const char *sim, uint32_t driver, int want_scheme, int want_cpuq, int want_ts, int want_cond) {
    setenv("DM_GFX_SIM_GPU", sim, 1);
    test_class(driver, want_scheme, want_cpuq);
    CHECK_EQ(etr_vkn_vis_stat("tsmode"), want_ts);
    const vkn_vis_caps *c = vkn_vis_caps_get(); CHECK(c != NULL); if (c) CHECK_EQ(c->cond, want_cond);
    CHECK_EQ(etr_vkn_pol_info()->resolved, 1); CHECK_EQ(etr_vkn_pol_info()->real_cls, driver == 8 ? VKN_CLS_QCOM : VKN_CLS_TURNIP);
    etr_vkn_pol_census();
}
static void ts_stock(void) { test_sim("stock", 18, 0, 0, 1, 1); }
static void ts_mali(void) { test_sim("mali", 18, 3, 1, 1, 0); }          // conditional rendering refused by the model -> [2.2 27.11] "в" through the counter
static void ts_powervr(void) { test_sim("powervr", 18, 0, 0, 0, 0); }    // + no queries read back, no timestamps
static void ts_xclipse(void) { test_sim("xclipse", 18, 1, 1, 1, 1); }    // "а"
static void ts_turnip(void) { test_sim("turnip", 8, 3, 1, 1, 1); }       // the Turnip model on a stock device: "в"
#endif

// ================================================================================================================ mode 2 counting
static void test_check(void) {
    g_mode_t = 2; setenv("DM_VK_NATIVE_VISCHECK", "1", 1);
    setup(0, 1); install();
    reg *rp = find("nvnCommandBufferReportCounter"), *rc = find("nvnCommandBufferSetRenderEnableConditional");
    CHECK(rp && rp->wrap && rc && rc->wrap && !find("nvnCommandBufferResetCounter"));
    if (!rp || !rc) return;
    *rp->old = (void *)old_report; *rc->old = (void *)old_cond;
    ((f_rep)rp->wrap)(g_nvncb[0], 1, A(SURF + 3 * 32)); ((f_rep)rp->wrap)(g_nvncb[0], 1, A(OTHER));
    ((f_cond)rc->wrap)(g_nvncb[0], 1, A(SURF + 3 * 32));
    CHECK_EQ(g_old_calls, 3);
    etr_vkn_vis_census();
}

// ================================================================================================================ [3.5 26.11] writer kinds, WMIN, plain
static int wdraw(etr_vkn_rec *r, int count, int indirect, etr_vkn_vis_writer *w) {   // package 2.3's order: size, writer, done, draw
    memset(w, 0, sizeof *w);
    etr_vkn_vis_draw_size(r, count, indirect);
    const int got = etr_vkn_vis_writer_get(r, 3, w);
    if (got) { etr_vkn_vis_writer_done(r, 1); CHECK(etr_vkn_vis_draw_plain(r)); }   // (a flagged "в" bracket: nothing for the visibility layer to record)
    draw(r, 1);
    return got;
}
static void test_w(void) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_W", "1", 1); setenv("DM_VK_NATIVE_VIS_WMIN", "100", 1);
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 3);
    etr_vkn_vis_writer w;
    reset(5); wdraw(r, 300, 0, &w); report(5, A(SURF));   // (the context's first bracket is guessed "other": no writer)
    reset(5); CHECK(wdraw(r, 300, 0, &w)); report(5, A(SURF + 32));
    CHECK(w.variant == 2 && w.fs == vkn_vis_v_module_kind(3, VKN_VIS_W_CHECK) && w.fs != vkn_vis_v_module(3) && w.set == vkn_vis_v_set());
    reset(5); CHECK(etr_vkn_vis_draw_plain(r)); CHECK(!wdraw(r, 50, 0, &w)); report(5, A(SURF + 64));    // small: no writer (a surface bracket: plain all the same)
    reset(5); CHECK(wdraw(r, 50, 1, &w)); report(5, A(SURF + 96));     // indirect: the GPU's count, kept
    CHECK_EQ(etr_vkn_vis_stat("w_small"), 1); CHECK_EQ(etr_vkn_vis_stat("w_kind1"), 2); CHECK_EQ(etr_vkn_vis_stat("w_no"), 0);
    CHECK_EQ(etr_vkn_vis_stat("v_known"), 2); CHECK(etr_vkn_vis_stat("v_unknown") >= 1);
    rec_end_submit(r, NULL);
    CHECK(!vkn_vis_v_kind_ok(VKN_VIS_W_ONE) && vkn_vis_v_module_kind(3, VKN_VIS_W_ONE) == VK_NULL_HANDLE);   // no ballot on this mock device
    // the shading context: a condition in force -> not plain; RenderEnable(1) -> plain again
    etr_vkn_rec *s = rec_begin(7, 0);
    cond(7, 1, A(SURF + 32)); CHECK(!etr_vkn_vis_draw_plain(s)); draw(s, 1); CHECK(!etr_vkn_vis_draw_plain(s));
    enable(7, 1); CHECK(etr_vkn_vis_draw_plain(s));
    rec_end_submit(s, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_vis_census();
}
static void test_w_one(void) {   // kind 2 with ballot: the ONE module, variant 3; without it (test_w2) the decision falls back to kind 0
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_W", "2", 1);
    mk_api_version = VK_API_VERSION_1_2; g_ballot = 1;
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0); etr_vkn_vis_writer w;
    reset(5); wdraw(r, 300, 0, &w); report(5, A(SURF));
    reset(5); CHECK(wdraw(r, 300, 0, &w)); report(5, A(SURF + 32));
    CHECK(vkn_vis_v_kind_ok(VKN_VIS_W_ONE)); CHECK(w.variant == 3 && w.fs == vkn_vis_v_module_kind(3, VKN_VIS_W_ONE)); CHECK_EQ(etr_vkn_vis_stat("w_kind2"), 1);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
static void test_w2(void) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_W", "2", 1);
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0); etr_vkn_vis_writer w;
    reset(5); wdraw(r, 300, 0, &w); report(5, A(SURF));
    reset(5); CHECK(wdraw(r, 300, 0, &w)); report(5, A(SURF + 32));
    CHECK(w.variant == 1 && w.fs == vkn_vis_v_module(3)); CHECK_EQ(etr_vkn_vis_stat("w_kind0"), 1);
    rec_end_submit(r, NULL);
}
// ================================================================================================================ [3.5 26.11] A/B inside one run
static void test_ab(void) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_AB", "0x12", 1);
    setup(1, 1); install();
    etr_vkn_vis_writer w;
    for (int f = 0; f < 4; f++) {
        g_presents = (uint64_t)f;   // even: class 1 ("в", writer 0), odd: class 4 ("б")
        etr_vkn_rec *r = rec_begin(5, 0);
        CHECK_EQ(g_tag[5], f & 1 ? 4u : 1u);
        reset(5); wdraw(r, 300, 0, &w); report(5, A(SURF));
        reset(5); const int got = wdraw(r, 300, 0, &w); report(5, A(SURF + 32));
        CHECK_EQ(got, !(f & 1));
        rec_end_submit(r, NULL);
        etr_vkn_rec *s = rec_begin(7, 0);
        CHECK_EQ(g_tag[7], f & 1 ? 4u : 1u);
        const int before = count_ops(s->cb, MK_E_BEGIN_COND);
        cond(7, 1, A(SURF + 32));
        CHECK_EQ(etr_vkn_vis_draw_plain(s), f & 1);   // "б": the condition is not applied
        draw(s, 1);
        CHECK_EQ(count_ops(s->cb, MK_E_BEGIN_COND) - before, f & 1 ? 0 : 1);
        enable(7, 1);
        rec_end_submit(s, NULL);
    }
    CHECK_EQ(g_tag_names, 1);
    CHECK(etr_vkn_vis_stat("ab_b") >= 2); CHECK_EQ(etr_vkn_vis_stat("cond_ab"), 2); CHECK_EQ(etr_vkn_vis_stat("cond_v"), 2);
    // "б" frames list their brackets visible: pred of slot 1 is 1 after an odd frame (the fold is played by no one here: the list says so)
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_vis_census();
}
static void test_ab5(void) {   // [3.8 26.11] classes 4 "б" and 5 "б unsorted": the sort is told which recordings to leave in place
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_AB", "0x30", 1);
    setup(1, 1); install();
    for (int f = 0; f < 2; f++) {
        g_presents = (uint64_t)f;
        etr_vkn_rec *r = rec_begin(5, 0);
        CHECK_EQ(g_tag[5], f ? 5u : 4u); CHECK_EQ(etr_vkn_vis_sort_off(5), f);
        etr_vkn_vis_writer w; reset(5); CHECK(!wdraw(r, 300, 0, &w)); report(5, A(SURF));
        rec_end_submit(r, NULL);
    }
    CHECK_EQ(etr_vkn_vis_sort_off(99), 0);
}
static void test_ab_a(void) {   // A/B needs "в": with "а" in effect the classes are off (a red line), nothing tagged
    setenv("DM_VK_NATIVE_VIS", "1", 1); setenv("DM_VK_NATIVE_VIS_AB", "0x12", 1);
    setup(1, 1); install();
    g_tag[5] = 99; etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_scheme(), 1); CHECK_EQ(g_tag[5], 99);
    rec_end_submit(r, NULL);
}

// [3.5b 26.11] VIS=2: the CPU check of each list entry (named violations) and a slot listed twice in one recording (the later decides)
static void test_v2check(void) {
    setenv("DM_VK_NATIVE_VIS", "2", 1);
    setup(1, 1); install();
    // brackets: 0 visible, 1 visible, 2 hidden, 3 = slot 1 again, hidden (supersedes 1), 4 visible but its writer "lost" (the GPU played
    // without its flag: a violation the check must name), 5 visible
    static const uint32_t samples[6] = {3, 2, 0, 0, 4, 1}, slots[6] = {0, 1, 2, 1, 4, 5};
    for (int f = 0; f < 2; f++) {
        etr_vkn_rec *r = rec_begin(5, 0);
        g_nv = 0;
        for (int b = 0; b < 6; b++) {
            reset(5); g_vstamp[g_nv] = 0; int asked = 0;
            vdraw(r, samples[b], &asked);
            g_vvis[g_nv++] = samples[b] != 0 && b != 4;   // (bracket 4: the flag never lands)
            report(5, A(SURF + slots[b] * 32));
        }
        memset((uint8_t *)vkn_vis_test_buf("list") + ((5 * VKN_MT_RING) * VKN_VIS_LIST_MAX + 6) * 16, 0, 16);
        if (f) { const uint32_t *list = vkn_vis_test_buf("list"); const uint32_t base = (5 * VKN_MT_RING) * VKN_VIS_LIST_MAX;
                 CHECK((list[(base + 1) * 4 + 3] & 2u) != 0 && (list[(base + 3) * 4 + 3] & 2u) == 0); }   // entry 1 superseded by entry 3
        rec_end_submit(r, f ? v_gpu : NULL);
    }
    CHECK(etr_vkn_vis_stat("v_dup") >= 1);
    const uint32_t *pred = vkn_vis_test_buf("pred");
    CHECK(pred[1] == 0);   // the later bracket of slot 1 (hidden) decided
    // the slot comes round again: the CPU check reads the entries of the second recording
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_stat("vc_viol"), 1); CHECK(etr_vkn_vis_stat("vc_checked") >= 5); CHECK_EQ(etr_vkn_vis_stat("vc_viol_w"), 1);
    CHECK_EQ(etr_vkn_vis_stat("vc_viol_prevvis"), 0);   // (the entry before it - slot 1 again - counted 0)
    CHECK_EQ(etr_vkn_vis_stat("vc_viol_small"), 1);
    rec_end_submit(r, NULL);
    vkn_vis_cmp m; CHECK_EQ(vkn_vis_v_cmp(&m), 0); CHECK_EQ(m.violations, 1);   // the fold's own count agrees (the test plays it)
    etr_vkn_vis_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}

// ================================================================================================================ [1.2 27.11] timestamps from the CPU
static void rep_ts(int ctx, uint64_t a) { NAT("nvnCommandBufferReportCounter", f_rep)(g_nvncb[ctx], NVN_COUNTER_TYPE_TIMESTAMP, a); }
static void test_ts_cpu(void) {
    // the conversion: ns x 384 / 625 exactly, no overflow near 2^64
    CHECK_EQ(vkn_vis_ns_to_nvn(625), 384); CHECK_EQ(vkn_vis_ns_to_nvn(1000000000ull), 614400000ull); CHECK_EQ(vkn_vis_ns_to_nvn(624), 383);
    CHECK(vkn_vis_ns_to_nvn(~0ull) == (uint64_t)((unsigned __int128)~0ull * 384 / 625));
    setenv("DM_VK_NATIVE_VIS", "1", 1); unsetenv("DM_VK_NATIVE_TS");
    setup(1, 1); install();
    uint64_t prev = 0;
    for (int f = 0; f < 3; f++) {
        memset(g_mem + TSA, 0xee, 32);
        etr_vkn_rec *r = rec_begin(5, 0); const VkCommandBuffer cb = r->cb;
        if (!f) { CHECK_EQ(etr_vkn_vis_stat("tssrc"), 1); CHECK_EQ(etr_vkn_vis_scheme(), 1); }
        const int s0 = g_sortf;
        value(5, 0x10, A(TSA));   // W_BeginRec's stamp: written now
        CHECK_EQ(u64(TSA), 0x10); const uint64_t t0 = u64(TSA + 8); CHECK(t0 != 0 && t0 >= prev);
        draw(r, 1); CHECK(r->in_pass);
        rep_ts(5, A(TSB));        // a TIMESTAMP counter report inside the pass: written now, the pass stays open, nothing held is flushed
        CHECK(r->in_pass); CHECK_EQ(u64(TSB), 0); CHECK(u64(TSB + 8) >= t0);
        if (f == 1) { const struct timespec d = {0, 3000000}; nanosleep(&d, NULL); }
        value(5, 0, A(TSB));      // W_EndSubmit's
        const uint64_t t1 = u64(TSB + 8); CHECK(t1 >= t0); CHECK_EQ(u64(TSB), 0);
        if (f == 1) CHECK(t1 - t0 >= 3000000ull * 384 / 625);   // (the CPU clock in NVN ticks)
        CHECK_EQ(g_sortf, s0);
        rec_end_submit(r, NULL);
        CHECK_EQ(count_ops(cb, MK_E_TIMESTAMP) + count_ops(cb, MK_E_DISPATCH) + count_ops(cb, MK_E_COPY_Q) + count_ops(cb, MK_E_COPY_BUF) + count_ops(cb, MK_E_FILL_BUF) +
                 count_ops(cb, MK_E_BARRIER) + count_ops(cb, MK_E_PUSH), 0);
        CHECK_EQ(u64(TSB + 8), t1);   // (nothing on the GPU wrote over it)
        prev = t1;
    }
    vkn_vis_stats st; vkn_vis_stats_get(&st);
    CHECK_EQ(st.ts, 0); CHECK_EQ(st.ts_noroom, 0); CHECK_EQ(st.ts_dispatches, 0); CHECK_EQ(st.flushes, 0); CHECK_EQ(st.flush_barriers, 0);
    CHECK_EQ(etr_vkn_vis_stat("ts_cpu"), 9); CHECK_EQ(etr_vkn_vis_stat("ts"), 0); CHECK_EQ(etr_vkn_vis_stat("ts_fail"), 0);
    // an address outside our pools: not written, counted (as the old path)
    etr_vkn_rec *r = rec_begin(5, 0);
    memset(g_main + 0x100, 0x5a, 16);
    value(5, 7, (uint64_t)(uintptr_t)(g_main + 0x100));
    CHECK_EQ(g_main[0x100], 0x5a); CHECK_EQ(etr_vkn_vis_stat("unmapped"), 1);
    // other entries still record as before: a surface query of scheme "а" next to a CPU stamp
    reset(5); draw(r, 4); report(5, A(SURF + 3 * 32)); value(5, 0x10, A(TSA));
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_vis_census();
}
static void test_ts_check(void) {   // DM_VK_NATIVE_TS=2: the GPU path + the CPU times compared when the slot comes round
    setenv("DM_VK_NATIVE_VIS", "0", 1); setenv("DM_VK_NATIVE_TS", "2", 1);
    setup(1, 1); install();
    for (int f = 0; f < 6; f++) {   // slots 0 1 0 1 ...: the first recording of each grows its timestamp pool ({value, 0}), the rest are real
        etr_vkn_rec *r = rec_begin(5, (uint32_t)f & 1);
        if (!f) CHECK_EQ(etr_vkn_vis_stat("tssrc"), 2);
        const int s0 = g_sortf;
        value(5, 0x10, A(TSA)); draw(r, 1); rep_ts(5, A(OTHER)); value(5, 0, A(TSB));
        CHECK_EQ(g_sortf, s0 + 3);   // (the old path: the held draws go first)
        if (f >= 2) CHECK_EQ(count_ops(r->cb, MK_E_TIMESTAMP), 3);
        rec_end_submit(r, ts_gpu);
        if (f >= 2) { CHECK(u64(TSA + 8) != 0 && u64(TSB + 8) > u64(TSA + 8)); }   // the game got the GPU times
    }
    // checked so far: the recordings of f = 2, 3 (at the begins of f = 4, 5); the step between f = 2 and f = 3 too
    CHECK_EQ(etr_vkn_vis_stat("vt_rec"), 2); CHECK_EQ(etr_vkn_vis_stat("vt_stamps"), 6); CHECK_EQ(etr_vkn_vis_stat("vt_nores"), 0);
    CHECK_EQ(etr_vkn_vis_stat("vt_cpu_back") + etr_vkn_vis_stat("vt_gpu_back") + etr_vkn_vis_stat("vt_order"), 0);
    CHECK_EQ(etr_vkn_vis_stat("vt_x"), 1); CHECK_EQ(etr_vkn_vis_stat("vt_x_cpu_back") + etr_vkn_vis_stat("vt_x_gpu_back") + etr_vkn_vis_stat("vt_x_order"), 0);
    CHECK(etr_vkn_vis_stat("vt_gpu_span") > 0);
    // a broken GPU result: the second stamp of the slot-0 recording (f = 4) put before the first
    uint32_t *out = vkn_vis_test_buf("out"); CHECK(out != NULL);
    if (out) { const uint32_t reg = 5 * VKN_MT_RING + 0; out[(reg * VKN_VIS_TS_MAX + 1) * 4 + 2] = 1; out[(reg * VKN_VIS_TS_MAX + 1) * 4 + 3] = 0; }
    etr_vkn_rec *r = rec_begin(5, 0);
    CHECK_EQ(etr_vkn_vis_stat("vt_rec"), 3);   // (f = 4 now; f = 5 waits for its slot's next begin)
    CHECK_EQ(etr_vkn_vis_stat("vt_x"), 2);
    CHECK_EQ(etr_vkn_vis_stat("vt_gpu_back"), 1); CHECK_EQ(etr_vkn_vis_stat("vt_order"), 1); CHECK_EQ(etr_vkn_vis_stat("vt_cpu_back"), 0);
    rec_end_submit(r, ts_gpu);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_vis_census();
}
static void test_ts_drs(void) {   // the game's DRS on: the GPU times by default
    g_drs = 1; setenv("DM_VK_NATIVE_VIS", "0", 1); unsetenv("DM_VK_NATIVE_TS");
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0); CHECK_EQ(etr_vkn_vis_stat("tssrc"), 0);
    rec_end_submit(r, NULL);
}
static void test_ts_drs_env(void) {   // ... unless DM_VK_NATIVE_TS says otherwise
    g_drs = 1; setenv("DM_VK_NATIVE_VIS", "0", 1); setenv("DM_VK_NATIVE_TS", "1", 1);
    setup(1, 1); install();
    etr_vkn_rec *r = rec_begin(5, 0); CHECK_EQ(etr_vkn_vis_stat("tssrc"), 1);
    rec_end_submit(r, NULL);
}

// ================================================================================================================ [2.2 27.11] the counter
// The mock lacks the two indirect commands: logged as a draw of no indices / a dispatch (the validator checks pass, pipelines, sets).
void vkCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexedIndirect", MK_E_DRAW_IDX); e->u[0] = 0; e->u[1] = n; e->u[2] = 0; e->a[3] = MK_H(b); e->off[0] = off; e->u[5] = stride;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDrawIndexedIndirect: dead buffer");
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDispatchIndirect", MK_E_DISPATCH); e->a[3] = MK_H(b); e->off[0] = off; e->u[7] = 1;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDispatchIndirect: dead buffer");
    pthread_mutex_unlock(&mk_mu);
}
static uint32_t g_fsrc[4][5]; static uint64_t g_fsrc_a[4];
static const uint32_t *fsrc(uint64_t a) { for (int i = 0; i < 4; i++) if (g_fsrc_a[i] == a) return g_fsrc[i]; return NULL; }
// pure: the apply / the check of vkn_vis_c_model (the shader's rule) on a hand-made region
static void test_fold_pure(void) {
    enum { CAP = 8 }; static uint32_t w[VKN_VIS_C_HDR + 10 * CAP], pred[VKN_VIS_SLOTS];
    for (int m = 1; m <= 2; m++) {
        memset(w, 0, sizeof w); memset(pred, 0, sizeof pred); w[3] = 7; w[4] = CAP; pred[3] = 1; pred[4] = 0; pred[9] = 5;
        uint32_t *e = w + VKN_VIS_C_HDR, *rc = w + VKN_VIS_C_HDR + 4 * CAP, *sh = w + VKN_VIS_C_HDR + 9 * CAP;
        for (int i = 0; i < 7; i++) { rc[5 * i] = 10 + (uint32_t)i; rc[5 * i + 1] = 1; }
        // 0 none, 1 slot 3 (visible), 2 slot 4 (hidden), 3 inverted 4 (visible), 4 inverted 3 (hidden), 5 a source + slot 4 (hidden), 6 a slot past the buffer (visible)
        e[4 * 1] = 3 + 1; e[4 * 2] = 4 + 1; e[4 * 3] = (4 + 1) | 1u << 31; e[4 * 4] = (3 + 1) | 1u << 31; e[4 * 5] = 4 + 1; e[4 * 6] = VKN_VIS_SLOTS + 7;
        g_fsrc_a[0] = 0x1234567890ull; for (int k = 0; k < 5; k++) g_fsrc[0][k] = 100 + (uint32_t)k;
        e[4 * 5 + 1] = 0x34567890u; e[4 * 5 + 2] = 0x12u;
        vkn_vis_cst st; memset(&st, 0, sizeof st);
        vkn_vis_c_model(w, pred, m, 1, fsrc, &st);
        CHECK_EQ(st.vis, 3); CHECK_EQ(st.hidden, 3); CHECK_EQ(st.copied, 1);
        CHECK_EQ(st.vis_idx, 11 + 13 + 16); CHECK_EQ(st.hid_idx, 12 + 14 + 100);   // [5.1 29.11] the index counts (the copy's word 0 for entry 5)
        CHECK_EQ(rc[5 * 5], 100); CHECK_EQ(rc[5 * 5 + 2], 102); CHECK_EQ(rc[5 * 5 + 4], 104);   // the copy
        static const uint32_t want1[7] = {1, 1, 0, 1, 0, 0, 1};
        for (int i = 0; i < 7; i++) {
            if (m == 1) CHECK_EQ(rc[5 * i + 1], want1[i]);   // (the copy's 101 -> 0: hidden)
            else { CHECK_EQ(rc[5 * i + 1], i == 5 ? 101u : 1u); if (i) CHECK_EQ(sh[i], want1[i]); }   // verify: records untouched, the verdicts in the shadows
        }
        if (m == 2) {   // the check: nothing changed -> 0; pred[3] changed -> the two entries of slot 3; the source changed -> stale
            memset(&st, 0, sizeof st); vkn_vis_c_model(w, pred, m, 3, fsrc, &st); CHECK_EQ(st.checked, 7); CHECK_EQ(st.mismatch, 0); CHECK_EQ(st.stale, 0);
            pred[3] = 0; g_fsrc[0][2] = 7;
            memset(&st, 0, sizeof st); vkn_vis_c_model(w, pred, m, 3, fsrc, &st); CHECK_EQ(st.mismatch, 2); CHECK_EQ(st.stale, 1);
        }
    }
}
// a shading draw as hle_etr_vkn_draw.c writes it with the counter: the record ({3, 1, 0, 0, 0}), its condition, the indirect draw
static int g_fold_drawn;
static int fdraw(etr_vkn_rec *r) {
    etr_vkn_rec_inside_pass(r);
    vkCmdBindIndexBuffer(r->cb, g_pool->buf, g_pool->buf_off, VK_INDEX_TYPE_UINT16);
    uint32_t cw = 0, *w, k; VkBuffer b; VkDeviceSize o;
    const int fm = etr_vkn_vis_draw_fold(r, &cw), fd = fm && !etr_vkn_vis_fold_take(r->ctx, 1, &b, &o, &w, &k);
    if (fd) { w[0] = 3; w[1] = 1; w[2] = w[3] = w[4] = 0; etr_vkn_vis_fold_cond(r->ctx, k, cw, 0); }
    if (fd && fm == 1) etr_vkn_vis_draw_fold_taken(r);
    else if (etr_vkn_vis_draw_begin(r)) return 0;
    mk_draw_samples = 1;
    if (fd) { vkCmdDrawIndexedIndirect(r->cb, b, o, 1, 20); g_fold_drawn++; } else vkCmdDraw(r->cb, 3, 1, 0, 0);
    etr_vkn_vis_draw_end(r);
    return 1;
}
static int g_fmode;
static void f_gpu7(void) {   // the apply (and the verify check) of region (7, 0), with pred as the pre-pass fold left it
    uint32_t cap = 0, *w = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap); const uint32_t *pred = vkn_vis_test_buf("pred"); uint32_t *cs = vkn_vis_test_buf("cst");
    if (!w || !pred || !cs) return;
    vkn_vis_cst st; memset(&st, 0, sizeof st);
    vkn_vis_c_model(w, pred, g_fmode, 1, NULL, &st);
    if (g_fmode == 2) vkn_vis_c_model(w, pred, g_fmode, 3, NULL, &st);
    cs[0] += st.vis; cs[1] += st.hidden; cs[2] += st.checked; cs[3] += st.mismatch; cs[4] += st.stale; cs[5] += st.copied;
    { uint64_t v = ((uint64_t)cs[7] << 32 | cs[6]) + st.vis_idx, h = ((uint64_t)cs[9] << 32 | cs[8]) + st.hid_idx; cs[6] = (uint32_t)v; cs[7] = (uint32_t)(v >> 32); cs[8] = (uint32_t)h; cs[9] = (uint32_t)(h >> 32); }   // [5.1]
}
// one engine frame's pre-pass (context 5, brackets of slots 0..3 with samples 1, 0, 2, 0 - the writer and the fold played)
static const uint32_t k_fsamp[4] = {1, 0, 2, 0};
static void f_frame_pre(void) {
    etr_vkn_rec *r = rec_begin(5, 0);
    g_nv = 0;
    for (int b = 0; b < 4; b++) { reset(5); g_vstamp[g_nv] = 0; int asked = 0; vdraw(r, k_fsamp[b], &asked); g_vvis[g_nv++] = k_fsamp[b] != 0; report(5, A(SURF + (uint32_t)b * 32)); }
    memset((uint8_t *)vkn_vis_test_buf("list") + ((5 * VKN_MT_RING) * VKN_VIS_LIST_MAX + 4) * 16, 0, 16);   // (end marker for the test's fold)
    rec_end_submit(r, v_gpu);
}
static void test_fold(int cond_ext, int mode) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); char m[4]; snprintf(m, sizeof m, "%d", mode); setenv("DM_VK_NATIVE_VIS_FOLD", m, 1); g_fmode = mode;
    setup(1, cond_ext); install();
    for (int f = 0; f < 3; f++) {
        f_frame_pre();
        CHECK_EQ(etr_vkn_vis_scheme(), 3); CHECK_EQ(etr_vkn_vis_stat("fold"), mode);
        etr_vkn_rec *r = rec_begin(7, 0); const VkCommandBuffer cb = r->cb; const int drawn0 = g_fold_drawn;
        const int armed = count_ops(cb, MK_E_DISPATCH);
        CHECK_EQ(armed, f ? 1 : 0);   // frame 0: nobody took records in context 7 yet - not armed; that arms frame 1
        if (armed) { const mk_ev *d = last_op(cb, MK_E_DISPATCH); CHECK(d && d->u[7] == 1 && d->off[0] == 0); CHECK_EQ(count_ops(cb, MK_E_BEGIN_RP), 0); }   // (indirect, before any pass)
        for (int s = 0; s < 4; s++) { cond(7, 1, A(SURF + (uint32_t)s * 32)); CHECK(fdraw(r)); }
        enable(7, 1);
        const int blocks = count_ops(cb, MK_E_BEGIN_COND);
        CHECK_EQ(g_fold_drawn - drawn0, f ? 4 : 0);
        if (!f) CHECK_EQ(blocks, cond_ext ? 4 : 0);              // as before: a block a draw (or none: everything drawn)
        else CHECK_EQ(blocks, mode == 2 && cond_ext ? 4 : 0);    // 1: no conditional block at all; 2: the condition stays
        rec_end_submit(r, f ? f_gpu7 : NULL);
        CHECK_EQ(count_ops(cb, MK_E_DISPATCH), armed ? (mode == 2 ? 2 : 1) : 0);   // verify: + the check at the end
        if (f) {
            uint32_t cap = 0, *w = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
            CHECK(w != NULL && cap >= VKN_VIS_C_MIN);
            if (w) {
                CHECK_EQ(w[0], 1); CHECK_EQ(w[3], 4);
                for (int s = 0; s < 4; s++) {
                    const uint32_t *rc = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * (uint32_t)s, *e = w + VKN_VIS_C_HDR + 4ull * (uint32_t)s;
                    CHECK_EQ(e[0], (uint32_t)s + 1); CHECK_EQ(rc[0], 3);
                    CHECK_EQ(rc[1], mode == 1 ? (k_fsamp[s] != 0) : 1u);   // the hidden draws: instanceCount 0
                }
            }
        }
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_vis_cst q; CHECK_EQ(vkn_vis_c_gpu(&q), 0); CHECK_EQ(q.vis, 4); CHECK_EQ(q.hidden, 4); CHECK_EQ(q.mismatch, 0);
    CHECK_EQ(q.vis_idx, 12); CHECK_EQ(q.hid_idx, 12);   // [5.1 29.11] 3 indices a record
    if (mode == 2) CHECK_EQ(q.checked, 8);
    CHECK(etr_vkn_vis_stat("f_norec") >= 4);   // frame 0's four takes (not armed)
    etr_vkn_vis_census();
}
static void t_fold1(void) { test_fold(1, 1); }
static void t_fold1_noext(void) { test_fold(0, 1); }   // Mali / PowerVR: "в" without conditional rendering, through the counter only
static void t_fold2(void) { test_fold(1, 2); }
static void t_fold2_noext(void) { test_fold(0, 2); }
static void t_fold_off_noext(void) {   // DM_VK_NATIVE_VIS_FOLD=0 without the extension: "в" impossible -> "б", as before
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "0", 1);
    setup(1, 0); install();
    etr_vkn_rec *r = rec_begin(7, 0); CHECK_EQ(etr_vkn_vis_scheme(), 0); CHECK_EQ(etr_vkn_vis_stat("fold"), 0);
    cond(7, 1, A(SURF)); CHECK(fdraw(r)); CHECK_EQ(g_fold_drawn, 0);
    rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0);
}
// [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT: 70 records (every third under slot 1's condition - hidden), a series of the 10 at 60..69 drawn through
// the compaction: two pieces (60..63, 64..69: the apply's 64-record groups), each one vkCmdDrawIndexedIndirectCount at its compacted
// commands / count; the GPU played by the C models; the slot's next begin checks the pieces (visible 2 + 4, bad 0); a wrong count -> bad
typedef struct { VkBuffer b, cb; VkDeviceSize o, co; uint32_t max, stride; } dic_call;
static dic_call g_dic[8]; static int g_ndic;
static void VKAPI_CALL t_dic(VkCommandBuffer cmd, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t max, uint32_t stride) {
    (void)cmd; if (g_ndic < 8) g_dic[g_ndic++] = (dic_call){b, cbuf, o, co, max, stride};
}
static void cnt_gpu7(void) {
    uint32_t cap = 0, *w = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap); const uint32_t *pred = vkn_vis_test_buf("pred");
    if (!w || !pred) return;
    vkn_vis_cst st; memset(&st, 0, sizeof st);
    vkn_vis_c_model(w, pred, 1, 1, NULL, &st); vkn_vis_c_cnt_model(w);
}
static void t_runs_cnt_m(int mode) {   // [5.15е 1.12] mode 1 checks 1 recording in VKN_VIS_C_CHK_EVERY (here frame 1's), mode 2 every one
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1); setenv("DM_VK_NATIVE_RUNS_CNT", mode == 2 ? "2" : "1", 1); g_fmode = 1;
    mk_dic_fn = (PFN_vkVoidFunction)t_dic; dm_vk_indirect_count = 1;
    setup(1, 1); install();
    for (int f = 0; f < 3; f++) {
        f_frame_pre();
        etr_vkn_rec *r = rec_begin(7, 0);
        VkBuffer b = VK_NULL_HANDLE, b60 = VK_NULL_HANDLE; VkDeviceSize o = 0, o60 = 0; uint32_t *w, k; int ok = 0;
        for (uint32_t i = 0; i < 70; i++) {
            if (etr_vkn_vis_fold_take(7, 1, &b, &o, &w, &k)) continue;
            w[0] = 3; w[1] = 1; w[2] = 0; w[3] = 0; w[4] = i; ok++;
            if (i % 3 == 0) etr_vkn_vis_fold_cond(7, k, 2, 0);   // slot 1: no sample in the pre-pass
            if (i == 60) { b60 = b; o60 = o; }
        }
        if (f) {
            CHECK_EQ(ok, 70); CHECK_EQ(vkn_vis_c_cnt_mode(), mode);
            g_ndic = 0;
            const int rr = etr_vkn_vis_fold_run(7, r->cb, b60, o60, 10);
            if (mode == 2) CHECK_EQ(g_ndic, 0);
            else {
            CHECK_EQ(rr, 0);
            CHECK_EQ(g_ndic, 2);
            uint32_t cap = 0; (void)vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
            CHECK(g_dic[0].b == b60 && g_dic[0].cb == b60 && g_dic[0].max == 4 && g_dic[0].stride == 20);
            CHECK_EQ(g_dic[0].o, ((uint64_t)VKN_VIS_C_HDR + 11ull * cap + 5ull * 60) * 4); CHECK_EQ(g_dic[0].co, ((uint64_t)VKN_VIS_C_HDR + 16ull * cap + 60) * 4);
            CHECK_EQ(g_dic[1].max, 6); CHECK_EQ(g_dic[1].o, ((uint64_t)VKN_VIS_C_HDR + 11ull * cap + 5ull * 64) * 4);
            CHECK_EQ(etr_vkn_vis_fold_run(7, r->cb, VK_NULL_HANDLE, o60, 10), -1);   // (not the counter's region: the caller draws)
            }
        }
        rec_end_submit(r, f ? cnt_gpu7 : NULL);
        if (f) {
            uint32_t cap = 0, *w7 = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
            CHECK(w7 != NULL);
            if (w7) {
                const uint32_t *cn = w7 + VKN_VIS_C_HDR + 16ull * cap, *oc = w7 + VKN_VIS_C_HDR + 11ull * cap;
                CHECK_EQ(cn[60], 2); CHECK_EQ(cn[64], 4);
                CHECK_EQ(oc[5 * 60 + 4], 61); CHECK_EQ(oc[5 * 61 + 4], 62);   // (in order: firstInstance = the record)
                CHECK_EQ(oc[5 * 64 + 4], 64); CHECK_EQ(oc[5 * 65 + 4], 65); CHECK_EQ(oc[5 * 66 + 4], 67); CHECK_EQ(oc[5 * 67 + 4], 68);
                if (f == 2) w7[VKN_VIS_C_HDR + 16ull * cap + 64] = 5;   // a wrong count: the next begin says bad
            }
        }
    }
    etr_vkn_rec *r = rec_begin(7, 0); rec_end_submit(r, NULL);   // (the check of frame 2)
    vkn_vis_stats s; vkn_vis_stats_get(&s);
    CHECK_EQ(s.n_runs, 2); CHECK_EQ(s.n_pieces, 4); CHECK_EQ(s.n_recs, 20);
    if (mode == 2) { CHECK_EQ(s.n_chk_pieces, 4); CHECK_EQ(s.n_chk_recs, 20); CHECK_EQ(s.n_chk_vis, 12); CHECK_EQ(s.n_chk_bad, 1); }
    else { CHECK_EQ(s.n_chk_pieces, 2); CHECK_EQ(s.n_chk_recs, 10); CHECK_EQ(s.n_chk_vis, 6); CHECK_EQ(s.n_chk_bad, 0); }   // (frame 2's bad count not checked)
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_vis_census();
}
static void t_runs_cnt(void) { t_runs_cnt_m(1); }
static void t_runs_cnt2(void) { t_runs_cnt_m(2); }
static void t_fold_grow(void) {   // more records than the region holds: refused (counted), the next begin of the slot grows; a quiet stretch disarms
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1); g_fmode = 1;
    setup(1, 1); install();
    f_frame_pre();
    for (int f = 0; f < 3; f++) {
        etr_vkn_rec *r = rec_begin(7, 0);
        int ok = 0, no = 0; VkBuffer b; VkDeviceSize o; uint32_t *w, k;
        for (int i = 0; i < 1100; i++) { if (!etr_vkn_vis_fold_take(7, 1, &b, &o, &w, &k)) { w[0] = 3; w[1] = 1; ok++; } else no++; }
        if (f == 0) CHECK_EQ(ok, 0);    // not armed (the need noted: 1100)
        if (f >= 1) CHECK_EQ(ok, 1100); // armed with room for the need + a quarter
        (void)no;
        rec_end_submit(r, NULL);
    }
    vkn_vis_stats s; vkn_vis_stats_get(&s);
    CHECK(s.c_noarm >= 1); CHECK(s.c_grown >= 1); CHECK_EQ(s.c_disarm, 0); CHECK_EQ(s.c_full, 0);
    {   // a recording that needs more than the slot holds: the rest refused (full), the slot grows at its next begin
        etr_vkn_rec *r = rec_begin(7, 0); uint32_t cap = 0; vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
        int ok = 0; VkBuffer b; VkDeviceSize o; uint32_t *w, k;
        for (uint32_t i = 0; i < cap + 10; i++) ok += !etr_vkn_vis_fold_take(7, 1, &b, &o, &w, &k);
        CHECK_EQ(ok, (int)cap); rec_end_submit(r, NULL);
        vkn_vis_stats_get(&s); CHECK_EQ(s.c_full, 10);
        r = rec_begin(7, 0); uint32_t cap2 = 0; vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap2); CHECK(cap2 > cap); rec_end_submit(r, NULL);
    }
    for (int f = 0; f < VKN_VIS_C_KEEP + 2; f++) { etr_vkn_rec *r = rec_begin(7, (uint32_t)f & 1); rec_end_submit(r, NULL); }   // nothing taken: disarmed
    vkn_vis_stats_get(&s); CHECK(s.c_disarm >= 1);
    etr_vkn_rec *r = rec_begin(7, 0); CHECK_EQ(count_ops(r->cb, MK_E_DISPATCH), 0); rec_end_submit(r, NULL);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}

// two threads take records of one recording at once (src-parrec cuts OPAQUE into pieces on worker threads): every index once, all written
static uint8_t g_fmt_seen[VKN_VIS_C_MAX];
static void *fold_taker(void *u) {
    (void)u; VkBuffer b; VkDeviceSize o; uint32_t *w, k;
    for (int i = 0; i < 300; i++) if (!etr_vkn_vis_fold_take(7, 1, &b, &o, &w, &k)) { w[0] = 3; w[1] = 1; __atomic_add_fetch(&g_fmt_seen[k], 1, __ATOMIC_RELAXED); etr_vkn_vis_fold_cond(7, k, 1, 0); }
    return NULL;
}
static void t_fold_mt(void) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1); g_fmode = 1;
    setup(1, 1); install();
    f_frame_pre();
    etr_vkn_rec *r = rec_begin(7, 0); VkBuffer b; VkDeviceSize o; uint32_t *w, k;
    for (int i = 0; i < 600; i++) etr_vkn_vis_fold_take(7, 1, &b, &o, &w, &k);   // (not armed: the need noted)
    rec_end_submit(r, NULL);
    r = rec_begin(7, 0);
    pthread_t t1, t2; pthread_create(&t1, NULL, fold_taker, NULL); pthread_create(&t2, NULL, fold_taker, NULL); pthread_join(t1, NULL); pthread_join(t2, NULL);
    int ones = 0; for (int i = 0; i < 600; i++) ones += g_fmt_seen[i] == 1;
    CHECK_EQ(ones, 600);
    rec_end_submit(r, NULL);
    uint32_t cap = 0; const uint32_t *rw = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
    CHECK(rw != NULL); if (rw) { CHECK_EQ(rw[3], 600); CHECK_EQ(rw[0], (600 + 63) / 64); for (uint32_t i = 0; i < 600; i++) CHECK_EQ(rw[VKN_VIS_C_HDR + 4 * i], 1); }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}

// [fast40] P3 parrec split on OPAQUE (ctx 7 -> tail ETR_CTX_TAIL0+1 = 22) under VIS_FOLD=1:
// Part A's fold header w[0]/w[3] must NOT be clobbered when the tail buffer begins on the same ring slot;
// also verify vkn_vis_c_begin barrier includes GEOMETRY_SHADER_BIT (for native culling GS at TRICULL=0).
static void test_fold_split(int split_on) {
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1);
    setenv("DM_VK_NATIVE_VIS_SPLIT", split_on ? "1" : "0", 1);
    g_fmode = 1;
    setup(1, 1); install();
    f_frame_pre();
    // Frame 0: arm context 7
    etr_vkn_rec *r = rec_begin(7, 0);
    for (int s = 0; s < 4; s++) { cond(7, 1, A(SURF + (uint32_t)s * 32)); CHECK(fdraw(r)); }
    enable(7, 1);
    rec_end_submit(r, NULL);
    // Frame 1: Part A records 4 conditional draws on ctx 7, then splits into tail buffer (tail = 22) with 0 draws
    f_frame_pre();
    r = rec_begin(7, 0);
    const VkCommandBuffer cb_a = r->cb;
    // verify GEOMETRY_SHADER_BIT in vkn_vis_c_begin barrier (srcStageMask)
    { int has_gs = 0;
      for (uint64_t q = g_since; q < mk_seq; q++) {
          const mk_ev *e = mk_ev_at(q);
          if (e && e->cb == cb_a && e->op == MK_E_BARRIER && (e->u[0] & VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT)) has_gs = 1;
      }
      CHECK(has_gs); }
    for (int s = 0; s < 4; s++) { cond(7, 1, A(SURF + (uint32_t)s * 32)); CHECK(fdraw(r)); }
    enable(7, 1);
    etr_vkn_rec_outside_pass(r);
    etr_vkn_vis_rec_end(r);
    // Part A's fold header right after Part A ends: w[0]=1, w[3]=4
    uint32_t cap = 0, *wa = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
    CHECK(wa != NULL); if (wa) { CHECK_EQ(wa[0], 1); CHECK_EQ(wa[3], 4); }
    // Now P3 opens the tail buffer (ctx 7's recorder continues on tail = 22, same ring slot 0) BEFORE Part A is submitted!
    VkCommandBuffer cb_t = new_cb();
    r->cb = cb_t;
    etr_vkn_vis_rec_split_begin(r, cb_t, 0, 22);
    etr_vkn_rec_outside_pass(r);
    etr_vkn_vis_rec_end(r);
    vkEndCommandBuffer(cb_a); vkEndCommandBuffer(cb_t);
    // Part A's header must STILL be {1, 4} when VIS_SPLIT=1 (at =0 it is clobbered to {0, 0}!)
    wa = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), 0, &cap);
    CHECK(wa != NULL);
    if (wa) {
        if (split_on) { CHECK_EQ(wa[0], 1); CHECK_EQ(wa[3], 4); CHECK(etr_vkn_vis_test_rec(22) != NULL); }
        else { CHECK_EQ(wa[0], 0); CHECK_EQ(wa[3], 0); }
    }
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb_a};
    const VkSubmitInfo si2 = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb_t};
    vkn_queue_lock();
    CHECK_EQ(vkQueueSubmit(vkn_device()->queue, 1, &si, VK_NULL_HANDLE), VK_SUCCESS);
    CHECK_EQ(vkQueueSubmit(vkn_device()->queue, 1, &si2, VK_NULL_HANDLE), VK_SUCCESS);
    vkn_queue_unlock();
    r->cb = VK_NULL_HANDLE;
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
static void t_fold_split(void) { test_fold_split(1); }
static void t_fold_split0(void) { test_fold_split(0); }

static int run_child(void (*fn)(void), const char *name) {
    fflush(stdout); fflush(stderr);
    const pid_t p = fork();
    if (!p) { g_checks = g_fails = 0; fn(); printf("%s: %d checks, %d failed\n", name, g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0); }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
}
#ifndef ETR_VKN_POL41
int main(void) {
    test_pure();
    int bad = 0;
    bad += run_child(test_a, "scheme a");
    bad += run_child(test_b, "scheme b");
    bad += run_child(test_v, "scheme v (compared)");
    bad += run_child(test_noext, "no extension");
    bad += run_child(test_opsvis, "OPS_VIS bisect");
    bad += run_child(t_turnip, "class turnip");
    bad += run_child(t_stock, "class stock qualcomm");
    bad += run_child(t_unknown, "class unknown driver");
    bad += run_child(test_check, "mode 2 counting");
    bad += run_child(test_w, "writer kinds, WMIN, plain");
    bad += run_child(test_w_one, "writer kind 2 with ballot");
    bad += run_child(test_w2, "writer kind 2 without ballot");
    bad += run_child(test_ab, "A/B classes");
    bad += run_child(test_ab_a, "A/B under scheme a");
    bad += run_child(test_ab5, "A/B classes b / b unsorted");
    bad += run_child(test_v2check, "VIS=2 CPU check, duplicate slots");   // [3.5b 26.11]
    bad += run_child(test_ts_cpu, "timestamps from the CPU (TS=1)");           // [1.2 27.11]
    bad += run_child(test_ts_check, "timestamps GPU + check (TS=2)");
    bad += run_child(test_ts_drs, "timestamps with the DRS on");
    bad += run_child(test_ts_drs_env, "timestamps with the DRS on, TS=1");
    test_fold_pure();                                                           // [2.2 27.11]
    bad += run_child(t_fold1, "fold 2.2: counter, conditional rendering present");
    bad += run_child(t_fold1_noext, "fold 2.2: counter, no conditional rendering (Mali)");
    bad += run_child(t_fold2, "fold 2.2: verify");
    bad += run_child(t_fold2_noext, "fold 2.2: verify, no conditional rendering");
    bad += run_child(t_fold_off_noext, "fold 2.2 off, no conditional rendering");
    bad += run_child(t_fold_grow, "fold 2.2: full, grow, disarm");
    bad += run_child(t_runs_cnt, "runs cnt 5.4b: compaction pieces, check");   // [5.4б 30.11]
    bad += run_child(t_runs_cnt2, "runs cnt 5.15e: =2 checks every recording");   // [5.15е 1.12]
    bad += run_child(t_fold_mt, "fold 2.2: two threads take records of one recording");
    bad += run_child(t_fold_split, "fold fast40: P3 split keeps part A header + GS barrier");
    bad += run_child(t_fold_split0, "fold fast40: VIS_SPLIT=0 reproduces old clobber");
    printf("etr_vkn_vis_test: pure %d checks, %d failed; children failed %d -> %s\n", g_checks, g_fails, bad, g_fails || bad ? "FAILED" : "ok");
    return g_fails || bad ? 1 : 0;
}
#else
int main(void) {
    int bad = 0;
    bad += run_child(t_turnip, "class turnip"); bad += run_child(t_stock, "class stock qualcomm"); bad += run_child(t_unknown, "class unknown driver");
    bad += run_child(t_ldplayer, "class emulator driver"); bad += run_child(ts_stock, "model stock"); bad += run_child(ts_mali, "model mali");
    bad += run_child(ts_powervr, "model powervr"); bad += run_child(ts_xclipse, "model xclipse"); bad += run_child(ts_turnip, "model turnip on stock");
    printf("etr_vkn_vis_test (4.1 policy): children failed %d -> %s\n", bad, bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
#endif
