#include <time.h>
// [ETERNAL route B] Host test of package 2.3 (dm/host/hle_etr_vkn_draw.c) and 2.7 (hle_etr_vkn.c etr_vkn_old_layers_off) at DM_VK_NATIVE=1,
// x86 Linux (WSL gcc), on the whole route-B stack (frame 2.1, passes 2.4, state 2.2, compute / bindings 2.5, textures 1.5) over a fake
// main image (the 13 context globals and engine caches, the texture hook words) and the mock Vulkan with its COMMAND JOURNAL and its
// validator on (every submitted buffer replayed: commands legal inside / outside a pass, pipeline / pass compatibility, every set of the
// pipeline layout bound with a compatible layout, dynamic offsets count / alignment / range, vertex / index buffers bound, viewport /
// scissor inside the render area). The "HLE": the command-buffer functions keep a flag and return a handle; programs, texture and
// sampler pools are accepted; the draw entries of a buffer outside the contexts count their calls (they must run only for those).
//   draw      one frame: a graphics program (VS + FS: support, three per-draw uniform blocks, c1, a texture from a uniform word, the two
//             bindless pool arrays) and a depth-only VS program; OPAQUE draws 3 x DrawElements + DrawElementsIndirect, DEPTH_OCCLUSION 1;
//             expected: graphics pipelines, the heap sets once per command buffer (sets 0 / 1), the program set at 2 with 3 dynamic
//             offsets in binding order, a second equal draw binds nothing again (fast path), the 16-byte block of each draw in its own
//             ring copy (the bytes the descriptor + offset name are the draw's), vertex buffer 0 + 15, the index buffer; [хвосты 26.11] a 3D
//             pool program drawn (its pool array on the texture heap), byte indices widened into the ring; a missing bundle and an index
//             buffer in no pool dropped (counted, one red line each); END_FRAME's host
//             barrier (wave-1 tail b); the setters reach the dynamic state (scissor clamped into the target); the validator clean;
//             a buffer of no context -> the HLE's function;
//   cost0     DM_VK_NATIVE_COST=0: every draw binds its set, vertex and index buffers again;
//   pool3d0   [хвосты 26.11] DM_VK_NATIVE_POOL3D=0: the 3D pool program fails as at 2.3 (counted, red);
//   v         [хвосты 26.11] DM_VK_NATIVE_VIS=3 (scheme "в") + DM_VK_NATIVE_PROF=3: three pre-pass brackets of DEPTH_OCCLUSION - the first
//             not flagged (the context's first guess), the second drawn with the VARIANT pipeline (the vertex stage + 2.6's flag fragment
//             module, the layout with the writer's set at 3, that set bound with one dynamic offset: the validator checks the set
//             compatibility), the third with a program of its own fragment stage (writer_done 0 = unknown); 2.6's counters agree (known 1,
//             unknown 2); the draw-part probes sample 1 of 64 draws with the 16-byte update timed for its draw; a strip of byte indices
//             with primitive restart: 0xff -> 0xffff in the ring;
//   sets      etr_vkn_draw_spv_sets on a module: pool arrays -> sets 0 / 1 binding 0, the rest -> set 2, other sets untouched;
//   pc16      [3.7] DM_VK_NATIVE_PC16=1 (default): a program of real modules (tests/etr_vkn_pc16_synth.inc: VS block 8 read at row 0 and
//             at a dynamic row, FS block 8 only at row 0) - VS kept for its dynamic row, FS removed from the set layout; a draw before
//             any update pushes the game's row 0, three updates + draws push each update's 16 bytes to both stages (one 32-byte push),
//             the kept VS block names the game's memory itself (rows 1.. as they are; one set bind, the other draws take the fast path),
//             no copy made; then program A (its modules cannot be rewritten) reads the same address: the copy made then (d3, then d4);
//             the validator checks the push ranges / stages / compatibility; pc16_0 / pc16_2: =0 the ring as at 2.3 (rows 0 and 1 the
//             same values through the copy), =2 the ring + the comparison (0 mismatches), no pushes;
//   oldoff    2.7: at =1 the old path's switches are forced before every reader and logged; DM_VK_NATIVE_OLD_OFF=0 keeps them; at =2 / =0
//             nothing changes (the safe-mode rule: the old path stays the old path).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../hle_etr_vkn_merge.h"   // [3.6б]
#include "../hle_etr_vkn_vb1.h"    // [1.4 27.11]
#include "../hle_etr_vkn_pre2.h"   // [5.4 30.11]
#include "../hle_etr_vkn_rec1.h"   // [5.15 30.11]
#include "../hle_etr_vkn_vtx.h"    // [5.15д 1.12]
#include "../hle_etr_vkn_hiz.h"    // [5.4г 1.12]
#include "../hle_etr_vkn_shlib.h"  // [5.5f.6] etr_vkn_shlib_test_fail
#include <errno.h>
#include "../../gfx/vkn/vkn_hiz.h"
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/vkn/vkn_pool.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../hle_etr_vkn_rec.h"
#include "../hle_etr_vkn_rec_ops.h"
#include "../hle_etr_vkn_state.h"
#include "../hle_etr_vkn_draw.h"
#include "../hle_etr_vkn_vis.h"
#include "../hle_etr_vkn_prof.h"
#include "../../gfx/vkn/vkn_vis.h"
#include "../../gfx/vkn/vkn_mprof.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../hle_etr_vkn_sort.h"   // [3.6 / 3.8 26.11]
#include "../hle_etr_vkn_ncull.h"  // [3.15б 27.11]

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }
uint64_t nvn_dirty_event_head(void) { return 0; }
int nvn_dirty_event_read(uint64_t *cur, void *out, int max) { (void)cur; (void)out; (void)max; return 0; }
void (*nvn_dirty_fault_tap)(const void *addr, const void *uc);
static char g_dir[256];
const char *dm_vk_shader_directory(void) { return g_dir; }
void dm_nvn_frame_mark(void) {}
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
int etr_vkn_old_layers_off(char *log, size_t n);
int dm_vk_cond_render;   // [хвосты 26.11] the front end's VK_EXT_conditional_rendering (run_v sets it)
uint64_t etr_vkn_ops_stat(const char *n);
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {   // (the mock lacks it: package 2.5's compute builds ask the subgroup size)
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) ((VkPhysicalDeviceSubgroupProperties *)s)->subgroupSize = 64;
}
// the mock lacks it: logged as an indexed draw of no indices (the validator checks pipeline, pass, sets, buffers)
static int g_ind_draws;
void vkCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, uint32_t n, uint32_t stride) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexedIndirect", MK_E_DRAW_IDX); e->u[0] = 0; e->u[1] = n; e->u[2] = 0; e->a[3] = MK_H(b); e->off[0] = off; e->u[5] = stride;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDrawIndexedIndirect: dead buffer");
    g_ind_draws++; pthread_mutex_unlock(&mk_mu);
}
static int g_dyn_ref, g_dyn_cmp, g_dyn_wr, g_dyn_bias, g_dyn_lw; static float g_bias_clamp = -1;   // [5.1b 30.11] atomics / a lock: etr_vkn_ceil_test records on PARREC's worker threads too
static pthread_mutex_t g_dyn_mu = PTHREAD_MUTEX_INITIALIZER;
static void VKAPI_CALL t_ref(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v) { (void)c; (void)f; (void)v; __atomic_fetch_add(&g_dyn_ref, 1, __ATOMIC_RELAXED); }
static void VKAPI_CALL t_cmp(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v) { (void)c; (void)f; (void)v; __atomic_fetch_add(&g_dyn_cmp, 1, __ATOMIC_RELAXED); }
static void VKAPI_CALL t_wr(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v) { (void)c; (void)f; (void)v; __atomic_fetch_add(&g_dyn_wr, 1, __ATOMIC_RELAXED); }
static void VKAPI_CALL t_bias(VkCommandBuffer c, float a, float cl, float s) { (void)c; (void)a; (void)s; pthread_mutex_lock(&g_dyn_mu); if (cl > g_bias_clamp) g_bias_clamp = cl; pthread_mutex_unlock(&g_dyn_mu); __atomic_fetch_add(&g_dyn_bias, 1, __ATOMIC_RELAXED); }
static void VKAPI_CALL t_lw(VkCommandBuffer c, float w) { (void)c; (void)w; __atomic_fetch_add(&g_dyn_lw, 1, __ATOMIC_RELAXED); }

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0, CTX_N = 13, CTX_GLOBALS = 0x788ab20 };
static const uint32_t k_at[5] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const uint32_t k_words[5][4] = {{0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
                                       {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
static uint8_t *B; static uint8_t *g_ctx[CTX_N];

// ---- the "HLE" ----
typedef struct { int rec; uint64_t n; } hcb;
static int h_draws;
static void hle_begin(NVNcommandBuffer *c) { ((hcb *)c)->rec = 1; }
static NVNcommandHandle hle_end(NVNcommandBuffer *c) { hcb *o = (hcb *)c; o->rec = 0; return (NVNcommandHandle)(uintptr_t)c + (++o->n % 7) * 8; }
static void hle_submit(NVNqueue *q, int n, const NVNcommandHandle *h) { (void)q; (void)n; (void)h; }
static NVNsyncWaitResult hle_wait(const NVNsync *s, uint64_t t) { (void)s; (void)t; return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
static uint8_t hle_tinit(void *t, const void *b) { memcpy(t, b, sizeof(tex_t)); ((tex_t *)t)->magic = 0x584554; return 1; }
static void hle_tfini(void *t) { ((tex_t *)t)->magic = 0; }
static void hle_evsig(NVNevent *e, NVNeventSignalMode m, uint32_t v) { ev_t *o = (ev_t *)e; if (m == NVN_EVENT_SIGNAL_MODE_ADD) *o->val += v; else *o->val = v; }
static void hle_nop(void) {}
static uint8_t hle_pset(void *p, int n, const NVNshaderData *sd) { (void)p; (void)n; (void)sd; return 1; }
static uint8_t hle_pinit(void *p, const void *mp, ptrdiff_t off, int n) { (void)p; (void)mp; (void)off; (void)n; return 1; }
static void hle_treg(const void *tp, int id, const void *t, const void *v) { (void)tp; (void)id; (void)t; (void)v; }
static uint8_t hle_sinit(void *s, const void *b) { memcpy(&((samp_t *)s)->p, &((const samp_builder_t *)b)->p, sizeof(samp_par)); return 1; }
static void hle_sreg(const void *sp, int id, const void *s) { (void)sp; (void)id; (void)s; }
static void hle_draw(NVNcommandBuffer *c, NVNdrawPrimitive p, NVNindexType it, int n, NVNbufferAddress ib) { (void)c; (void)p; (void)it; (void)n; (void)ib; h_draws++; }
static void *red_stub = (void *)0x1;
static void *i_begin = (void *)hle_begin, *i_end = (void *)hle_end, *i_submit = (void *)hle_submit, *i_qfence = (void *)hle_nop, *i_cbfence = (void *)hle_nop,
            *i_flush = (void *)hle_nop, *i_wait = (void *)hle_wait, *i_qwait = (void *)hle_nop, *i_waitev = (void *)hle_nop, *i_evsig = (void *)hle_evsig,
            *i_acq = (void *)hle_nop, *i_pres = (void *)hle_nop, *i_setrt = (void *)hle_nop, *i_clc = (void *)hle_nop, *i_clds = (void *)hle_nop,
            *i_tinit = (void *)hle_tinit, *i_tfini = (void *)hle_tfini, *i_ftex, *i_pset = (void *)hle_pset, *i_tpinit = (void *)hle_pinit, *i_treg = (void *)hle_treg,
            *i_spinit = (void *)hle_pinit, *i_sinit = (void *)hle_sinit, *i_sreg = (void *)hle_sreg, *i_draw = (void *)hle_draw, *i_drawi = (void *)hle_nop, *i_vbs = (void *)hle_nop, *i_ubu = (void *)hle_nop,
            *i_prog = (void *)hle_nop, *i_ubos = (void *)hle_nop, *i_ubo = (void *)hle_nop, *i_sc = (void *)hle_nop, *i_vp = (void *)hle_nop, *i_sref = (void *)hle_nop,
            *i_poff = (void *)hle_nop, *i_lw = (void *)hle_nop, *i_prst = (void *)hle_nop, *i_dbnd = (void *)hle_nop, *i_bpoly = (void *)hle_nop, *i_bar = (void *)hle_nop,
            *i_rst = (void *)hle_nop, *i_rep = (void *)hle_nop,   // [хвосты 26.11] package 2.6's counter entries
            *i_cnd = (void *)hle_nop, *i_ren = (void *)hle_nop,   // [2.2 27.11] its condition entries
            *i_disp = (void *)hle_nop;   // [С4/1 26.11] package 2.5's dispatch (run_reuse)
static void resolve_all(void) {
    i_ftex = red_stub;
    struct { const char *n; void **p; int impl; } r[] = {
        {"nvnCommandBufferBeginRecording", &i_begin, 1}, {"nvnCommandBufferEndRecording", &i_end, 1}, {"nvnQueueSubmitCommands", &i_submit, 1},
        {"nvnQueueFenceSync", &i_qfence, 1}, {"nvnCommandBufferFenceSync", &i_cbfence, 1}, {"nvnQueueFlush", &i_flush, 1}, {"nvnSyncWait", &i_wait, 1},
        {"nvnQueueWaitSync", &i_qwait, 1}, {"nvnCommandBufferWaitEvent", &i_waitev, 1}, {"nvnEventSignal", &i_evsig, 1}, {"nvnWindowAcquireTexture", &i_acq, 1},
        {"nvnQueuePresentTexture", &i_pres, 1}, {"nvnCommandBufferSetRenderTargets", &i_setrt, 1}, {"nvnCommandBufferClearColor", &i_clc, 1},
        {"nvnCommandBufferClearDepthStencil", &i_clds, 1}, {"nvnTextureInitialize", &i_tinit, 1}, {"nvnTextureFinalize", &i_tfini, 1}, {"nvnTextureFlushTexels", &i_ftex, 0},
        {"nvnProgramSetShaders", &i_pset, 1}, {"nvnTexturePoolInitialize", &i_tpinit, 1}, {"nvnTexturePoolRegisterTexture", &i_treg, 1}, {"nvnSamplerPoolInitialize", &i_spinit, 1},
        {"nvnSamplerInitialize", &i_sinit, 1}, {"nvnSamplerPoolRegisterSampler", &i_sreg, 1},
        {"nvnCommandBufferDrawElements", &i_draw, 1}, {"nvnCommandBufferDrawElementsIndirect", &i_drawi, 1}, {"nvnCommandBufferBindVertexBuffers", &i_vbs, 1},
        {"nvnCommandBufferUpdateUniformBuffer", &i_ubu, 1}, {"nvnCommandBufferBindProgram", &i_prog, 1}, {"nvnCommandBufferBindUniformBuffers", &i_ubos, 1},
        {"nvnCommandBufferBindUniformBuffer", &i_ubo, 1}, {"nvnCommandBufferSetScissor", &i_sc, 1}, {"nvnCommandBufferSetViewport", &i_vp, 1},
        {"nvnCommandBufferSetStencilRef", &i_sref, 1}, {"nvnCommandBufferSetPolygonOffsetClamp", &i_poff, 1}, {"nvnCommandBufferSetLineWidth", &i_lw, 1},
        {"nvnCommandBufferSetPrimitiveRestart", &i_prst, 1}, {"nvnCommandBufferSetDepthBounds", &i_dbnd, 1}, {"nvnCommandBufferBindPolygonState", &i_bpoly, 1},
        {"nvnCommandBufferBarrier", &i_bar, 1}, {"nvnCommandBufferResetCounter", &i_rst, 1}, {"nvnCommandBufferReportCounter", &i_rep, 1},
        {"nvnCommandBufferDispatchCompute", &i_disp, 1},
        {"nvnCommandBufferSetRenderEnableConditional", &i_cnd, 1}, {"nvnCommandBufferSetRenderEnable", &i_ren, 1}};   // [2.2 27.11]
    for (unsigned k = 0; k < sizeof r / sizeof *r; k++) etr_vkn_nvn_resolved(200 + k, r[k].n, r[k].p, r[k].impl);
}
// the game's calls
typedef void (*f_setrt)(NVNcommandBuffer *, int, const NVNtexture *const *, const NVNtextureView *const *, const NVNtexture *, const NVNtextureView *);
static void begin(void *c) { ((void (*)(NVNcommandBuffer *))i_begin)(c); }
static NVNcommandHandle end(void *c) { return ((NVNcommandHandle (*)(NVNcommandBuffer *))i_end)(c); }
static void submit(NVNcommandHandle h) { ((void (*)(NVNqueue *, int, const NVNcommandHandle *))i_submit)(NULL, 1, &h); }
static void qfence(sync_t *s) { ((void (*)(NVNqueue *, NVNsync *, NVNsyncCondition, int))i_qfence)(NULL, (NVNsync *)s, 0, 0); }
static void flush(void) { ((void (*)(NVNqueue *))i_flush)(NULL); }
static NVNsyncWaitResult swait(sync_t *s, uint64_t t) { return ((NVNsyncWaitResult (*)(const NVNsync *, uint64_t))i_wait)((const NVNsync *)s, t); }
static void setrt(void *c, const tex_t *ct, const tex_t *dt) { const NVNtexture *col[1] = {(const NVNtexture *)ct}; ((f_setrt)i_setrt)(c, ct ? 1 : 0, col, NULL, (const NVNtexture *)dt, NULL); }
static void set_shaders(void *p, int n, const uint8_t *const *ctrl) { NVNshaderData sd[3]; memset(sd, 0, sizeof sd); for (int i = 0; i < n; i++) sd[i].control = ctrl[i]; CHECK(((uint8_t (*)(void *, int, const NVNshaderData *))i_pset)(p, n, sd) == 1); }
static void bind_prog(void *c, const void *p) { ((void (*)(NVNcommandBuffer *, const NVNprogram *, int))i_prog)(c, p, 0x1f); }
static void bind_ubos(void *c, int st, int first, int n, const NVNbufferRange *r) { ((void (*)(NVNcommandBuffer *, NVNshaderStage, int, int, const NVNbufferRange *))i_ubos)(c, st, first, n, r); }
static void bind_ubo(void *c, int st, int i, uint64_t a, size_t n) { ((void (*)(NVNcommandBuffer *, NVNshaderStage, int, NVNbufferAddress, size_t))i_ubo)(c, st, i, a, n); }
static void update_ubo(void *c, uint64_t a, size_t sz, ptrdiff_t off, size_t n, const void *d) { ((void (*)(NVNcommandBuffer *, NVNbufferAddress, size_t, ptrdiff_t, size_t, const void *))i_ubu)(c, a, sz, off, n, d); }
static void bind_vbs(void *c, int first, int n, const NVNbufferRange *r) { ((void (*)(NVNcommandBuffer *, int, int, const NVNbufferRange *))i_vbs)(c, first, n, r); }
static void draw_el(void *c, int it, int n, uint64_t ib) { ((void (*)(NVNcommandBuffer *, NVNdrawPrimitive, NVNindexType, int, NVNbufferAddress))i_draw)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, (NVNindexType)it, n, ib); }
static void draw_prim(void *c, int prim, int it, int n, uint64_t ib) { ((void (*)(NVNcommandBuffer *, NVNdrawPrimitive, NVNindexType, int, NVNbufferAddress))i_draw)(c, (NVNdrawPrimitive)prim, (NVNindexType)it, n, ib); }
static void reset_c(void *c) { ((void (*)(NVNcommandBuffer *, NVNcounterType))i_rst)(c, NVN_COUNTER_TYPE_SAMPLES_PASSED); }
static void report_c(void *c, uint64_t a) { ((void (*)(NVNcommandBuffer *, NVNcounterType, NVNbufferAddress))i_rep)(c, NVN_COUNTER_TYPE_SAMPLES_PASSED, a); }
static void draw_ind(void *c, uint64_t ib, uint64_t ind) { ((void (*)(NVNcommandBuffer *, NVNdrawPrimitive, NVNindexType, NVNbufferAddress, NVNbufferAddress))i_drawi)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, ib, ind); }
static void set4(void *fn, void *c, int x, int y, int w, int h) { ((void (*)(NVNcommandBuffer *, int, int, int, int))fn)(c, x, y, w, h); }
static void bind_cs(void *c, const void *p) { ((void (*)(NVNcommandBuffer *, const NVNprogram *, int))i_prog)(c, p, NVN_SHADER_STAGE_COMPUTE_BIT); }
static void dispatch(void *c, int x, int y, int z) { ((void (*)(NVNcommandBuffer *, int, int, int))i_disp)(c, x, y, z); }

static int g_fwd;   // [3.15 26.11] fake_main writes the fwd_direct words at RB_DrawModelSurfaces' six sites; [3.15б] 2 = the original bl RB_DrawElementsIndirect_A (records read)
// [3.15б 27.11] the compute cull's doors as the draw layer calls them (the module itself: etr_vkn_ncull_test.cpp): what each note carries
static int g_nc_writer, g_nc_notes, g_nc_flush[ETR_NC_W_N]; static etr_vkn_ncull_in g_nc_in[8]; static float g_nc_rows[8][8];
static const uint16_t k_nc_rows[2][2] = {{0, 0}, {255, 0}};
int etr_vkn_ncull_writer(void) { return g_nc_writer; }
int etr_vkn_ncull_vs_kind(uint64_t k) { (void)k; return g_nc_writer ? 1 : 0; }
int etr_vkn_ncull_vs_rows(int kind, const uint16_t (**rows)[2]) { if (rows) *rows = kind == 1 ? k_nc_rows : NULL; return kind == 1 ? 2 : 0; }
int etr_vkn_ncull_noting(void) { return 1; }   // [5.15ж] the mock takes every packet (the draw skips nc_fill without a writer)
void etr_vkn_ncull_note(int ctx, VkCommandBuffer cb, uint64_t serial, const etr_vkn_ncull_in *in) {
    (void)ctx; (void)cb; (void)serial;
    if (g_nc_notes < 8) { g_nc_in[g_nc_notes] = *in; if (in->rows && in->nrows <= 2) memcpy(g_nc_rows[g_nc_notes], in->rows, in->nrows * 16); g_nc_in[g_nc_notes].rows = NULL; }
    g_nc_notes++;
}
int etr_vkn_ncull_pending(int ctx) { (void)ctx; int f = 0; for (int i = 0; i < ETR_NC_W_N; i++) f += g_nc_flush[i]; return g_nc_notes > f; }
static int g_nc_reads; static uint64_t g_nc_read[3];   // [cull4 28.11] the ledger's door: every indirect draw (its index buffer, size, record)
void etr_vkn_ncull_ind_read(uint64_t ib, uint32_t isz, uint64_t ind) { __atomic_fetch_add(&g_nc_reads, 1, __ATOMIC_RELAXED); __atomic_store_n(&g_nc_read[0], ib, __ATOMIC_RELAXED); __atomic_store_n(&g_nc_read[1], (uint64_t)isz, __ATOMIC_RELAXED); __atomic_store_n(&g_nc_read[2], ind, __ATOMIC_RELAXED); }   // (other tests draw on threads)
void etr_vkn_ncull_flush(int ctx, VkCommandBuffer cb, int why) { (void)ctx; (void)cb; if (why >= 0 && why < ETR_NC_W_N) g_nc_flush[why] = g_nc_notes; }
static void fake_main(void) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    for (int k = 0; k < 5; k++) memcpy(B + k_at[k], k_words[k], 16);
    if (g_fwd) { static const uint32_t site[6] = {0x334d394, 0x334d7f4, 0x334db28, 0x334ddf8, 0x334e0f4, 0x334e5b8};   // [3.15] bl RB_DrawElements_B
        const int64_t to = g_fwd == 2 ? 0x328b898 : 0x328b0d0;   // [3.15б] 2: RB_DrawElementsIndirect_A (the game's own sites, fwd_direct not applied)
        for (int k = 0; k < 6; k++) { const uint32_t w = 0x94000000u | (uint32_t)((to - (int64_t)site[k]) / 4 & 0x03ffffff); memcpy(B + site[k], &w, 4); } }
    for (int i = 0; i < CTX_N; i++) { g_ctx[i] = calloc(1, 0x998); *(uint64_t *)(B + CTX_GLOBALS + 8 * i) = (uint64_t)(uintptr_t)g_ctx[i]; }
    mk_validate_on = 1; mk_fence_hold = 1;
}
static void *cbuf(int c, int slot) { return g_ctx[c] + (slot ? 0x868 : 0x738); }
static tex_t g_tex[CTX_N + 4];
static void mktex(tex_t *t, int fmt, uint32_t w, uint32_t h, uint64_t serial) {
    tex_t d; memset(&d, 0, sizeof d);
    d.d.target = NVN_TEXTURE_TARGET_2D; d.d.format = fmt; d.d.width = w; d.d.height = h; d.d.depth = 1; d.d.levels = 1; d.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE; d.serial = serial;
    CHECK(((uint8_t (*)(void *, const void *))i_tinit)(t, &d) == 1);
}
// the engine's cache of context c (what W_SetRT / RB_GL_State / W_VtxLayout would have written): word, targets, one RGBA32F stream
static void engine_cache(int c, const tex_t *color, const tex_t *depth, uint64_t word) {
    uint8_t *x = g_ctx[c];
    *(uint64_t *)(x + 0x128) = word;
    *(uint32_t *)(x + 0x140) = color ? 1 : 0; *(uint64_t *)(x + 0x198) = (uint64_t)(uintptr_t)color; *(uint64_t *)(x + 0x298) = (uint64_t)(uintptr_t)depth;
    const va_st a = {.fmt = 0x2e, .offset = 0, .stream = 0}; memcpy(x + 0x2e8, &a, 4); *(int32_t *)(x + 0x328) = 1;
    const vs_st s = {16, 0}; memcpy(x + 0x330, &s, 8); *(int32_t *)(x + 0x378) = 1; *(int32_t *)(x + 0x410) = -1;
}

// ---- bundles ----
typedef struct { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; } xb;
static void write_bundle(const uint8_t *control, uint32_t stage, const xb *b, uint32_t nb, uint32_t c1, const uint32_t *in, uint32_t nin, const uint32_t *spv, uint32_t nw) {
    char key[17]; xbg_shader_control_key(control, key);
    char path[400]; snprintf(path, sizeof path, "%s/%s.xgs", g_dir, key);
    FILE *f = fopen(path, "wb");
    const uint32_t h[8] = {0x31534758, 1, stage, nb, nin, c1, nw * 4, 0};
    fwrite(h, 4, 8, f); if (nb) fwrite(b, 32, nb, f); if (nin) fwrite(in, 4, nin, f);
    for (uint32_t i = 0; i < c1; i++) { const uint8_t v = (uint8_t)i; fwrite(&v, 1, 1, f); }
    fwrite(spv, 4, nw, f); fclose(f);
}
static uint32_t g_spv[128]; static uint32_t g_nspv;
static void spv_with(const uint32_t (*dec)[2], int n) {   // header + OpDecorate %id Binding / DescriptorSet 0 for each (id, binding)
    const uint32_t hdr[5] = {0x07230203u, 0x10000, 0, 200, 0}; memcpy(g_spv, hdr, sizeof hdr); g_nspv = 5;
    for (int i = 0; i < n; i++) {
        const uint32_t a[4] = {4u << 16 | 71, dec[i][0], 33, dec[i][1]}, s[4] = {4u << 16 | 71, dec[i][0], 34, 0};
        memcpy(g_spv + g_nspv, a, 16); g_nspv += 4; memcpy(g_spv + g_nspv, s, 16); g_nspv += 4;
    }
}
enum { NCTRL = 13 };   // [3.7] 7 / 8: the push-constant program; [3.15] 9 / 10 / 11: the culling-GS pre-pass; [5.15д] 12: program V (a vertex input)
static uint8_t g_ctrl[NCTRL][0x880];
static uint8_t g_prog[5][0x2c10] __attribute__((aligned(16)));   // NVNprogram objects (A: VS+FS, B: VS only, C: 3D pool, D: no bundle, E: compute)
static void bundles(void) {
    for (int i = 0; i < NCTRL; i++) memset(g_ctrl[i], 0x40 + i, sizeof g_ctrl[i]);
    const uint32_t in0 = 0;
    // A vertex: support (binding 0), uniform slot 0 (6), uniform slot 8 = the 16-byte block (12), c1 (18)
    const xb vs[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0},
                     {12, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 16, 2, 8, ~0u, 0}, {18, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 4, 0, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 0}, {41, 6}, {42, 12}, {43, 18}}, 4);
    write_bundle(g_ctrl[0], 0, vs, 4, 64, &in0, 1, g_spv, g_nspv);
    // A fragment: uniform slot 0 (4), texture from word 0 | sampler word 1 << 20 of slot 0 (10), the 2D pool (16), the sampler pool (22)
    const xb fs[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0}, {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u},
                     {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}, {22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0}};
    spv_with((const uint32_t[][2]){{50, 4}, {51, 10}, {52, 16}, {53, 22}}, 4);
    write_bundle(g_ctrl[1], 4, fs, 4, 0, NULL, 0, g_spv, g_nspv);
    // B vertex only: support + uniform slot 1
    const xb vb[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 1, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 0}, {41, 6}}, 2);
    write_bundle(g_ctrl[2], 0, vb, 2, 0, &in0, 1, g_spv, g_nspv);
    // C fragment with a 3D pool array
    const xb f3[] = {{16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000200u}};
    spv_with((const uint32_t[][2]){{52, 16}}, 1);
    write_bundle(g_ctrl[3], 4, f3, 1, 0, NULL, 0, g_spv, g_nspv);
    // E: a compute bundle (package 2.5's; this package leaves it)
    const xb cs[] = {{5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 5}}, 1);
    write_bundle(g_ctrl[5], 5, cs, 1, 0, NULL, 0, g_spv, g_nspv);
    // (g_ctrl[4]: no bundle on disk)
}

// ---- journal helpers ----
static uint64_t g_since;
static int count_ops(VkCommandBuffer cb, int op) { int n = 0; pthread_mutex_lock(&mk_mu); for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op) n++; } pthread_mutex_unlock(&mk_mu); return n; }
static int nth_op(VkCommandBuffer cb, int op, int k, mk_ev *out) {   // the k-th (0-based) entry of op in cb since g_since
    int n = 0, r = 0; pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == op && n++ == k) { *out = *e; r = 1; break; } }
    pthread_mutex_unlock(&mk_mu); return r;
}
static int sets_at(VkCommandBuffer cb, uint32_t first, mk_ev *out, int k) {   // the k-th bind-sets entry of cb at set `first`
    int n = 0, r = 0; pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb && e->op == MK_E_BIND_SETS && e->u[1] == first && n++ == k) { *out = *e; r = 1; break; } }
    pthread_mutex_unlock(&mk_mu); return r;
}
static const uint8_t *desc_bytes(uint64_t set, uint32_t binding, uint32_t dyn) {   // the bytes a buffer descriptor (+ dynamic offset) names
    const mk_dw *w = mk_set_dw((VkDescriptorSet)(uintptr_t)set, binding, 0); if (!w) return NULL;
    mk_obj *b = mk_obj_of(MK_H(w->buf)); if (!b || !b->cpu) return NULL;
    return (const uint8_t *)b->cpu + w->off + dyn;
}
// [5.12 30.11] the indices the k-th indexed draw of cb since g_since reads (its last index bind's offset + firstIndex x 2; 16-bit binds only)
static const uint16_t *idx16_of_draw(VkCommandBuffer cb, int k) {
    mk_ev d, ib; if (!nth_op(cb, MK_E_DRAW_IDX, k, &d)) return NULL;
    int have = 0; for (int j = 0; nth_op(cb, MK_E_BIND_IB, j, &ib) && ib.seq < d.seq; j++) have = j + 1;
    if (!have || !nth_op(cb, MK_E_BIND_IB, have - 1, &ib) || ib.u[0] != VK_INDEX_TYPE_UINT16) return NULL;
    mk_obj *b = mk_obj_of(ib.a[0]);
    return b && b->cpu ? (const uint16_t *)(const void *)((const uint8_t *)b->cpu + ib.off[0] + 2ull * d.u[2]) : NULL;
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }

// ================================================================ scenarios
static uint8_t *g_mem; static vkn_pool *g_pool;
#define A(o) ((uint64_t)(uintptr_t)(g_mem + (o)))
static sync_t g_slot_sync[CTX_N][2], g_frame_sync[2];
static uint8_t g_tpool[64], g_spool[64];
static int g_pools_late;   // [2.13] run_park: the programs are set before the texture / sampler pools exist
static int g_fail_reads;   // [5.5f.6] run_transient: bundle reads during setup fail with EIO (a temporary failure)
static void pools_init(void) {
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_tpinit)(g_tpool, NULL, 0, 100) == 1);
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_spinit)(g_spool, NULL, 0, 100) == 1);
    ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, 3, &g_tex[CTX_N + 1], NULL);   // texture id 3
}
int dm_vk_bda_vkn;   // [5.15c] (route B's bufferDeviceAddress: a BDA case sets it before setup)
static void setup(const char *cost) {
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_draw_test_%d", (int)getpid()); mkdir(g_dir, 0755);
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_GATE_MS", "20", 1);
    setenv("DM_VK_NATIVE_CREATE", "0", 1);   // [3.1] this test's fake HLE makes textures from a tex_t, not a builder: package 3.1 has etr_vkn_make_test
    setenv("DM_VK_NATIVE_NONVN", "0", 1);   // [3.4] this test's fake HLE answers the fallbacks (a buffer outside the 13 etc.): package 3.4 has etr_vkn_nonvn_test
    setenv("DM_VK_NATIVE_ASYNC_PIPE", "0", 0);   // [Р6 2.12] the frames here want every pipeline built in the frame (a case that sets it keeps it; =1: etr_vkn_warm_test as1)
    if (cost) setenv("DM_VK_NATIVE_COST", cost, 1); else unsetenv("DM_VK_NATIVE_COST");
    fake_main(); bundles();
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    etr_vkn_state_test_dyn((void *)t_ref, (void *)t_cmp, (void *)t_wr, (void *)t_bias, (void *)t_lw);
    const vkn_pool_cfg pc = {.family = 0, .cached = -1, .selftest = 0, .addr_bits = 0, .max_allocs = 0, .device_address = dm_vk_bda_vkn > 0};   // [5.15c] (a BDA case: the pools carry SHADER_DEVICE_ADDRESS)
    CHECK_EQ(vkn_pool_init(&pc), 0);
    const char *why = NULL; g_pool = vkn_pool_create(1 << 20, 4096, VKN_PU_STREAM, 1, &why); CHECK(g_pool != NULL); g_mem = g_pool->cpu;
    for (int c = 0; c < CTX_N; c++) mktex(&g_tex[c], NVN_FORMAT_RGBA8, 64, 32, 100 + c);
    mktex(&g_tex[CTX_N], NVN_FORMAT_DEPTH32F_STENCIL8, 64, 32, 200); mktex(&g_tex[CTX_N + 1], NVN_FORMAT_RGBA8, 16, 16, 300);
    if (!g_pools_late) pools_init();
    if (g_fail_reads) etr_vkn_shlib_test_fail(g_fail_reads, EIO);   // [5.5f.6] run_transient: the storage refuses every bundle read for a while
    const uint8_t *a[2] = {g_ctrl[0], g_ctrl[1]}, *b[1] = {g_ctrl[2]}, *c3[2] = {g_ctrl[0], g_ctrl[3]}, *d[2] = {g_ctrl[0], g_ctrl[4]}, *e[1] = {g_ctrl[5]};
    set_shaders(g_prog[0], 2, a); set_shaders(g_prog[1], 1, b); set_shaders(g_prog[2], 2, c3); set_shaders(g_prog[3], 2, d); set_shaders(g_prog[4], 1, e);
    etr_vkn_draw_drain(); etr_vkn_comp_drain();
    // the frame's data in pool memory: uniform blocks (FS slot 0 words: texture id 3, sampler 0), vertices, indices, an indirect record
    uint32_t *w = (uint32_t *)(g_mem + 0x1000); w[0] = 3; w[1] = 0;
    for (int k = 0; k < 6; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    const uint32_t indirect[5] = {6, 1, 0, 0, 0}; memcpy(g_mem + 0x3100, indirect, 20);
}
static VkCommandBuffer g_cb7, g_cb5;
static void frame_draws(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    // OPAQUE: colour + depth, program A
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000);
    setrt(c7, &g_tex[7], &g_tex[CTX_N]);
    set4(i_vp, c7, 0, 0, 64, 32); set4(i_sc, c7, 8, 4, 100, 100);   // (the scissor reaches past the target: clamped)
    ((void (*)(NVNcommandBuffer *, NVNface, int))i_sref)(c7, NVN_FACE_FRONT_AND_BACK, 7);
    ((void (*)(NVNcommandBuffer *, float, float, float))i_poff)(c7, 1.0f, 2.0f, 0.5f);
    ((void (*)(NVNcommandBuffer *, float))i_lw)(c7, 3.0f);
    ((void (*)(NVNcommandBuffer *, uint32_t, float, float))i_dbnd)(c7, 1, 0.0f, 1.0f);
    ((void (*)(NVNcommandBuffer *, const void *))i_bpoly)(c7, NULL);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    bind_vbs(c7, 0, 1, &v0);
    const uint32_t d1[4] = {0x11111111, 1, 2, 3}, d2[4] = {0x22222222, 4, 5, 6}, d3[4] = {0x33333333, 7, 8, 9};
    update_ubo(c7, A(0x1800), 16, 0, 16, d1); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));                                     // the same again: nothing bound again
    update_ubo(c7, A(0x1800), 16, 0, 16, d2); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));   // another 16-byte block: the set reused, its offset another
    update_ubo(c7, A(0x1800), 16, 0, 16, d3); draw_ind(c7, A(0x3000), A(0x3100));
    bind_prog(c7, g_prog[2]); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));            // 3D pool: drawn ([хвосты 26.11]; POOL3D=0: dropped)
    bind_prog(c7, g_prog[3]); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));            // no bundle: dropped
    bind_prog(c7, g_prog[0]);
    uint16_t stray[6] = {0}; draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, (uint64_t)(uintptr_t)stray);   // indices in no pool: dropped
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_BYTE, 6, A(0x3000));                                         // byte indices: widened ([хвосты 26.11])
    // DEPTH_OCCLUSION: depth only, program B (no fragment stage)
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000);
    setrt(c5, NULL, &g_tex[CTX_N]);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static void run_draw(void) {
    setup(NULL);
    CHECK(etr_vkn_draw_cost() == 0x3f);
    CHECK(i_draw != (void *)hle_draw && i_vbs != (void *)hle_nop && i_ubu != (void *)hle_nop && i_sc != (void *)hle_nop);   // natives in place
    CHECK(etr_vkn_draw_native_fn("nvnCommandBufferDrawElements") && !etr_vkn_draw_native_fn("nvnCommandBufferBarrier"));
    CHECK_EQ(etr_vkn_draw_stat("ready"), 3); CHECK_EQ(etr_vkn_draw_stat("notgfx"), 1); CHECK_EQ(etr_vkn_draw_stat("gfailed"), 1);   // [хвосты 26.11] C (3D pool) ready
    CHECK_EQ(etr_vkn_draw_stat("gw_pool3d"), 0); CHECK_EQ(etr_vkn_draw_stat("pool3d"), 1); CHECK_EQ(etr_vkn_draw_stat("gw_missing"), 1);
    g_since = mk_seq;
    frame_draws(0);
    // OPAQUE
    VkCommandBuffer cb = g_cb7;
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 6); CHECK_EQ(g_ind_draws, 1);   // 4 of A, the 3D pool program, the byte indices
    CHECK_EQ(etr_vkn_draw_stat("draws"), 7); CHECK_EQ(etr_vkn_draw_stat("draws_ind"), 1);
    CHECK_EQ(etr_vkn_draw_stat("drop_failed"), 1); CHECK_EQ(etr_vkn_draw_stat("drop_index"), 1); CHECK_EQ(etr_vkn_draw_stat("drop_itype"), 0);
    CHECK_EQ(etr_vkn_draw_stat("idx8"), 1); CHECK_EQ(etr_vkn_draw_stat("idx8_n"), 6);
    mk_ev e;
    CHECK(nth_op(cb, MK_E_BIND_PIPE, 0, &e) && e.u[0] == VK_PIPELINE_BIND_POINT_GRAPHICS);
    CHECK_EQ(count_ops(cb, MK_E_BIND_PIPE), 3);   // A (one key for its four draws), C, A again
    { mk_ev p; CHECK(nth_op(cb, MK_E_BIND_PIPE, 1, &p)); mk_obj *o = mk_obj_of(p.a[0]); mk_obj *l = o ? mk_obj_of(MK_H(o->gp.layout)) : NULL;
      CHECK(o && l && l->nset == 3); }   // the 3D pool program: the heap sets + its own (the 3D array aliases set 0)
    { const uint16_t *x = idx16_of_draw(cb, count_ops(cb, MK_E_DRAW_IDX) - 1);   // the byte draw (the last): a 16-bit copy in the ring ([5.12] offset + firstIndex)
      CHECK(x && x[0] == 0 && x[1] == 0 && x[2] == 1 && x[3] == 0 && x[4] == 2 && x[5] == 0); }   // (the bytes of the uint16 list 0, 1, 2 ...)
    int heaps = 0; { mk_ev h; for (int k = 0; sets_at(cb, 0, &h, k); k++) if (h.u[2] == 2 && h.n == 0) heaps++; } CHECK_EQ(heaps, 1);   // the heaps once
    mk_ev s0, s1, s2;
    CHECK(sets_at(cb, 2, &s0, 0) && sets_at(cb, 2, &s1, 1) && sets_at(cb, 2, &s2, 2));
    CHECK_EQ(s0.n, 3); CHECK_EQ(s1.n, 3);   // FS slot 0, VS slot 0, VS slot 8: binding order 4, 6, 12
    CHECK(s0.a[1] == s1.a[1]);              // the set reused for another 16-byte block
    CHECK(s0.dyn[0] == s1.dyn[0] && s0.dyn[1] == s1.dyn[1] && s0.dyn[2] != s1.dyn[2]);
    CHECK_EQ(s0.dyn[0], (uint32_t)(g_pool->buf_off + 0x1000)); CHECK_EQ(s0.dyn[1], (uint32_t)(g_pool->buf_off + 0x1100));
    { const uint8_t *p = desc_bytes(s0.a[1], 12, s0.dyn[2]); CHECK(p && *(const uint32_t *)p == 0x11111111u && ((const uint32_t *)p)[3] == 3);
      p = desc_bytes(s1.a[1], 12, s1.dyn[2]); CHECK(p && *(const uint32_t *)p == 0x22222222u);
      p = desc_bytes(s2.a[1], 12, s2.dyn[2]); CHECK(p && *(const uint32_t *)p == 0x33333333u); }
    CHECK_EQ(count_ops(cb, MK_E_BIND_SETS), 1 + 3 + 2);   // heaps + 3 program-set binds for 4 draws (the second draw: nothing again) + C + A again
    CHECK_EQ(etr_vkn_draw_stat("set_fast"), etr_vkn_drawfast() ? 2 : 1);   // [3.14] the memo also gives the byte draw (A again, inputs as at its 4th draw)
    { const mk_dw *t = mk_set_dw((VkDescriptorSet)(uintptr_t)s0.a[1], 10, 0); vkn_img *im = etr_vkn_tex_img(&g_tex[CTX_N + 1]);
      CHECK(t && im && t->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && t->smp != VK_NULL_HANDLE); }   // texture id 3 from the uniform word
    CHECK_EQ(count_ops(cb, MK_E_BIND_VB), etr_vkn_vb1_mode() == 1 ? 3 : 2);   // stream 0 + the zero binding 15, once; [1.4] VB1=1: stream 0 at its base, then the
                                                                              // indirect draw at its exact offset (its command has its own vertexOffset) - the draws after it keep that
    // [5.12 30.11] IB1=1: the direct draws bind the buffer from 0 (firstIndex = the offset / 2), the indirect one at its offset, the 3D-pool
    // draw from 0 again, the byte copy in the ring: 4 binds; IB1=0: the buffer at 0x3000 once, the ring copy
    const int ib1 = etr_vkn_draw_ib1() == 1;
    CHECK_EQ(count_ops(cb, MK_E_BIND_IB), ib1 ? 4 : 2);
    CHECK(nth_op(cb, MK_E_BIND_IB, 0, &e) && e.u[0] == VK_INDEX_TYPE_UINT16 && e.off[0] == (ib1 ? 0 : g_pool->buf_off + 0x3000));
    CHECK(nth_op(cb, MK_E_DRAW_IDX, 0, &e) && e.u[0] == 6 && e.u[2] == (ib1 ? (uint32_t)((g_pool->buf_off + 0x3000) / 2) : 0u));
    CHECK(nth_op(cb, MK_E_SCISSOR, 0, &e) && e.rect.offset.x == 8 && e.rect.offset.y == 4 && e.rect.extent.width == 56 && e.rect.extent.height == 28);
    CHECK(nth_op(cb, MK_E_VIEWPORT, 0, &e) && e.vp.width == 64);
    { const vkn_dev *dv = vkn_device(); const float want = dv && dv->feat.depthBiasClamp ? 0.5f : 0.0f;   // (clamp only where the device has depthBiasClamp)
      if (!(g_dyn_ref > 0 && g_dyn_bias > 0 && g_dyn_lw > 0 && g_bias_clamp == want)) printf("dyn ref %d bias %d lw %d clamp %g want %g\n", g_dyn_ref, g_dyn_bias, g_dyn_lw, g_bias_clamp, want);
      CHECK(g_dyn_ref > 0 && g_dyn_bias > 0 && g_dyn_lw > 0 && g_bias_clamp == want); }
    CHECK_EQ(etr_vkn_draw_stat("depth_bounds"), 1); CHECK(etr_vkn_draw_stat("state_obj") >= 1);
    CHECK(etr_vkn_draw_stat("ubu") == 3 && etr_vkn_draw_stat("ovl_hits") >= 3);
    // DEPTH_OCCLUSION: depth only, a 32-bit index buffer, no heaps needed (program B has no pool array, its layout still has the heap sets)
    CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 1);
    CHECK(nth_op(g_cb5, MK_E_BIND_IB, 0, &e) && e.u[0] == VK_INDEX_TYPE_UINT32);
    // END_FRAME: the host barrier (wave-1 tail b)
    CHECK_EQ(etr_vkn_ops_stat("eof"), 1);
    // a buffer of no context: the HLE's function
    uint8_t other[0x100] = {0}; draw_el(other, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000)); CHECK_EQ(h_draws, 1); CHECK_EQ(etr_vkn_draw_stat("old_calls"), 1);
    // a second frame: the same draws, the other ring slot: everything bound again in the new buffer, the sets found again
    const uint64_t hits = etr_vkn_draw_stat("set_hit"), msets = etr_vkn_draw_stat("mm_set");
    g_since = mk_seq; frame_draws(1);
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 6); CHECK(etr_vkn_draw_stat("set_hit") > hits || etr_vkn_draw_stat("mm_set") > msets);   // ([dl 28.11] SET0FAST: the memo kept over the recording gives the set)
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_cost0(void) {
    setup("0");
    CHECK_EQ(etr_vkn_draw_cost(), 0);
    g_since = mk_seq; frame_draws(0);
    VkCommandBuffer cb = g_cb7;
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 6);
    int ps = 0; { mk_ev h; for (int k = 0; sets_at(cb, 2, &h, k); k++) ps++; } CHECK_EQ(ps, 6);   // every draw its set
    int hp = 0; { mk_ev h; for (int k = 0; sets_at(cb, 0, &h, k); k++) hp++; } CHECK_EQ(hp, 6);   // and the heaps
    CHECK_EQ(count_ops(cb, MK_E_BIND_IB), 6); CHECK_EQ(count_ops(cb, MK_E_BIND_VB), 12);
    CHECK_EQ(etr_vkn_draw_stat("set_fast"), 0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
static void run_pool3d0(void) {   // [хвосты 26.11] the 2.3 behaviour: a 3D pool program fails, its draws dropped
    setenv("DM_VK_NATIVE_POOL3D", "0", 1);
    setup(NULL);
    CHECK_EQ(etr_vkn_draw_stat("ready"), 2); CHECK_EQ(etr_vkn_draw_stat("gw_pool3d"), 1); CHECK_EQ(etr_vkn_draw_stat("pool3d"), 0);
    g_since = mk_seq; frame_draws(0);
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 5); CHECK_EQ(etr_vkn_draw_stat("drop_failed"), 2);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
// ---- [С4/1 26.11] crash27: the engine's ring of 2 hands a context the SAME VkCommandBuffer every other recording. A context that records
// work, then an odd number of recordings without any of our calls (the menus: no dispatches for 20 s), then work again on the same handle:
// the caches keyed by the VkCommandBuffer saw "the same recording" and skipped vkCmdBindPipeline -> vkCmdDispatch with no compute
// pipeline (Turnip tu_dispatch: shader NULL, read at +0x28, SIGSEGV). Here: the validator must see a pipeline before each dispatch / draw.
uint64_t etr_vkn_comp_stat(const char *n);
static void frame_reuse(int slot, int work) {   // work: 1 = a draw in context 7 + a dispatch in context 3, 2 = the dispatch only
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c3 = cbuf(3, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c3));
    if (work == 2) { bind_cs(c3, g_prog[4]); dispatch(c3, 2, 1, 1); }
    if (work == 1) {
        engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32); set4(i_sc, c7, 0, 0, 64, 32);
        bind_prog(c7, g_prog[0]);
        const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
        bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
        bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
        const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);
        draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
        bind_cs(c3, g_prog[4]); dispatch(c3, 2, 1, 1);
    }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static int pipe_binds(VkCommandBuffer cb, int point) { int n = 0; mk_ev e; for (int k = 0; nth_op(cb, MK_E_BIND_PIPE, k, &e); k++) n += (int)e.u[0] == point; return n; }
static void run_reuse(void) {
    setup(NULL);
    CHECK(etr_vkn_comp_of(g_prog[4]) != NULL);
    g_since = mk_seq; frame_reuse(0, 1);
    const VkCommandBuffer cb7 = g_cb7, cb3 = g_cb5;
    CHECK_EQ(count_ops(cb3, MK_E_DISPATCH), 1); CHECK_EQ(pipe_binds(cb3, VK_PIPELINE_BIND_POINT_COMPUTE), 1);
    CHECK_EQ(count_ops(cb7, MK_E_DRAW_IDX), 1); CHECK_EQ(pipe_binds(cb7, VK_PIPELINE_BIND_POINT_GRAPHICS), 1);
    frame_reuse(1, 0);                                   // the menus: the contexts record nothing of ours
    g_since = mk_seq; frame_reuse(0, 1);                 // work again, on the same two handles
    CHECK(g_cb7 == cb7 && g_cb5 == cb3);
    CHECK_EQ(count_ops(cb3, MK_E_DISPATCH), 1); CHECK_EQ(pipe_binds(cb3, VK_PIPELINE_BIND_POINT_COMPUTE), 1);   // bound again in the new recording
    CHECK_EQ(count_ops(cb7, MK_E_DRAW_IDX), 1); CHECK_EQ(pipe_binds(cb7, VK_PIPELINE_BIND_POINT_GRAPHICS), 1);
    CHECK(etr_vkn_ops_stat("rec_reuse") >= 1); CHECK(etr_vkn_draw_stat("rec_reuse") >= 1);   // the reused handle seen (counted; the ops table resets comp's cache too)
    CHECK_EQ(etr_vkn_comp_stat("nopipe"), 0); CHECK_EQ(etr_vkn_comp_stat("stale"), 0);
    etr_vkn_ops_census(); etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_reuse0(void) {   // DM_VK_NATIVE_RECID=0: the old keying (cb alone); the compute guard sees the stale pipeline and binds again
    setenv("DM_VK_NATIVE_RECID", "0", 1);
    setup(NULL);
    g_since = mk_seq; frame_reuse(0, 2); const VkCommandBuffer cb3 = g_cb5;
    frame_reuse(1, 0);
    g_since = mk_seq; frame_reuse(0, 2);
    CHECK(g_cb5 == cb3);
    CHECK_EQ(count_ops(cb3, MK_E_DISPATCH), 1); CHECK_EQ(pipe_binds(cb3, VK_PIPELINE_BIND_POINT_COMPUTE), 1);
    CHECK_EQ(etr_vkn_ops_stat("rec_reuse"), 0); CHECK_EQ(etr_vkn_comp_stat("stale"), 1); CHECK_EQ(etr_vkn_comp_stat("nopipe"), 0);
    etr_vkn_ops_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [хвосты 26.11] scheme "в": the flag writer variant; the draw-part probes; byte indices with restart ----
enum { SURF = 0x80000 };
// ---- [2.13] the pool arrays of the packs (65536) against our heaps; programs built before the heaps; engine memory without a buffer ----
static uint32_t g_fspv[128]; static uint32_t g_nfspv;
static void fs_fit_spv(void) {   // a fragment module with real types: tex pool %60 (binding 16, 64 long), sampler pool %61 (binding 22, 65536 long)
    const uint32_t w[] = {0x07230203u, 0x10000, 0, 200, 0,
        4u << 16 | 71, 60, 33, 16, 4u << 16 | 71, 60, 34, 0, 4u << 16 | 71, 61, 33, 22, 4u << 16 | 71, 61, 34, 0,
        4u << 16 | 21, 70, 32, 0, 4u << 16 | 43, 70, 71, 64, 4u << 16 | 43, 70, 72, 65536, 2u << 16 | 26, 73, 4u << 16 | 28, 74, 73, 72, 4u << 16 | 32, 75, 0, 74,
        3u << 16 | 22, 76, 32, 9u << 16 | 25, 77, 76, 1, 0, 0, 0, 1, 0, 4u << 16 | 28, 78, 77, 71, 4u << 16 | 32, 79, 0, 78,
        4u << 16 | 59, 79, 60, 0, 4u << 16 | 59, 75, 61, 0};
    memcpy(g_fspv, w, sizeof w); g_nfspv = sizeof w / 4;
}
static uint8_t g_progF[0x2c10] __attribute__((aligned(16)));
static void bundle_fit(void) {
    fs_fit_spv();
    const xb fs[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0}, {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u},
                     {22, VK_DESCRIPTOR_TYPE_SAMPLER, 65536, 0, 13, 0, ~0u, 0}};
    write_bundle(g_ctrl[6], 4, fs, 3, 0, NULL, 0, g_fspv, g_nfspv);
}
static void run_fit_pure(void) {   // etr_vkn_spv_fit_array on its own
    fs_fit_spv();
    uint32_t *w = malloc(g_nfspv * 4); memcpy(w, g_fspv, g_nfspv * 4); size_t n = g_nfspv;
    CHECK_EQ(etr_vkn_spv_fit_array(&w, &n, 16, 100), 0);                                                   // 64 <= 100: nothing
    CHECK_EQ(etr_vkn_spv_fit_array(&w, &n, 22, 4096), 1); CHECK(n == g_nfspv + 12); CHECK_EQ(w[3], 203);   // 65536 -> 4096: 3 new ids
    int seen_c = 0, seen_a = 0, seen_p = 0, var_t = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff;
        if (op == 43 && w[i + 2] == 200 && w[i + 3] == 4096 && w[i + 1] == 70) seen_c = 1;
        if (op == 28 && w[i + 1] == 201 && w[i + 2] == 73 && w[i + 3] == 200) seen_a = 1;
        if (op == 32 && w[i + 1] == 202 && w[i + 2] == 0 && w[i + 3] == 201) seen_p = 1;
        if (op == 59 && w[i + 2] == 61) var_t = (int)w[i + 1];
    }
    CHECK(seen_c && seen_a && seen_p); CHECK_EQ(var_t, 202);
    CHECK_EQ(etr_vkn_spv_fit_array(&w, &n, 22, 4096), 0);   // fits now
    CHECK_EQ(etr_vkn_spv_fit_array(&w, &n, 99, 4096), 0);   // no such variable
    free(w);
    // a spec-constant length: not rewritable
    uint32_t sp[128]; memcpy(sp, g_fspv, g_nfspv * 4); for (uint32_t i = 5; i < g_nfspv; i += sp[i] >> 16) if ((sp[i] & 0xffff) == 43 && sp[i + 2] == 72) sp[i] = (sp[i] & 0xffff0000u) | 50;
    uint32_t *w2 = malloc(g_nfspv * 4); memcpy(w2, sp, g_nfspv * 4); size_t n2 = g_nfspv;
    CHECK_EQ(etr_vkn_spv_fit_array(&w2, &n2, 22, 4096), -1); free(w2);
}
static void run_fit(void) {   // the pack's 65536-long sampler array against our heap of 100: fitted, drawn
    setup(NULL); bundle_fit();
    const uint8_t *f[2] = {g_ctrl[0], g_ctrl[6]}; set_shaders(g_progF, 2, f); etr_vkn_draw_drain();
    CHECK_EQ(etr_vkn_draw_stat("ready"), 4); CHECK_EQ(etr_vkn_draw_stat("fit"), 1); CHECK_EQ(etr_vkn_draw_stat("fit_progs"), 1); CHECK_EQ(etr_vkn_draw_stat("gw_pools"), 0);
    g_since = mk_seq; frame_draws(0);
    const int before = count_ops(g_cb7, MK_E_DRAW_IDX);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][1], UINT64_MAX); begin(cbuf(c, 1)); }
    void *c7 = cbuf(7, 1); engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32);
    bind_prog(c7, g_progF); const NVNbufferRange fs[1] = {{A(0x1000), 256}}, vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, fs); bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);
    const VkCommandBuffer cb = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_since = mk_seq;
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 1); (void)before;
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 1))); qfence(&g_slot_sync[c][1]); }
    qfence(&g_frame_sync[1]); flush(); swait(&g_frame_sync[1], UINT64_MAX);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_fit0(void) {   // DM_VK_NATIVE_POOLFIT=0: the 2.3 behaviour (С4/1): the program fails on the heap's size
    setenv("DM_VK_NATIVE_POOLFIT", "0", 1);
    setup(NULL); bundle_fit();
    const uint8_t *f[2] = {g_ctrl[0], g_ctrl[6]}; set_shaders(g_progF, 2, f); etr_vkn_draw_drain();
    CHECK_EQ(etr_vkn_draw_stat("ready"), 3); CHECK_EQ(etr_vkn_draw_stat("gfailed"), 2); CHECK_EQ(etr_vkn_draw_stat("gw_pools"), 1); CHECK_EQ(etr_vkn_draw_stat("fit"), 0);
}
static void run_park(void) {   // programs set before the pools' Initialize: parked, built again at their first draw once the heaps exist
    g_pools_late = 1;
    setup(NULL);
    CHECK_EQ(etr_vkn_draw_stat("parked"), 2); CHECK_EQ(etr_vkn_draw_stat("ready"), 1); CHECK_EQ(etr_vkn_draw_stat("gfailed"), 1);   // A and C parked, B ready (no pool array), D missing
    CHECK_EQ(etr_vkn_draw_stat("gw_pools"), 0);
    // a draw of a parked program while the heaps are still absent: dropped as pending, not failed
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][1], UINT64_MAX); begin(cbuf(c, 1)); }
    void *c7 = cbuf(7, 1); engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); bind_prog(c7, g_prog[0]);
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    CHECK_EQ(etr_vkn_draw_stat("drop_pending"), 1); CHECK_EQ(etr_vkn_draw_stat("drop_failed"), 0);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 1))); qfence(&g_slot_sync[c][1]); }
    qfence(&g_frame_sync[1]); flush(); swait(&g_frame_sync[1], UINT64_MAX);
    pools_init();
    g_since = mk_seq; frame_draws(0);
    CHECK_EQ(etr_vkn_draw_stat("unparked"), 2); CHECK_EQ(etr_vkn_draw_stat("ready"), 3);
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 6);   // as run_draw: 4 of A, C, the byte draw
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_transient(void) {   // [5.5f.6 / review 18] every bundle read fails with EIO while the programs are set: parked, not failed; built at their first draw once readable
    g_fail_reads = 100000;
    setup(NULL);
    CHECK_EQ(etr_vkn_draw_stat("ready"), 0); CHECK_EQ(etr_vkn_draw_stat("gfailed"), 0); CHECK(etr_vkn_draw_stat("gw_transient") >= 4);
    CHECK_EQ(etr_vkn_draw_stat("gw_missing"), 0);   // (an EIO is not "no such file": D is not failed yet either)
    etr_vkn_shlib_test_fail(0, 0); usleep(250000);   // readable again, past the program's retry pause
    g_since = mk_seq; frame_draws(0);
    CHECK_EQ(etr_vkn_draw_stat("ready"), 3); CHECK_EQ(etr_vkn_draw_stat("gw_missing"), 1);   // A, B, C built at their first draw; D: its bundle really is missing
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 6);   // as run_draw: 4 of A, C, the byte draw
    CHECK_EQ(etr_vkn_draw_stat("drop_failed"), 1);   // (D)
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_copyfb(void) {   // indices / vertices in engine memory without a buffer (a wrapped pool): copied into the ring, drawn
    setup(NULL);
    uint8_t *eng = aligned_alloc(4096, 1 << 16); memset(eng, 0, 1 << 16);
    vkn_pool *wp = vkn_pool_wrap(eng, 1 << 16, ~0ull); CHECK(wp && wp->wrapped);
    for (int k = 0; k < 6; k++) ((uint16_t *)(eng + 0x100))[k] = (uint16_t)(5 - k);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c7 = cbuf(7, 0); engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    const NVNbufferRange v0 = {(uint64_t)(uintptr_t)(eng + 0x1000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);   // vertices there too
    const VkCommandBuffer cb = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_since = mk_seq;
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, (uint64_t)(uintptr_t)(eng + 0x100));
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 1); CHECK_EQ(etr_vkn_draw_stat("ib_copy"), 1); CHECK_EQ(etr_vkn_draw_stat("vb_copy"), 1); CHECK_EQ(etr_vkn_draw_stat("drop_index"), 0);
    { mk_ev ib; CHECK(nth_op(cb, MK_E_BIND_IB, 0, &ib)); mk_obj *b = mk_obj_of(ib.a[0]); const uint16_t *x = b && b->cpu ? (const uint16_t *)((const uint8_t *)b->cpu + ib.off[0]) : NULL;
      CHECK(x && x[0] == 5 && x[5] == 0); }   // the copy holds the engine's indices
    uint16_t stray[6] = {0}; draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, (uint64_t)(uintptr_t)stray);   // in no pool at all: still dropped
    CHECK_EQ(etr_vkn_draw_stat("drop_index"), 1); CHECK_EQ(etr_vkn_draw_stat("drop_res_none"), 1);
    draw_ind(c7, (uint64_t)(uintptr_t)(eng + 0x100), A(0x3100));   // indirect from engine memory: its count is the GPU's, not copied
    CHECK_EQ(etr_vkn_draw_stat("drop_index"), 2); CHECK_EQ(etr_vkn_draw_stat("drop_res_wrapped"), 1);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    etr_vkn_draw_census();
    vkn_pool_release(wp);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static int gfx_binds(VkCommandBuffer cb) { int n = 0; mk_ev e; for (int k = 0; nth_op(cb, MK_E_BIND_PIPE, k, &e); k++) n += e.u[0] == VK_PIPELINE_BIND_POINT_GRAPHICS; return n; }   // (2.6's fold is a compute bind)   // the engine's surface report array (slot * 32) in pool memory
static win_t g_win; static sync_t g_acq_sync; static int g_present;   // run_passkey: frames end with a present (the profiler counts frames by them)
static void (*g_pre_after_rt)(void *c5);   // [5.20 V0b] etr_vkn_visbuf_test: a call right after the pre-pass's targets (its depth clear)
static void frame_v(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    // DEPTH_OCCLUSION, the pre-pass: two brackets of the depth-only program B, one of program A (its own fragment stage)
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    if (g_pre_after_rt) g_pre_after_rt(c5);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    for (int s = 0; s < 2; s++) { reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000)); report_c(c5, A(SURF) + 32 * s); }
    bind_prog(c5, g_prog[0]);
    reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); report_c(c5, A(SURF) + 64);
    // OPAQUE: 70 draws, each after its 16-byte update (the probes sample 1 of 64), then a byte-index strip with restart
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16); bind_vbs(c7, 0, 1, &v0);
    for (int k = 0; k < 70; k++) { const uint32_t d[4] = {(uint32_t)k, 1, 2, 3}; update_ubo(c7, A(0x1800), 16, 0, 16, d); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }
    ((void (*)(NVNcommandBuffer *, uint32_t, int))i_prst)(c7, 1, 0xff);
    draw_prim(c7, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, NVN_INDEX_TYPE_UNSIGNED_BYTE, 6, A(0x3200));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    if (g_present) {
        int idx = -1; ((NVNwindowAcquireTextureResult (*)(NVNwindow *, NVNsync *, int *))i_acq)((NVNwindow *)&g_win, (NVNsync *)&g_acq_sync, &idx);
        ((void (*)(NVNqueue *, NVNwindow *, int))i_pres)(NULL, (NVNwindow *)&g_win, idx);
    }
    swait(&g_frame_sync[slot], UINT64_MAX);
    if (g_present) swait(&g_acq_sync, UINT64_MAX);
}
// [хвосты 26.11] the profiler names a pass by the fragment key of the draw that opens it (package 2.3's program): fs=? must not stay
static void run_passkey(void) {
    setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;
    setup(NULL);
    static tex_t wt[2]; mktex(&wt[0], NVN_FORMAT_RGBA8, 64, 32, 400); mktex(&wt[1], NVN_FORMAT_RGBA8, 64, 32, 401);
    g_win.ntex = 2; g_win.tex[0] = (NVNtexture *)&wt[0]; g_win.tex[1] = (NVNtexture *)&wt[1]; g_win.interval = 1; g_present = 1;
    frame_v(0);
    usleep(2100000);   // the first detailed frame comes 2 s after the install
    for (int f = 1; f < 10; f++) frame_v(f & 1);
    etr_vkn_prof_census();
    char hex[17]; xbg_shader_control_key(g_ctrl[1], hex);
    fprintf(stderr, "AKEY %s\n", hex);
    CHECK(etr_vkn_draw_pass_key(7) == 0);   // (no draw is opening a pass now)
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_v(void) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_PROF", "3", 1);
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    g_since = mk_seq; frame_v(0);
    CHECK_EQ(etr_vkn_vis_scheme(), 3);
    CHECK_EQ(etr_vkn_draw_stat("w_var"), 1); CHECK_EQ(etr_vkn_draw_stat("w_own"), 1); CHECK_EQ(etr_vkn_draw_stat("w_fail"), 0);
    CHECK_EQ(etr_vkn_vis_stat("w_yes"), 2); CHECK_EQ(etr_vkn_vis_stat("w_done"), 2); CHECK_EQ(etr_vkn_vis_stat("w_no"), 0);
    CHECK_EQ(etr_vkn_vis_stat("v_known"), 1); CHECK_EQ(etr_vkn_vis_stat("v_unknown"), 2);
    // the pre-pass buffer: B, B's variant, A
    CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 3); CHECK_EQ(gfx_binds(g_cb5), 3);
    { mk_ev p0, p1; CHECK(nth_op(g_cb5, MK_E_BIND_PIPE, 0, &p0) && nth_op(g_cb5, MK_E_BIND_PIPE, 1, &p1));
      mk_obj *o0 = mk_obj_of(p0.a[0]), *o1 = mk_obj_of(p1.a[0]); mk_obj *l1 = o1 ? mk_obj_of(MK_H(o1->gp.layout)) : NULL;
      CHECK(o0 && o0->gp.nst == 1);   // B: vertex only
      CHECK(o1 && o0 && o1->gp.nst == 2 && o1->gp.stage[1] == VK_SHADER_STAGE_FRAGMENT_BIT && o1->gp.module[1] == vkn_vis_v_module(3) && o1->gp.module[0] == o0->gp.module[0]);
      CHECK(l1 && l1->nset == 4 && l1->setl[3] == vkn_vis_v_dsl()); }
    { mk_ev w; CHECK(sets_at(g_cb5, 3, &w, 0)); CHECK_EQ(w.n, 1); CHECK(w.a[1] == MK_H(vkn_vis_v_set())); CHECK_EQ(w.dyn[0] % vkn_device()->props.limits.minUniformBufferOffsetAlignment, 0);
      CHECK(!sets_at(g_cb5, 3, &w, 1)); }   // only the flagged draw
    // the byte strip: 0xff -> 0xffff (restart), the pipeline with restart
    { mk_ev ib; const int n = count_ops(g_cb7, MK_E_BIND_IB); CHECK(n >= 2 && nth_op(g_cb7, MK_E_BIND_IB, n - 1, &ib) && ib.u[0] == VK_INDEX_TYPE_UINT16);
      const uint16_t *x = idx16_of_draw(g_cb7, count_ops(g_cb7, MK_E_DRAW_IDX) - 1);   // ([5.12] offset + firstIndex)
      CHECK(x && x[0] == 0 && x[1] == 1 && x[2] == 0xffff && x[3] == 2 && x[5] == 4);
      mk_ev p; const int np = count_ops(g_cb7, MK_E_BIND_PIPE); CHECK(np >= 2 && nth_op(g_cb7, MK_E_BIND_PIPE, np - 1, &p));
      mk_obj *o = mk_obj_of(p.a[0]); CHECK(o && o->gp.restart && o->gp.topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP); }
    g_since = mk_seq; frame_v(1);
    CHECK_EQ(etr_vkn_draw_stat("w_var"), 3);   // the context's guess now flags its first bracket too; the variant pipeline found again
    CHECK_EQ(gfx_binds(g_cb5), 2);   // the variant (two brackets), A
    // the probes: 142 OPAQUE draws -> 2 sampled (the 64th, the 128th), each with its 16-byte update timed
    vkn_mprof_stats ms; vkn_mprof_stats_get(&ms);
    CHECK_EQ(ms.dsamples, 2); CHECK_EQ(ms.dpart_n[VKN_MP_D_UBO16], 2); CHECK_EQ(ms.dpart_n[VKN_MP_D_CMD], 2); CHECK_EQ(ms.dpart_n[VKN_MP_D_TAIL], 2); CHECK(ms.dpart_n[VKN_MP_D_STATE] >= 4);
    etr_vkn_prof_census(); etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [5.13 30.11] the "в" writer's stamp in push constants (DM_VK_NATIVE_VIS_WPC): the pre-pass of frame_w = NB brackets of the depth-only
// program B, one of program A (its own fragment stage: no writer), two more of B. =1: the writer's set (set 3) bound with offset 0 once
// for the first B run and once after A (another program layout at set 2 disturbs set 3), every writer draw pushes its bracket's stamp at
// byte 16 = the stamp the old path names (its ring entry holds it); =2: the set again per bracket at the bracket's ring entry AND the push;
// =0: the set per bracket, nothing pushed at byte 16. The validator stays clean (the set compatible, the push range covers the module).
enum { WPC_NB = 4 };
static void frame_w(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    for (int s = 0; s < WPC_NB; s++) { reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000)); report_c(c5, A(SURF) + 32 * s); }
    bind_prog(c5, g_prog[0]);
    reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); report_c(c5, A(SURF) + 32 * WPC_NB);
    bind_prog(c5, g_prog[1]); bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    for (int s = 0; s < 2; s++) { reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000)); report_c(c5, A(SURF) + 32 * (WPC_NB + 1 + s)); }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static int g_wpc_mode;
static void run_wpc(void) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1); char m[4]; snprintf(m, sizeof m, "%d", g_wpc_mode); setenv("DM_VK_NATIVE_VIS_WPC", m, 1);
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    frame_w(0);   // (the first bracket of the context is not guessed yet)
    CHECK_EQ(etr_vkn_vis_stat("wpc"), (uint64_t)g_wpc_mode);
    g_since = mk_seq; const uint64_t sb0 = etr_vkn_draw_stat("w_sbind"), sk0 = etr_vkn_draw_stat("w_skept"), wv0 = etr_vkn_draw_stat("w_var");
    frame_w(1);
    const int nw = WPC_NB + 2;
    CHECK_EQ(etr_vkn_draw_stat("w_var") - wv0, (uint64_t)nw);
    int binds = 0; for (mk_ev e; sets_at(g_cb5, 3, &e, binds); binds++) {}
    const uint32_t al = (uint32_t)vkn_device()->props.limits.minUniformBufferOffsetAlignment;
    const uint8_t *ring = vkn_vis_test_buf("stamp");
    CHECK(ring != NULL);
    // the pushes of the writer draws (layouts with 4 sets: the writer's), their stamps at byte 16
    uint32_t st[16]; int np = 0;
    { pthread_mutex_lock(&mk_mu);
      for (uint64_t q = g_since; q < mk_seq; q++) { const mk_ev *e = mk_ev_at(q); if (!e || e->cb != g_cb5 || e->op != MK_E_PUSH) continue;
          mk_obj *l = mk_any(e->a[0]); if (l && l->nset == 4 && np < 16) st[np++] = e->pcx[4]; }
      pthread_mutex_unlock(&mk_mu); }
    if (g_wpc_mode == 1) {
        CHECK_EQ(binds, 2); CHECK_EQ(etr_vkn_draw_stat("w_sbind") - sb0, 2); CHECK_EQ(etr_vkn_draw_stat("w_skept") - sk0, (uint64_t)nw - 2);
        for (int k = 0; k < binds; k++) { mk_ev e; CHECK(sets_at(g_cb5, 3, &e, k)); CHECK(e.a[1] == MK_H(vkn_vis_v_set())); CHECK_EQ(e.n, 1); CHECK_EQ(e.dyn[0], 0); }
    } else {
        CHECK_EQ(binds, nw);
        for (int k = 0; k < binds; k++) { mk_ev e; CHECK(sets_at(g_cb5, 3, &e, k)); CHECK(e.dyn[0] % al == 0);
            const uint32_t at = ring ? *(const uint32_t *)(ring + e.dyn[0]) : 0;   // the bracket's ring entry holds its stamp
            if (g_wpc_mode == 2) { CHECK(k < np && at == st[k]); } else CHECK(at != 0); }
    }
    if (g_wpc_mode) {
        CHECK_EQ(np, nw); CHECK_EQ(etr_vkn_draw_stat("w_pc") >= (uint64_t)nw, 1);
        for (int k = 0; k < np; k++) { CHECK(st[k] != 0); if (k) CHECK(st[k] > st[k - 1]);   // a new stamp per bracket
            CHECK(ring && *(const uint32_t *)(ring + (uint64_t)(st[k] & (VKN_VIS_RING - 1)) * al) == st[k]); }   // = the stamp the old path binds
        mk_ev p; CHECK(nth_op(g_cb5, MK_E_BIND_PIPE, 0, &p));
        int found = 0; for (int k = 0; nth_op(g_cb5, MK_E_BIND_PIPE, k, &p); k++) { mk_obj *o = mk_obj_of(p.a[0]); if (o && o->gp.nst == 2 && o->gp.module[1] == vkn_vis_v_module(3)) { found = 1; mk_obj *mo = mk_any(MK_H(o->gp.module[1])); CHECK(mo && mo->pcvar); } }
        CHECK(found);   // the writer variant with the push-constant module
    } else { for (int k = 0; k < np; k++) CHECK_EQ(st[k], 0); CHECK_EQ(etr_vkn_draw_stat("w_pc"), 0); }
    etr_vkn_vis_census(); etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "WPC %d binds %d pushes %d\nVAL %d MK %d\n", g_wpc_mode, binds, np, mk_val_errors, mk_errors);
}
// ---- [2.2 27.11] the shading draws under "в" conditions through the visibility counter (draw_body: a record, an indirect draw, no block)
void vkCmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off) {   // (the mock lacks it: the apply of the counter)
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDispatchIndirect", MK_E_DISPATCH); e->a[3] = MK_H(b); e->off[0] = off; e->u[7] = 1;
    if (!mk_find(MK_H(b), MK_BUFFER)) mk_err("vkCmdDispatchIndirect: dead buffer");
    pthread_mutex_unlock(&mk_mu);
}
static void cond_c(void *c, uint64_t a) { ((void (*)(NVNcommandBuffer *, NVNconditionalRenderMode, NVNbufferAddress))i_cnd)(c, NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL, a); }
static void enable_c(void *c, uint32_t on) { ((void (*)(NVNcommandBuffer *, uint32_t))i_ren)(c, on); }
static void frame_fold(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);   // the pre-pass: brackets of slots 0, 1, 2
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    for (int s = 0; s < 3; s++) { reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000)); report_c(c5, A(SURF) + 32 * s); }
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]);   // the shading: one draw under each slot's condition
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16); bind_vbs(c7, 0, 1, &v0);
    for (int s = 0; s < 3; s++) { cond_c(c7, A(SURF) + 32 * s); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }
    enable_c(c7, 1); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));   // (no condition: a plain draw)
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static void run_fold(void) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    for (int f = 0; f < 3; f++) {
        const int ind0 = g_ind_draws; g_since = mk_seq;
        frame_fold(f & 1);
        CHECK_EQ(etr_vkn_vis_scheme(), 3); CHECK_EQ(etr_vkn_vis_stat("fold"), 1);
        const int disp = count_ops(g_cb7, MK_E_DISPATCH), blocks = count_ops(g_cb7, MK_E_BEGIN_COND);
        CHECK_EQ(disp, f ? 1 : 0);                 // frame 0 arms the next recordings of context 7: the apply at their begin
        CHECK_EQ(blocks, f ? 0 : 3);               // frame 0: a conditional block a draw, as before; then none
        CHECK_EQ(g_ind_draws - ind0, f ? 3 : 0);   // the three conditional draws from their records
        CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 4);
        if (f) {
            mk_ev d; CHECK(nth_op(g_cb7, MK_E_DISPATCH, 0, &d)); mk_ev rp; CHECK(nth_op(g_cb7, MK_E_BEGIN_RP, 0, &rp)); CHECK(d.seq < rp.seq);   // (before any pass)
            uint32_t cap = 0, *w = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), (uint32_t)(f & 1), &cap);
            CHECK(w != NULL);
            if (w) {
                CHECK_EQ(w[3], 3); CHECK_EQ(w[0], 1);
                for (uint32_t s = 0; s < 3; s++) {
                    const uint32_t *e = w + VKN_VIS_C_HDR + 4ull * s, *rc = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * s;
                    CHECK_EQ(e[0], s + 1); CHECK_EQ(e[1], 0); CHECK_EQ(rc[0], 6); CHECK_EQ(rc[1], 1); CHECK_EQ(rc[2], etr_vkn_draw_ib1() == 1 ? (uint32_t)((g_pool->buf_off + 0x3000) / 2) : 0u); CHECK_EQ(rc[3], 0x2000 / 16); CHECK_EQ(rc[4], 0);   // ([1.4] vertexOffset of the stream bound at its buffer's base: the mesh at +0x2000, stride 16)
                }
            }
        }
    }
    CHECK_EQ(etr_vkn_draw_stat("draw_fold"), 6); CHECK_EQ(etr_vkn_vis_stat("f_one"), 6); CHECK_EQ(etr_vkn_vis_stat("f_norec"), 3);
    etr_vkn_vis_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [3.7] the 16 bytes per draw as push constants ----
#include "etr_vkn_pc16_synth.inc"
static uint8_t g_progP[0x2c10] __attribute__((aligned(16)));
static uint32_t g_fs0[sizeof k_synth0 / 4];
static void bundle_pc16(void) {
    const uint32_t in0 = 0;
    const xb vs[] = {{6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0}, {18, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 8, ~0u, 0}};
    write_bundle(g_ctrl[7], 0, vs, 2, 0, &in0, 1, k_synth, sizeof k_synth / 4);
    memcpy(g_fs0, k_synth0, sizeof g_fs0);   // the fragment numbering of the translator: 10 = slot 0, 22 = slot 8
    for (size_t i = 5; i < sizeof g_fs0 / 4; i += g_fs0[i] >> 16) if ((g_fs0[i] & 0xffff) == 71 && g_fs0[i + 2] == 33) g_fs0[i + 3] = g_fs0[i + 3] == 6 ? 10 : 22;
    const xb fs[] = {{10, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0}, {22, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 8, ~0u, 0}};
    write_bundle(g_ctrl[8], 4, fs, 2, 0, NULL, 0, g_fs0, sizeof g_fs0 / 4);
}
enum { PC_BUF = 0x4000, PC_SZ = 8192 };
static const uint32_t k_pd[4][4] = {{0xa1, 1, 2, 3}, {0xa2, 4, 5, 6}, {0xa3, 7, 8, 9}, {0xa4, 10, 11, 12}};
static uint32_t pat(uint32_t word) { return 0x51000000u + word; }   // the game's bytes of the big block (row r word c = word 4r + c)
static void pc16_setup(const char *mode) {
    setenv("DM_VK_NATIVE_PC16", mode, 1);
    setup(NULL); bundle_pc16();
    const uint8_t *p[2] = {g_ctrl[7], g_ctrl[8]}; set_shaders(g_progP, 2, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
}
static void pc16_bind_p(void *c7) {
    bind_prog(c7, g_progP);
    const NVNbufferRange r0 = {A(0x1100), 256}, f0 = {A(0x1000), 256};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, &f0);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ); bind_ubo(c7, NVN_SHADER_STAGE_FRAGMENT, 8, A(PC_BUF), PC_SZ);   // (W_UBOtab: one buffer, both stages)
}
static void frame_pc16(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot); g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7));
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32); set4(i_sc, c7, 0, 0, 64, 32);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);
    pc16_bind_p(c7);
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));                                          // before any update: the game's row 0
    for (int k = 0; k < 3; k++) { update_ubo(c7, A(PC_BUF), PC_SZ, 0, 16, k_pd[k]); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }
    // program A (modules the rewrite cannot read): its VS slot 8 at the same buffer reads the ring copy, made now
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    update_ubo(c7, A(PC_BUF), PC_SZ, 0, 16, k_pd[3]); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    pc16_bind_p(c7); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));                         // P again: d4
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
}
// the program-set binds (set 2) of cb in order
static int set_binds(VkCommandBuffer cb, mk_ev *out, int cap) { int n = 0; mk_ev e; for (int k = 0; n < cap && sets_at(cb, 2, &e, k); k++) out[n++] = e; return n; }
static const uint8_t *bytes_at(const mk_ev *e, uint32_t binding) {   // the bytes `binding` names in the set of bind-sets entry e (its dynamic offset by binding order)
    if (!mk_set_dw((VkDescriptorSet)(uintptr_t)e->a[1], binding, 0)) return NULL;
    mk_obj *s = mk_obj_of(e->a[1]); mk_obj *l = s ? mk_obj_of(MK_H(s->set_layout)) : NULL; if (!l) return NULL;
    uint32_t kd = 0;
    for (uint32_t b = 0; b < 128; b++) for (uint32_t i = 0; i < l->nb; i++) if (l->b[i].binding == b) {
        const int d = l->b[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || l->b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
        if (b == binding) return desc_bytes(e->a[1], binding, d ? e->dyn[kd] : 0);
        kd += (uint32_t)d;
    }
    return NULL;
}
static void run_pc16(void) {
    pc16_setup("1");
    CHECK_EQ(etr_vkn_draw_stat("pc_vs"), 1); CHECK_EQ(etr_vkn_draw_stat("pc_vs_left"), 1); CHECK_EQ(etr_vkn_draw_stat("pc_fs"), 1); CHECK_EQ(etr_vkn_draw_stat("pc_fs_left"), 0);
    CHECK_EQ(etr_vkn_draw_stat("pc_moved"), 4); CHECK_EQ(etr_vkn_draw_stat("pc_sel"), 1);
    g_since = mk_seq; frame_pc16(0);
    const VkCommandBuffer cb = g_cb7;
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 7);
    CHECK_EQ(count_ops(cb, MK_E_PUSH), 5);   // the five draws of P, none for A
    const uint32_t want0[4] = {pat(0), pat(1), pat(2), pat(3)};
    for (int k = 0; k < 5; k++) {
        mk_ev e; CHECK(nth_op(cb, MK_E_PUSH, k, &e));
        CHECK_EQ(e.u[4], 0); CHECK_EQ(e.u[5], 32); CHECK_EQ(e.u[6], VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
        const uint32_t *w = k == 0 ? want0 : k == 4 ? k_pd[3] : k_pd[k - 1];
        CHECK(!memcmp(e.pcx, w, 16) && !memcmp(e.pcx + 4, w, 16));   // VS bytes 0..15, FS 16..31: the same buffer
    }
    mk_ev sb[8]; const int nsb = set_binds(cb, sb, 8);
    CHECK_EQ(nsb, 4);   // P once (its other draws: nothing changed), A twice (a copy each), P again
    if (nsb == 4) {
        CHECK(bytes_at(&sb[0], 18) == g_mem + PC_BUF);   // the kept VS block names the game's memory itself (rows 1.. as they are)
        CHECK(mk_set_dw((VkDescriptorSet)(uintptr_t)sb[0].a[1], 22, 0) == NULL); CHECK(mk_set_dw((VkDescriptorSet)(uintptr_t)sb[0].a[1], 10, 0) != NULL);   // FS block 8 gone
        const uint8_t *b = bytes_at(&sb[1], 12); CHECK(b && !memcmp(b, k_pd[2], 16) && ((const uint32_t *)b)[4] == pat(4));   // A: the copy of d3 + the game's row 1
        b = bytes_at(&sb[2], 12); CHECK(b && !memcmp(b, k_pd[3], 16) && ((const uint32_t *)b)[5] == pat(5));
        CHECK(bytes_at(&sb[3], 18) == g_mem + PC_BUF);
    }
    CHECK_EQ(etr_vkn_draw_stat("pc_lazy"), 4); CHECK_EQ(etr_vkn_draw_stat("pc_mat"), 2); CHECK_EQ(etr_vkn_draw_stat("pc_draws"), 5); CHECK_EQ(etr_vkn_draw_stat("pc_ring_draws"), 2);
    CHECK(etr_vkn_draw_stat("set_fast") >= 2);
    { mk_ev p; CHECK(nth_op(cb, MK_E_BIND_PIPE, 0, &p)); mk_obj *o = mk_obj_of(p.a[0]); mk_obj *l = o ? mk_obj_of(MK_H(o->gp.layout)) : NULL;
      CHECK(l && l->npcr == 1 && l->pcr[0].size == 32 && l->pcr[0].offset == 0); }
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_pc16_0(void) {   // =0: the 2.3 ring - the same values through the copy (row 0 = the update, row 1 = the game's)
    pc16_setup("0");
    CHECK_EQ(etr_vkn_draw_stat("pc_vs"), 0); CHECK_EQ(etr_vkn_draw_stat("pc_would"), 0);
    g_since = mk_seq; frame_pc16(0);
    const VkCommandBuffer cb = g_cb7;
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 7); CHECK_EQ(count_ops(cb, MK_E_PUSH), 0);
    mk_ev sb[8]; const int nsb = set_binds(cb, sb, 8);
    CHECK_EQ(nsb, 7);   // a new copy per update: every draw binds (P: the game's row 0, d1, d2, d3; A: d3, d4; P: d4)
    const uint32_t *want[7] = {NULL, k_pd[0], k_pd[1], k_pd[2], k_pd[2], k_pd[3], k_pd[3]};
    for (int k = 0; k < nsb && k < 7; k++) {
        const uint32_t binding = k == 4 || k == 5 ? 12 : 18;
        const uint8_t *b = bytes_at(&sb[k], binding); CHECK(b != NULL); if (!b) continue;
        if (want[k]) CHECK(!memcmp(b, want[k], 16)); else CHECK(((const uint32_t *)b)[0] == pat(0));
        CHECK(((const uint32_t *)b)[4] == pat(4));
        if (binding == 18) { const uint8_t *f = bytes_at(&sb[k], 22); CHECK(f && !memcmp(f, b, 16)); }   // FS block 8 still bound: the same bytes
    }
    { mk_ev p; CHECK(nth_op(cb, MK_E_BIND_PIPE, 0, &p)); mk_obj *o = mk_obj_of(p.a[0]); mk_obj *l = o ? mk_obj_of(MK_H(o->gp.layout)) : NULL; CHECK(l && l->npcr == 0); }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [3.6 / 3.8 + 3.7 26.11] a sorted depth-only pre-pass of pc16 programs: P (its blocks 8 as push constants) and B interleaved, each P draw
// after its own 16-byte update; the sort replays P, P, P, B, B, B and every P draw must be preceded by a push of ITS bytes (taken at the
// draw, not at the replay); the pushes go with a layout of the same range (the validator checks the compatibility).
static int frame_pc16_sort(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x2000); setrt(c5, NULL, &g_tex[CTX_N]); set4(i_vp, c5, 0, 0, 64, 32);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}, b1 = {A(0x1500), 256}; bind_vbs(c5, 0, 1, &v0);
    for (int k = 0; k < 3; k++) {
        pc16_bind_p(c5); update_ubo(c5, A(PC_BUF), PC_SZ, 0, 16, k_pd[k]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000) + 2 * (uint64_t)k);
        bind_prog(c5, g_prog[1]); bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000));
    }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    return 6;
}
static void run_pc16_sort(void) {
    pc16_setup("1");
    CHECK_EQ(etr_vkn_sort_mode(), 1);
    g_since = mk_seq; frame_pc16_sort(0);
    const VkCommandBuffer cb = g_cb5;
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 6); CHECK_EQ(gfx_binds(cb), 2); CHECK_EQ(etr_vkn_sort_stat("taken"), 6);
    // walk the journal: each draw with the last push before it
    int nd = 0, np = 0, ok = 1; uint32_t last[8] = {0}; int have = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_PUSH) { memcpy(last, e->pcx, 32); have = 1; np++; }
        if (e->op == MK_E_DRAW_IDX) {
            if (nd < 3) { if (!have || memcmp(last, k_pd[nd], 16) || memcmp(last + 4, k_pd[nd], 16) || e->u[0] != 6) ok = 0; }   // P, P, P: their own bytes
            else if (e->u[0] != 3) ok = 0;                                                                                 // then B, B, B
            nd++;
        }
    }
    pthread_mutex_unlock(&mk_mu);
    CHECK(ok); CHECK_EQ(nd, 6); CHECK_EQ(np, 3); CHECK_EQ(etr_vkn_draw_stat("pc_draws"), 3);
    etr_vkn_sort_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_pc16_2(void) {   // =2: the ring draws, the push values compared at every resolve
    pc16_setup("2");
    CHECK_EQ(etr_vkn_draw_stat("pc_vs"), 0); CHECK_EQ(etr_vkn_draw_stat("pc_would"), 2);
    g_since = mk_seq; frame_pc16(0);
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 7); CHECK_EQ(count_ops(g_cb7, MK_E_PUSH), 0);
    CHECK(etr_vkn_draw_stat("pc_cmp") >= 8); CHECK_EQ(etr_vkn_draw_stat("pc_mis"), 0);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [3.6б 27.11] the merge (hle_etr_vkn_merge.c) on the draw path: a VS-only pc16 program M (block 8 at binding 18 kept for its dynamic
// row, the slot-0 block at binding 6 re-bound every draw), 6 draws in the depth pass of context 5 - each with its own 16 bytes, its own
// slot-0 block (256 bytes further each), its own index offset and vertex offset (one stride further each) - then a 7th whose stream is
// half a stride off (no vertexOffset can carry it). The same frame at MERGE=0 (the base), 1 and 2; the journal of each is reduced to what
// every draw reads (its indices' byte offset and count, its stream offset, every dynamic offset, its 16 bytes): =1 must give the base's
// list from 1 indirect command of 6 + 1 plain draw (the records and commands read back from the mock's buffers), =2 the base journal itself.
static uint8_t g_progM[0x2c10] __attribute__((aligned(16)));
static uint64_t g_mrg_range = 256;   // [3.6б-2] the slot-0 blocks' bound range (the engine binds 64 KB)
static double g_mrg_rec_us;          // [3.6б-2] the recording of context 5 (its draws + its end, where a held run is recorded): the bench
static int frame_merge(int slot, int n) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x2000); setrt(c5, NULL, &g_tex[CTX_N]); set4(i_vp, c5, 0, 0, 64, 32);
    bind_prog(c5, g_progM);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < n; k++) {
        const NVNbufferRange r0 = {A(0x1100 + 256 * (uint64_t)k), g_mrg_range}, v0 = {A(0x2000 + 16 * (uint64_t)k + (k == n - 1 ? 8 : 0)), 64 * 16};
        bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_vbs(c5, 0, 1, &v0);
        update_ubo(c5, A(PC_BUF), PC_SZ, 0, 16, k_pd[k % 4]);
        draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3 + k % 2, A(0x3000) + 2 * (uint64_t)k);
    }
    const NVNcommandHandle e5 = end(c5); clock_gettime(CLOCK_MONOTONIC, &t1);
    g_mrg_rec_us += (double)(t1.tv_sec - t0.tv_sec) * 1e6 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e3;
    for (int c = 0; c < CTX_N; c++) { submit(c == 5 ? e5 : end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    return n;
}
typedef struct { uint32_t count; uint64_t ibo, vbo; uint32_t ndyn, dyn[4]; uint32_t pc[4]; int indirect; } mdr;
// the draws of cb since g_since as they read: plain draws from the last binds; an indirect draw's commands j from the mock's command
// buffer, the records from the last bind of binding 14 (words 0..3 the VS bytes, 8 / 9 the deltas of the dynamic blocks 0 / 1)
static int merge_journal(VkCommandBuffer cb, mdr *out, int cap, int *ncmd) {
    int nd = 0; *ncmd = 0;
    uint64_t ibo = 0, vbo = 0, rbuf = 0, roff = 0; uint32_t dyn[4] = {0}, ndyn = 0, pc[8] = {0};
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BIND_IB) ibo = e->off[0];
        if (e->op == MK_E_BIND_VB) for (uint32_t i = 0; i < e->u[1] && i < 4; i++) { if (e->u[0] + i == 0) vbo = e->off[i]; if (e->u[0] + i == 14) { rbuf = e->a[i]; roff = e->off[i]; } }
        if (e->op == MK_E_BIND_SETS && e->u[1] == 2) { ndyn = e->n > 4 ? 4 : e->n; memcpy(dyn, e->dyn, 4 * ndyn); }
        if (e->op == MK_E_PUSH) memcpy(pc, e->pcx, 32);
        if (e->op != MK_E_DRAW_IDX) continue;
        (*ncmd)++;
        if (e->a[3] && e->u[5] == 20) {   // an indirect multi-draw (this test's mock logs it so)
            mk_obj *cbo = mk_find(e->a[3], MK_BUFFER), *rbo = mk_find(rbuf, MK_BUFFER);
            if (!cbo || !cbo->cpu || !rbo || !rbo->cpu) { nd = -1; break; }
            const uint32_t *cmd = (const uint32_t *)((const uint8_t *)cbo->cpu + e->off[0]), *rec = (const uint32_t *)((const uint8_t *)rbo->cpu + roff);
            for (uint32_t j = 0; j < e->u[1] && nd < cap; j++) {
                const uint32_t *c = cmd + 5 * j, *r = rec + 12 * j;   // (3 record vectors a draw: 48 bytes)
                mdr *d = &out[nd++]; memset(d, 0, sizeof *d);
                d->count = c[0]; d->ibo = ibo + 2ull * c[2]; d->vbo = vbo + 16ull * (int32_t)c[3]; d->ndyn = ndyn; d->indirect = 1;
                for (uint32_t k = 0; k < ndyn; k++) d->dyn[k] = dyn[k] + (k < 2 ? 16u * (r[8 + k] & 0xffff) : 0);
                memcpy(d->pc, r, 16);
                if (c[1] != 1 || c[4] != j) nd = -2;
            }
            if (nd < 0) break;
            continue;
        }
        if (nd >= cap) break;
        mdr *d = &out[nd++]; memset(d, 0, sizeof *d);
        d->count = e->u[0]; d->ibo = ibo + 2ull * e->u[2]; d->vbo = vbo + 16ull * (int32_t)e->u[3]; d->ndyn = ndyn; memcpy(d->dyn, dyn, 4 * ndyn); memcpy(d->pc, pc, 16);
    }
    pthread_mutex_unlock(&mk_mu);
    return nd;
}
static void run_merge(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setenv("DM_VK_NATIVE_REC1", "0", 1);   // [5.15 30.11] (the base = the old path; REC1 has run_rec1)
    setenv("DM_VK_NATIVE_WARM", "0", 1);   // [5.15 30.11] (the warm-up lists merged pipelines now: an earlier run's list would pre-build M's and "built" stays 0)
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(1, 256);   // (before the program is built: its merged modules are made at its build)
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    mdr base[16], m1[16], m2[16]; int nc0 = 0, nc1 = 0, nc2 = 0;
    etr_vkn_merge_test_reset(0, 256); g_since = mk_seq; frame_merge(0, N);
    const int n0 = merge_journal(g_cb5, base, 16, &nc0);
    etr_vkn_merge_test_reset(1, 256); g_since = mk_seq; frame_merge(1, N);
    const int n1 = merge_journal(g_cb5, m1, 16, &nc1);
    CHECK_EQ(etr_vkn_merge_stat("runs"), 1); CHECK_EQ(etr_vkn_merge_stat("run_draws"), N - 1); CHECK_EQ(etr_vkn_merge_stat("single"), 1);
    CHECK_EQ(etr_vkn_merge_stat("why:14"), 1);   // ETR_MRG_R_VBOFF: the 7th draw's stream
    CHECK(etr_vkn_merge_stat("built") >= 1); CHECK_EQ(etr_vkn_merge_stat("bfail"), 0);
    etr_vkn_merge_census();
    etr_vkn_merge_test_reset(2, 256); g_since = mk_seq; frame_merge(0, N);
    const int n2 = merge_journal(g_cb5, m2, 16, &nc2);
    CHECK_EQ(etr_vkn_merge_stat("checks"), 1); CHECK_EQ(etr_vkn_merge_stat("check_bad"), 0);
    CHECK_EQ(n0, N); CHECK_EQ(n1, N); CHECK_EQ(n2, N);
    CHECK_EQ(nc0, N); CHECK_EQ(nc1, 2); CHECK_EQ(nc2, N);   // =1: one indirect command of 6 + the 7th
    int same1 = n1 == n0, same2 = n2 == n0;
    for (int k = 0; k < n0 && k < n1 && k < n2; k++) {
        const mdr *a = &base[k], *b = &m1[k], *c = &m2[k];
        const int e1 = a->count == b->count && a->ibo == b->ibo && a->vbo == b->vbo && a->ndyn == b->ndyn && !memcmp(a->dyn, b->dyn, 4 * a->ndyn) && !memcmp(a->pc, b->pc, 16);
        const int e2 = a->count == c->count && a->ibo == c->ibo && a->vbo == c->vbo && a->ndyn == c->ndyn && !memcmp(a->dyn, c->dyn, 4 * a->ndyn) && !memcmp(a->pc, c->pc, 16);
        if (!e1) fprintf(stderr, "merge draw %d: base count %u ibo %llu vbo %llu dyn %u/%u pc %x | merged count %u ibo %llu vbo %llu dyn %u/%u pc %x (indirect %d)\n", k, a->count,
                         (unsigned long long)a->ibo, (unsigned long long)a->vbo, a->dyn[0], a->dyn[1], a->pc[0], b->count, (unsigned long long)b->ibo, (unsigned long long)b->vbo, b->dyn[0], b->dyn[1], b->pc[0], b->indirect);
        same1 &= e1; same2 &= e2;
    }
    CHECK(same1); CHECK(same2); CHECK_EQ(base[0].ndyn, 2);
    CHECK(m1[0].indirect && m1[N - 2].indirect && !m1[N - 1].indirect);
    CHECK(base[1].dyn[0] == base[0].dyn[0] + 256 && base[2].vbo == base[0].vbo + 32 && base[3].ibo == base[0].ibo + 6);   // (the frame varies what it should)
    {   // [3.6б-2] the engine's 64 KB ranges: the window holds the delta + the rows the VS reads (its footprint), not the range - the same
        // runs, the same list of what every draw reads as the base of the same frame
        g_mrg_range = 0x10000;
        mdr b64[16], m64[16]; int nb64 = 0, nm64 = 0;
        etr_vkn_merge_test_reset(0, 256); g_since = mk_seq; frame_merge(0, N);
        const int k0 = merge_journal(g_cb5, b64, 16, &nb64);
        etr_vkn_merge_test_reset(1, 256); g_since = mk_seq; frame_merge(1, N);
        const int k1 = merge_journal(g_cb5, m64, 16, &nm64);
        CHECK_EQ(k0, N); CHECK_EQ(k1, N); CHECK_EQ(nb64, N); CHECK_EQ(nm64, 2);
        CHECK_EQ(etr_vkn_merge_stat("runs"), 1); CHECK_EQ(etr_vkn_merge_stat("why:17"), 0);   // (no ETR_MRG_R_WIN)
        int same = k0 == k1;
        for (int k = 0; k < k0 && k < k1; k++) {
            const mdr *a = &b64[k], *b = &m64[k];
            same &= a->count == b->count && a->ibo == b->ibo && a->vbo == b->vbo && a->ndyn == b->ndyn && !memcmp(a->dyn, b->dyn, 4 * a->ndyn) && !memcmp(a->pc, b->pc, 16);
        }
        CHECK(same);
        // the CPU of the draw path a draw (lkbench style: the host's -O1, one thread, the mock Vulkan): frames of 200 draws of one program,
        // the engine's 64 KB ranges, base (=0) against merged (=1)
        enum { BN = 200, BF = 30 };
        double us[2] = {0, 0};
        for (int m = 0; m < 2; m++) {
            etr_vkn_merge_test_reset(m, 256);
            frame_merge(m, BN);   // (warm: the merged pipeline built, the ring grown)
            pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);   // (the mock's log starts again: nothing in flight)
            g_mrg_rec_us = 0;
            for (int f = 0; f < BF; f++) { frame_merge((f + m) & 1, BN); pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu); }
            us[m] = g_mrg_rec_us / (BF * (double)BN);
        }
        CHECK(etr_vkn_merge_stat("runs") >= BF);
        fprintf(stderr, "MERGEBENCH frames of %d draws: %.3f us a draw at MERGE=0, %.3f at MERGE=1 (runs %llu, draws in runs %llu; context 5's draws and its end, without submit)\n", BN, us[0], us[1],
                (unsigned long long)etr_vkn_merge_stat("runs"), (unsigned long long)etr_vkn_merge_stat("run_draws"));
        g_mrg_range = 256;
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [5.4 30.11] DM_VK_NATIVE_PRE2 on the draw path (hle_etr_vkn_pre2.c): the pre-pass brackets slots 0..7, the shading (context 7) draws
// 8 surfaces of the merged program M (EQUAL depth, no depth write: word 0x6040), each under its slot's "в" condition, its own slot-0 block,
// stream offset, index offset and 16 bytes. The test plays the GPU: pred (this frame's visibility) and the apply on the counter's region
// (vkn_vis_c_model) after the submit; the next begin of the slot feeds the verdicts back. PRE2=1: once the predictor has seen the hidden
// ones twice, they are ONE indirect multi-draw from the region; every surface has exactly one command every frame; a surface that comes
// out (slot 3 from frame 8) is drawn that very frame and the next (still held, its command keeps instanceCount 1), alone from the one
// after (its first visible verdict is back). PRE2=0: 8 commands.
static int g_p2_pred[8];
static uint64_t g_p2_word = 0x6040;   // [5.16 30.11] OPAQUE's state word (the phone's: + stencil ALWAYS / REPLACE on depth pass, run_pre2_st)
static int g_p2_nocond;   // [5.15в 30.11] frame_pre2: context 7's draws without a "в" condition (a quiet stretch for the counter)
static int g_p2_fs;       // [5.15в 30.11] frame_pre2: context 7 draws program P (VS + FS: its merged VS carries the condition word, as the phone's OPAQUE)
static void frame_pre2(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    for (int s = 0; s < 8; s++) { reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000)); report_c(c5, A(SURF) + 32 * s); }
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], g_p2_word); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32);
    bind_prog(c7, g_p2_fs ? g_progP : g_progM);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    if (g_p2_fs) { const NVNbufferRange f0 = {A(0x1000), 256}; bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, &f0); bind_ubo(c7, NVN_SHADER_STAGE_FRAGMENT, 8, A(PC_BUF), PC_SZ); }
    for (int k = 0; k < 8; k++) {
        const NVNbufferRange r0 = {A(0x1100 + 256 * (uint64_t)k), 256}, vk = {A(0x2000 + 16 * (uint64_t)k), 64 * 16};
        bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_vbs(c7, 0, 1, &vk);
        update_ubo(c7, A(PC_BUF), PC_SZ, 0, 16, k_pd[k % 4]);
        if (!g_p2_nocond) cond_c(c7, A(SURF) + 32 * k);
        draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3 + k % 2, A(0x3000) + 2 * (uint64_t)k);
    }
    enable_c(c7, 1);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
// the indirect draws of cb since g_since: drawCount of each (into n[]), the region offset of its first command
static int ind_draws(VkCommandBuffer cb, uint32_t *n, uint64_t *off, int cap) {
    int k = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq; q++) { const mk_ev *e = mk_ev_at(q); if (e && e->cb == cb && e->op == MK_E_DRAW_IDX && e->a[3] && k < cap) { n[k] = e->u[1]; off[k] = e->off[0]; k++; } }
    pthread_mutex_unlock(&mk_mu);
    return k;
}
static int g_p2_r1 = -1;   // [5.15 30.11] DM_VK_NATIVE_REC1 of the case (-1: the default)
static int g_p2_rn = -1;   // [5.16 30.11] DM_VK_NATIVE_RUNS of the case (-1: 0 - the single draws these checks were written for)
static uint32_t g_p2_maxrun;   // [5.16] the longest multi-draw of the case's frames
static void run_pre2_case(int mode) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setenv("DM_VK_NATIVE_PRE2", mode ? "1" : "0", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);   // (MERGE=0; the merged pipelines built at once; the device check as run_merge's)
    if (g_p2_r1 >= 0) etr_vkn_rec1_test_set(g_p2_r1);   // [5.15 30.11]
    etr_vkn_runs_test_set(g_p2_rn >= 0 ? g_p2_rn : 0); g_p2_maxrun = 0;   // [5.16 30.11]
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    int series = 0, out_seen = 0;
    for (int f = 0; f < 12; f++) {
        for (int s = 0; s < 8; s++) g_p2_pred[s] = s >= 6 || (s == 3 && f >= 8);
        g_since = mk_seq; frame_pre2(f & 1);
        uint32_t *pred = vkn_vis_test_buf("pred");   // (made at the first recording)
        CHECK(pred != NULL);
        if (pred) for (int s = 0; s < 8; s++) pred[s] = (uint32_t)g_p2_pred[s];   // (this frame's fold of the pre-pass, as the GPU would leave it)
        uint32_t cap = 0, *w = vkn_vis_test_cbuf(etr_vkn_vis_test_rec(7), (uint32_t)(f & 1), &cap);
        uint32_t n[16]; uint64_t off[16]; const int ni = ind_draws(g_cb7, n, off, 16);
        if (!w || !w[3]) continue;   // (not armed yet: drawn as before)
        CHECK_EQ(w[3], 8);           // every surface exactly one command
        uint32_t seen = 0; int multi = 0;
        for (uint32_t i = 0; i < w[3]; i++) { const uint32_t cw = w[VKN_VIS_C_HDR + 4 * i]; CHECK(cw >= 1 && cw <= 8); if (cw >= 1 && cw <= 8) seen |= 1u << (cw - 1); }
        CHECK_EQ(seen, 0xff);
        if (g_p2_rn > 0) {   // [5.16 30.11] series: the multi-draws cover every record of the region exactly once (whatever groups them)
            uint32_t cov[64]; memset(cov, 0, sizeof cov); int outside = 0; uint32_t mx = 0;
            for (int k = 0; k < ni; k++) {
                const uint32_t first = (uint32_t)((off[k] / 4 - VKN_VIS_C_HDR - 4ull * cap) / 5);
                for (uint32_t j = 0; j < n[k]; j++) { if (first + j < w[3] && first + j < 64) cov[first + j]++; else outside++; }
                if (n[k] > mx) mx = n[k];
            }
            CHECK_EQ(outside, 0);
            for (uint32_t q = 0; q < w[3] && q < 64; q++) CHECK_EQ(cov[q], 1);
            if (mx > g_p2_maxrun) g_p2_maxrun = mx;
            if (mx >= 2) series++;
            if (g_p2_rn == 2) CHECK_EQ(mx, 1);           // (=2: every draw its own command)
            else if (mode == 0) CHECK_EQ(mx, 8);         // (=1, PRE2=0: the 8 surfaces bind nothing between them - one series)
        }
        else for (int k = 0; k < ni; k++) if (n[k] >= 2) {
            multi++; CHECK(mode == 1); CHECK(n[k] == 6 || n[k] == 5);
            const uint32_t first = (uint32_t)((off[k] / 4 - VKN_VIS_C_HDR - 4ull * cap) / 5);
            for (uint32_t j = 0; j < n[k]; j++) {
                const uint32_t *e = w + VKN_VIS_C_HDR + 4ull * (first + j), *c = w + VKN_VIS_C_HDR + 4ull * cap + 5ull * (first + j);
                const uint32_t s = e[0] - 1;
                CHECK(s < 6); CHECK_EQ(c[0], 3 + s % 2); CHECK_EQ(c[1], 1); CHECK_EQ(c[4], j); CHECK(e[3] & 1);   // (held: tag bit 0)
                if (s == 3 && f >= 8) out_seen++;
            }
        }
        if (g_p2_rn <= 0) {
        series += multi;
        CHECK_EQ(multi, mode == 1 && f >= 4 ? 1 : 0);   // (frame f sees the verdicts of frames 1..f-2: armed from frame 1, two slots)
        if (mode == 1 && f >= 10) for (int k = 0; k < ni; k++) if (n[k] >= 2) CHECK_EQ(n[k], 5);   // surface 3 alone again
        }
        // the GPU: the apply on this frame's pred, then what is drawn = what is visible
        vkn_vis_cst st; memset(&st, 0, sizeof st);
        if (pred) vkn_vis_c_model(w, pred, 1, 1, NULL, &st);
        uint32_t drawn = 0;
        for (uint32_t i = 0; i < w[3]; i++) if (w[VKN_VIS_C_HDR + 4ull * cap + 5ull * i + 1]) drawn |= 1u << (w[VKN_VIS_C_HDR + 4 * i] - 1);
        uint32_t vis = 0; for (int s = 0; s < 8; s++) if (g_p2_pred[s]) vis |= 1u << s;
        CHECK_EQ(drawn, vis);
    }
    if (g_p2_rn > 0) {   // [5.16 30.11]
        CHECK_EQ(etr_vkn_runs_stat("lost"), 0); CHECK_EQ(etr_vkn_runs_stat("bad"), 0);
        if (g_p2_rn == 1) { CHECK(series >= 8); CHECK(etr_vkn_runs_stat("series") >= 8); CHECK(etr_vkn_runs_stat("fold") >= 40); }
        else { CHECK_EQ(series, 0); CHECK(etr_vkn_runs_stat("joins") >= 40); CHECK(etr_vkn_runs_stat("series") >= 8); }   // (=2: the shadow's series counted)
        if (mode == 1) CHECK(etr_vkn_pre2_stat("held") >= 30);
        etr_vkn_runs_census();
        fprintf(stderr, "RUNSFOLD RUNS=%d PRE2=%d: frames with a series %d, longest %u; series %llu holding %llu draws (from counter records %llu), commands %llu for %llu record draws, joins checked %llu, bad %llu, lost %llu\n",
                g_p2_rn, mode, series, g_p2_maxrun, (unsigned long long)etr_vkn_runs_stat("series"), (unsigned long long)etr_vkn_runs_stat("sdraws"), (unsigned long long)etr_vkn_runs_stat("fold"),
                (unsigned long long)etr_vkn_runs_stat("cmds"), (unsigned long long)etr_vkn_runs_stat("draws"), (unsigned long long)etr_vkn_runs_stat("joins"), (unsigned long long)etr_vkn_runs_stat("bad"),
                (unsigned long long)etr_vkn_runs_stat("lost"));
    }
    else if (mode == 1) { CHECK_EQ(series, 8); CHECK_EQ(out_seen, 2); CHECK(etr_vkn_pre2_stat("held") >= 30); CHECK_EQ(etr_vkn_pre2_stat("held_visible") >= 1, 1); }
    else { CHECK_EQ(series, 0); CHECK_EQ(etr_vkn_pre2_stat("held"), 0); }
    etr_vkn_pre2_census(); etr_vkn_vis_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_pre2(void) { run_pre2_case(1); }
static void run_pre2_0(void) { run_pre2_case(0); }
// [5.16 30.11] the phone's OPAQUE word (s55-02: PRE2 "not EQUAL" for every predicted draw): depth EQUAL without a write + stencil ALWAYS,
// REPLACE on depth pass - held and drawn as series exactly as the plain EQUAL word
static void run_pre2_st(void) { g_p2_word = 0x0004400000006040ull; run_pre2_case(1); CHECK_EQ(etr_vkn_pre2_stat("noteq"), 0); }
// ---- [5.15 30.11] DM_VK_NATIVE_REC1 (hle_etr_vkn_rec1.h) on the draw path. (1) The merge's frame (M on context 5 = the pre-pass: 7 draws,
// each with its own slot-0 block, 16 bytes, index offset and vertex offset; the 7th half a stride off) at MERGE=0 with REC1=0 (the base),
// 1 and 2, twice: 256-byte blocks 256 apart (one window: ONE bind of the window set for the 7 draws) and the engine's 64 KB ranges 16 KB
// apart (4 deltas a window: the 5th draw binds it again - 2 binds). =1: 7 plain vkCmdDrawIndexed reading their records (firstInstance j of
// binding 14); the list of what every draw reads (its index bytes, stream offset, every dynamic offset = the bound one + the record's delta,
// its 16 bytes from the record) equal to the base's; =2: the base journal, 7 records checked, 0 mismatches, the binds =1 would make.
// (2) OPAQUE: the 5.4 case at PRE2=0 (8 surfaces of M on context 7 under "в" conditions the counter carries) at REC1=0 / 1: every surface
// one command a frame, what is drawn = what is visible; at =1 the commands are the counter's records with firstInstance (the fold).
static int g_r1_noff;   // [5.4в 1.12] frame_r1: the last draw's stream at the others' class (not half a stride off)
static uint8_t *g_r1_prog = g_progM;   // [5.15д] the program of frame_r1 (V: run_rec1_vtx)
static int frame_r1(int slot, int n, uint64_t base, uint64_t step, uint64_t range) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x2000); setrt(c5, NULL, &g_tex[CTX_N]); set4(i_vp, c5, 0, 0, 64, 32);
    bind_prog(c5, g_r1_prog);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    for (int k = 0; k < n; k++) {
        const NVNbufferRange r0 = {A(base + step * (uint64_t)k), range}, v0 = {A(0x2000 + 16 * (uint64_t)k + (k == n - 1 && !g_r1_noff ? 8 : 0)), 64 * 16};
        bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_vbs(c5, 0, 1, &v0);
        update_ubo(c5, A(PC_BUF), PC_SZ, 0, 16, k_pd[k % 4]);
        draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3 + k % 2, A(0x3000) + 2 * (uint64_t)k);
    }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    return n;
}
static int g_r1_multi; static uint32_t g_r1_longest;   // [5.16 30.11] multi-draws r1_journal expanded, the longest
static int g_r1_bdaj;   // [5.15c 30.11] r1_journal: the delta words are device addresses (words 8 + 2k, 9 + 2k; the mock's low 32 bits = the offset)
static int g_r1_pullw = -1, g_r1_recw = 12;   // [5.15д] r1_journal: the record's stream slot 0 (its low word: the mock's address = the stream's offset), words a record
int dm_vk_bda_vkn;      // [5.15c] (android/vulkan_present.cpp: route B's bufferDeviceAddress; a case sets it before setup)
// the draws of cb since g_since as they read (rec 1: each direct draw reads its record at binding 14, firstInstance x 48 bytes: words 0..3
// its VS bytes, 8 / 9 the deltas of the dynamic blocks 0 / 1); *nset = binds of the program set (set 2), *nfi = draws with firstInstance != 0
static int r1_journal(VkCommandBuffer cb, mdr *out, int cap, int rec, int *nset, int *nfi) {
    int nd = 0; *nset = 0; *nfi = 0;
    uint64_t ibo = 0, vbo = 0, rbuf = 0, roff = 0; uint32_t dyn[4] = {0}, ndyn = 0, pc[8] = {0};
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BIND_IB) ibo = e->off[0];
        if (e->op == MK_E_BIND_VB) for (uint32_t i = 0; i < e->u[1] && i < 4; i++) { if (e->u[0] + i == 0) vbo = e->off[i]; if (e->u[0] + i == 14) { rbuf = e->a[i]; roff = e->off[i]; } }
        if (e->op == MK_E_BIND_SETS && e->u[1] == 2) { ndyn = e->n > 4 ? 4 : e->n; memcpy(dyn, e->dyn, 4 * ndyn); (*nset)++; }
        if (e->op == MK_E_PUSH) memcpy(pc, e->pcx, 32);
        if (e->op != MK_E_DRAW_IDX) continue;
        // [5.16 30.11] a multi-draw (the test's vkCmdDrawIndexedIndirect: buffer a[3], offset off[0], u[1] commands of stride u[5]) = its
        // commands one by one, each reading the state bound at the multi-draw
        uint32_t ncmd = 1; const uint32_t *iw = NULL;
        if (e->a[3]) {
            mk_obj *ib = mk_find(e->a[3], MK_BUFFER);
            if (!ib || !ib->cpu || e->u[5] != 20) { nd = -1; break; }
            iw = (const uint32_t *)(const void *)((const uint8_t *)ib->cpu + e->off[0]); ncmd = e->u[1];
            g_r1_multi++; if (ncmd > g_r1_longest) g_r1_longest = ncmd;
        }
        for (uint32_t c = 0; c < ncmd && nd < cap; c++) {
        const uint32_t cnt = iw ? iw[5 * c] : e->u[0], fi = iw ? iw[5 * c + 2] : e->u[2], fin = iw ? iw[5 * c + 4] : e->u[4]; const int32_t vo = (int32_t)(iw ? iw[5 * c + 3] : e->u[3]);
        if (iw && iw[5 * c + 1] != 1) { nd = -1; break; }
        mdr *d = &out[nd++]; memset(d, 0, sizeof *d);
        d->count = cnt; d->ibo = ibo + 2ull * fi; d->vbo = vbo + 16ull * vo; d->ndyn = ndyn;
        if (fin) (*nfi)++;
        if (rec) {
            mk_obj *rbo = mk_find(rbuf, MK_BUFFER);
            if (!rbo || !rbo->cpu) { nd = -1; break; }
            const uint32_t *r = (const uint32_t *)((const uint8_t *)rbo->cpu + roff) + (uint64_t)g_r1_recw * fin;
            for (uint32_t k = 0; k < ndyn; k++) d->dyn[k] = g_r1_bdaj && k < 2 ? r[8 + 2 * k] : dyn[k] + (k < 2 ? 16u * (r[8 + k] & 0xffff) : 0);
            memcpy(d->pc, r, 16);
            if (g_r1_pullw >= 0) d->vbo = r[g_r1_pullw];   // [5.15д] (a pulled draw binds no stream: its record's slot 0, vertexOffset 0)
        } else { memcpy(d->dyn, dyn, 4 * ndyn); memcpy(d->pc, pc, 16); }
        }
        if (nd < 0) break;
    }
    pthread_mutex_unlock(&mk_mu);
    return nd;
}
static int mdr_same(const mdr *a, const mdr *b) {
    return a->count == b->count && a->ibo == b->ibo && a->vbo == b->vbo && a->ndyn == b->ndyn && !memcmp(a->dyn, b->dyn, 4 * a->ndyn) && !memcmp(a->pc, b->pc, 16);
}
static void run_rec1(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setenv("DM_VK_NATIVE_PRE2_MIN", "0", 1);   // [5.4в 1.12] (frame_r1's draws are the MAX class: the record path as before; run_rec1_min holds them)
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);   // (MERGE=0, the merged pipelines built at once, the device's multi-draw)
    etr_vkn_rec1_test_set(1);   // (before the program is built: its merged modules are made at its build)
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    for (int cs = 0; cs < 2; cs++) {
        const uint64_t base = cs ? 0x10000 : 0x1100, step = cs ? 0x4000 : 256, range = cs ? 0x10000 : 256;
        const int wantb = cs ? 2 : 1;
        mdr b0[16], b1[16], b2[16]; int s0 = 0, s1 = 0, s2 = 0, f0 = 0, f1 = 0, f2 = 0;
        etr_vkn_runs_test_set(0);   // [5.16 30.11] (the single record draws first)
        etr_vkn_rec1_test_set(0); g_since = mk_seq; frame_r1(0, N, base, step, range);
        const int n0 = r1_journal(g_cb5, b0, 16, 0, &s0, &f0);
        CHECK_EQ(etr_vkn_rec1_stat("draws"), 0);
        etr_vkn_rec1_test_set(1); g_since = mk_seq; frame_r1(1, N, base, step, range);
        const int n1 = r1_journal(g_cb5, b1, 16, 1, &s1, &f1);
        CHECK_EQ(etr_vkn_rec1_stat("draws"), N); CHECK_EQ(etr_vkn_rec1_stat("old"), 0); CHECK_EQ(etr_vkn_rec1_stat("fold"), 0);
        CHECK_EQ(etr_vkn_rec1_stat("binds"), wantb); CHECK_EQ(etr_vkn_rec1_stat("chunks"), 1);
        CHECK_EQ(etr_vkn_rec1_stat("bind:7"), 1);                 // ETR_R1_FIRST
        CHECK_EQ(etr_vkn_rec1_stat("bind:5"), (uint64_t)cs);      // ETR_R1_ABOVE: the 5th draw past the 64 KB window
        etr_vkn_rec1_census();
        etr_vkn_rec1_test_set(2); g_since = mk_seq; frame_r1(0, N, base, step, range);
        const int n2 = r1_journal(g_cb5, b2, 16, 0, &s2, &f2);
        CHECK_EQ(etr_vkn_rec1_stat("checks"), N); CHECK_EQ(etr_vkn_rec1_stat("bad"), 0); CHECK_EQ(etr_vkn_rec1_stat("shbinds"), wantb); CHECK_EQ(etr_vkn_rec1_stat("binds"), 0);
        etr_vkn_rec1_census();
        CHECK_EQ(n0, N); CHECK_EQ(n1, N); CHECK_EQ(n2, N);
        CHECK_EQ(s0, N); CHECK_EQ(s1, wantb); CHECK_EQ(s2, N);   // the program set: every draw (the base, =2) / once a window (=1)
        CHECK_EQ(f0, 0); CHECK_EQ(f1, N - 1); CHECK_EQ(f2, 0);   // =1: firstInstance 0..6 (one chunk)
        int same1 = n1 == n0, same2 = n2 == n0;
        for (int k = 0; k < n0 && k < n1 && k < n2; k++) {
            const int e1 = mdr_same(&b0[k], &b1[k]), e2 = mdr_same(&b0[k], &b2[k]);
            if (!e1) fprintf(stderr, "rec1 case %d draw %d: base count %u ibo %llu vbo %llu dyn %u/%u pc %x | record count %u ibo %llu vbo %llu dyn %u/%u pc %x\n", cs, k, b0[k].count,
                             (unsigned long long)b0[k].ibo, (unsigned long long)b0[k].vbo, b0[k].dyn[0], b0[k].dyn[1], b0[k].pc[0], b1[k].count, (unsigned long long)b1[k].ibo,
                             (unsigned long long)b1[k].vbo, b1[k].dyn[0], b1[k].dyn[1], b1[k].pc[0]);
            same1 &= e1; same2 &= e2;
        }
        CHECK(same1); CHECK(same2); CHECK_EQ(b0[0].ndyn, 2);
        CHECK(b0[1].dyn[0] == b0[0].dyn[0] + step && b0[2].vbo == b0[0].vbo + 32 && b0[3].ibo == b0[0].ibo + 6);   // (the frame varies what it should)
        {   // [5.16 30.11] DM_VK_NATIVE_RUNS=1: the draws between two window binds are ONE multi-draw over the chunk's command area (case 0: 1 of 7;
            // case 1: 4 + 2, the window bound again ends the first), the 7th draw (its stream half a stride off: bound again) alone - a direct
            // draw from its ring command; =2: 7 single commands decoded from the series places, the shadow's joins (5 / 4) bind nothing.
            // The list of what every draw reads = the base's in both.
            mdr b3[16], b4[16]; int s3 = 0, s4 = 0, f3 = 0, f4 = 0;
            etr_vkn_rec1_test_set(1); etr_vkn_runs_test_set(1); g_r1_multi = 0; g_r1_longest = 0; g_since = mk_seq; frame_r1(1, N, base, step, range);
            const int n3 = r1_journal(g_cb5, b3, 16, 1, &s3, &f3);
            const int multi = g_r1_multi; const uint32_t longest = g_r1_longest;
            const int wantc = wantb + 1;   // (commands: the series + the 7th draw alone)
            CHECK_EQ(n3, N); CHECK_EQ(multi, wantb); CHECK_EQ(longest, cs ? 4u : 6u); CHECK_EQ(s3, wantb);
            CHECK_EQ(etr_vkn_runs_stat("draws"), N); CHECK_EQ(etr_vkn_runs_stat("cmds"), (uint64_t)wantc); CHECK_EQ(etr_vkn_runs_stat("series"), (uint64_t)wantb);
            CHECK_EQ(etr_vkn_runs_stat("end:1"), (uint64_t)cs);   // (ETR_RN_W_WIN)
            CHECK_EQ(etr_vkn_runs_stat("end:3"), 1);               // (ETR_RN_W_BIND: the 7th draw's stream)
            CHECK_EQ(etr_vkn_runs_stat("bind:4"), 1);              // ([5.15г] ETR_RN_B_VOFF: the same buffer at another base)
            CHECK_EQ(etr_vkn_runs_stat("lost"), 0); CHECK_EQ(etr_vkn_rec1_stat("binds"), wantb);
            etr_vkn_runs_census();
            etr_vkn_rec1_test_set(1); etr_vkn_runs_test_set(2); g_r1_multi = 0; g_since = mk_seq; frame_r1(0, N, base, step, range);
            const int n4 = r1_journal(g_cb5, b4, 16, 1, &s4, &f4);
            CHECK_EQ(n4, N); CHECK_EQ(g_r1_multi, 0); CHECK_EQ(s4, wantb); CHECK_EQ(f4, N - 1);
            CHECK_EQ(etr_vkn_runs_stat("joins"), (uint64_t)(N - wantc)); CHECK_EQ(etr_vkn_runs_stat("bad"), 0); CHECK_EQ(etr_vkn_runs_stat("cmds"), (uint64_t)wantc);   // (=1 would make)
            etr_vkn_runs_census();
            int same3 = n3 == n0, same4 = n4 == n0;
            for (int k = 0; k < n0 && k < n3 && k < n4; k++) { same3 &= mdr_same(&b0[k], &b3[k]); same4 &= mdr_same(&b0[k], &b4[k]); }
            CHECK(same3); CHECK(same4);
            fprintf(stderr, "RUNS case %d: =1 multi-draws %d (longest %u) for %d draws, program set binds %d; =2 single draws %d, joins checked %llu, bad %llu\n", cs, multi, longest, n3, s3, n4,
                    (unsigned long long)etr_vkn_runs_stat("joins"), (unsigned long long)etr_vkn_runs_stat("bad"));
            etr_vkn_runs_test_set(0);
        }
        fprintf(stderr, "REC1 case %d: program set binds base %d, =1 %d, =2 %d; draws with firstInstance %d / %d / %d\n", cs, s0, s1, s2, f0, f1, f2);
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [5.4в 1.12] DM_VK_NATIVE_PRE2_MIN on the draw path: frame_r1's draws are the MAX class (depth GEQUAL with a write, reverse Z: the
// pre-pass's). REC1=1 + PRE2_MIN=1: all 7 held (one stream class, one window) and recorded at the pass end as ONE multi-draw of their records;
// =2: grouped, checked, drawn one by one (full sets); what every draw reads = the old path's (REC1=0) in both; the validator stays clean.
// (The stream-class grouping itself: etr_vkn_pre2_test's run_min.)
static void run_rec1_min(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", "1", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    g_r1_noff = 1; etr_vkn_runs_test_set(1);
    mdr b0[16], b1[16], b2[16]; int s0 = 0, s1 = 0, s2 = 0, f0 = 0, f1 = 0, f2 = 0;
    etr_vkn_rec1_test_set(0); g_since = mk_seq; frame_r1(0, N, 0x1100, 256, 256);
    const int n0 = r1_journal(g_cb5, b0, 16, 0, &s0, &f0);
    CHECK_EQ(etr_vkn_pre2_stat("min:held"), 0);   // (the old path: not offered)
    etr_vkn_rec1_test_set(1); g_r1_multi = 0; g_r1_longest = 0; g_since = mk_seq; frame_r1(1, N, 0x1100, 256, 256);
    const int n1 = r1_journal(g_cb5, b1, 16, 1, &s1, &f1);
    const int multi1 = g_r1_multi; const uint32_t long1 = g_r1_longest;
    CHECK_EQ(n1, N); CHECK_EQ(multi1, 1); CHECK_EQ(long1, (uint32_t)N); CHECK_EQ(f1, N - 1);
    CHECK_EQ(etr_vkn_pre2_stat("min:seen"), N); CHECK_EQ(etr_vkn_pre2_stat("min:held"), N); CHECK_EQ(etr_vkn_pre2_stat("min:runs"), 1);
    CHECK_EQ(etr_vkn_pre2_stat("min:run_draws"), N); CHECK_EQ(etr_vkn_pre2_stat("min:fl_pass"), 1); CHECK_EQ(etr_vkn_pre2_stat("min:lost"), 0);
    CHECK_EQ(etr_vkn_rec1_stat("draws"), 0);   // (none through the record path)
    etr_vkn_pre2_census();
    etr_vkn_pre2_test_min(2, 1); g_r1_multi = 0; g_since = mk_seq; frame_r1(0, N, 0x1100, 256, 256);
    const int n2 = r1_journal(g_cb5, b2, 16, 0, &s2, &f2);
    CHECK_EQ(n2, N); CHECK_EQ(g_r1_multi, 0); CHECK_EQ(f2, 0);
    CHECK_EQ(etr_vkn_pre2_stat("min:checks"), 1); CHECK_EQ(etr_vkn_pre2_stat("min:bad"), 0); CHECK_EQ(etr_vkn_pre2_stat("min:held"), 2 * N);
    CHECK_EQ(n0, N);
    int same1 = n1 == n0, same2 = n2 == n0;
    for (int k = 0; k < n0 && k < n1 && k < n2; k++) { same1 &= mdr_same(&b0[k], &b1[k]); same2 &= mdr_same(&b0[k], &b2[k]); }
    CHECK(same1); CHECK(same2);
    etr_vkn_pre2_census();
    fprintf(stderr, "PRE2_MIN: base %d draws (program set binds %d); =1 multi-draws %d (longest %u), program set binds %d; =2 %d single draws\n", n0, s0, multi1, long1, s1, n2);
    g_r1_noff = 0; etr_vkn_runs_test_set(0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [5.4г 1.12] a group of ONE held MIN draw (no full program set: 5.15б) is drawn as a run of one through the window set. fast62: "NOT DRAWN
// (no full set, the run failed) 141161 since start" (~47 pre-pass draws a frame never drawn): emit_run refused n < 2, flush_run fell back
// to one_by_one, which skips a packet without its set. frame_r1 with the 7th draw's stream half a stride off: groups of 6 and 1
static void run_rec1_min_single(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", "1", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    g_r1_noff = 0; etr_vkn_runs_test_set(1);
    mdr b0[16], b1[16]; int s0 = 0, s1 = 0, f0 = 0, f1 = 0;
    etr_vkn_rec1_test_set(0); g_since = mk_seq; frame_r1(0, N, 0x1100, 256, 256);
    const int n0 = r1_journal(g_cb5, b0, 16, 0, &s0, &f0);
    const uint64_t noset0 = etr_vkn_merge_stat("noset");
    etr_vkn_pre2_test_noset(1);   // (the phone: a held draw's full set deferred - 5.15б)
    etr_vkn_rec1_test_set(1); g_r1_multi = 0; g_r1_longest = 0; g_since = mk_seq; frame_r1(1, N, 0x1100, 256, 256);
    const int n1 = r1_journal(g_cb5, b1, 16, 1, &s1, &f1);
    CHECK_EQ(n0, N); CHECK_EQ(n1, N);   // (before the fix: 6 - the single never drawn)
    CHECK_EQ(etr_vkn_pre2_stat("min:held"), N); CHECK_EQ(etr_vkn_pre2_stat("min:runs"), 1); CHECK_EQ(etr_vkn_pre2_stat("min:single"), 1);
    CHECK_EQ(etr_vkn_merge_stat("noset") - noset0, 0);
    CHECK_EQ(g_r1_multi, 2); CHECK_EQ(g_r1_longest, (uint32_t)(N - 1));
    int same = 1;   // (what each draw reads: the base's, in the grouped order - the single is the 7th either way)
    for (int k = 0; k < n0 && k < n1; k++) same &= mdr_same(&b0[k], &b1[k]);
    CHECK(same);
    etr_vkn_pre2_census();
    fprintf(stderr, "PRE2_MIN single: base %d draws; =1 %d draws in %d multi-draws (longest %u), not drawn %llu\n", n0, n1, g_r1_multi, g_r1_longest,
            (unsigned long long)(etr_vkn_merge_stat("noset") - noset0));
    etr_vkn_pre2_test_noset(0); etr_vkn_runs_test_set(0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [5.4г 1.12] the two-phase pre-pass (DM_VK_NATIVE_PRE2_HIZ, hle_etr_vkn_hiz.h) on the whole draw path. frame_hz = one pre-pass loop call
// on context 5 (its hooks as hle_etr_vkn_loop_pre.c calls them): HZ_N surfaces of the merged depth-only program M, each a "в" bracket
// (reset, draw, report: the writer, its stamp pushed - VIS=3, WPC=1), each its own entity and world surface of a fake render world
// (identity transforms, a box per surface: even ones on the left half at distance 4..5, odd ones on the right half), the view matrix
// given by the test (reverse Z, the 64 x 32 target). The mock writes no flag, so after the first frame every surface reads "hidden" -
// phase 2 from then on; the entities are still from the 3rd frame. Checks (HIZ=1): the boundary at the loop's end - the pass ends,
// three dispatches (the pyramid, the indirect test), the pass reopens (LOAD), the phase-2 runs draw from the region (count draws with
// VK_KHR_draw_indirect_count, else the region's commands); every surface's command and entry in the region (its box, its stamp = the
// bracket's pushed stamp, flags BOX); the GPU played by the C model on a depth image (the left half d 0.5, the right half far): the
// even surfaces hidden, the odd ones drawn (in place: instanceCount; compacted: the count and the commands); what each command draws =
// the base's draws (count, firstIndex, record). HIZ=2: no compaction, the check dispatch at the recording's end, the commands whole.
// HIZ=0: no boundary (5.4в as it was). A loop with fewer phase-2 draws than DM_VK_NATIVE_PRE2_HIZ_MIN: drawn at once, no boundary.
// The validator stays clean (the pass ended / reopened around the compute, the sets).
enum { HZ_N = 8 };
int dm_vk_indirect_count;   // (android/vulkan_present.cpp: VK_KHR_draw_indirect_count; the cases set it)
static int g_hz_cnt; static VkBuffer g_hz_cbuf; static VkDeviceSize g_hz_coff;
static void VKAPI_CALL hz_dic(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t max, uint32_t stride) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexedIndirectCountKHR", MK_E_DRAW_IDX); e->u[0] = 0; e->u[1] = max; e->a[3] = MK_H(b); e->off[0] = o; e->u[5] = stride; e->u[6] = 0xc0;
    if (!mk_find(MK_H(b), MK_BUFFER) || !mk_find(MK_H(cbuf), MK_BUFFER)) mk_err("vkCmdDrawIndexedIndirectCountKHR: dead buffer");
    g_hz_cnt++; g_hz_cbuf = cbuf; g_hz_coff = co; pthread_mutex_unlock(&mk_mu);
}
static uint8_t g_hz_world[0x3000], g_hz_arg[0x80], g_hz_ctx[0x700];
static uint64_t g_hz_ent_fl[HZ_N]; static float g_hz_ent_box[HZ_N][6], g_hz_xf[HZ_N][15], g_hz_sbox[128 + HZ_N][6];
static const double HZ_A = 2.0;   // (64 x 32)
static void hz_world(void) {
    memset(g_hz_world, 0, sizeof g_hz_world);
    const uint64_t ef = (uint64_t)(uintptr_t)g_hz_ent_fl, eb = (uint64_t)(uintptr_t)g_hz_ent_box, xf = (uint64_t)(uintptr_t)g_hz_xf, sb = (uint64_t)(uintptr_t)g_hz_sbox;
    memcpy(g_hz_world + 0xa8, &ef, 8); memcpy(g_hz_world + 0x30, &eb, 8); memcpy(g_hz_world + 0x108, &xf, 8); memcpy(g_hz_world + 0x2438, &sb, 8);
    for (int k = 0; k < HZ_N; k++) {
        g_hz_ent_fl[k] = 1ull << 18;   // (a view slot; neither bit 0 nor 4: the surface's own box)
        memset(g_hz_xf[k], 0, sizeof g_hz_xf[k]); g_hz_xf[k][3] = g_hz_xf[k][7] = g_hz_xf[k][11] = 1; g_hz_xf[k][12] = g_hz_xf[k][13] = g_hz_xf[k][14] = 1;
        const double xl = k % 2 ? 0.2 : -0.9, xr = k % 2 ? 0.9 : -0.2, d0 = 4.0, d1 = 5.0;
        float *b = g_hz_sbox[100 + k];
        b[0] = (float)(xl * HZ_A * d0); b[3] = (float)(xr * HZ_A * d0); b[1] = (float)(-0.5 * d0); b[4] = (float)(0.5 * d0); b[2] = (float)-d1; b[5] = (float)-d0;
        memcpy(g_hz_ent_box[k], b, 24);
    }
    const uint64_t L = (uint64_t)(uintptr_t)g_hz_world; memcpy(g_hz_arg + 0x18, &L, 8);
}
static const float k_hz_m[16] = {(float)(1 / 2.0), 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0};   // (reverse Z, near 1: d = 1 / distance)
// [Р14 2.12] the game's own kind: the FORWARD matrix of the same camera (near 1, far 10000: z_clip = A w + B, A = f / (f - n), B = -A n) - the
// buffer stays reverse; the boundary fits it (vkn_hiz_view_fit) and must hide the same boxes
static const float k_hz_mf[16] = {(float)(1 / 2.0), 0, 0, 0, 0, 1, 0, 0, 0, 0, (float)(-10000.0 / 9999.0), (float)(-10000.0 / 9999.0), 0, 0, -1, 0};
static int g_hz_fwd;
static int frame_hz(int slot, int nsurf) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const uint64_t c5a = (uint64_t)(uintptr_t)c5; memcpy(g_hz_ctx + 0x6c8, &c5a, 8);
    engine_cache(5, NULL, &g_tex[CTX_N], 0x2000); setrt(c5, NULL, &g_tex[CTX_N]); set4(i_vp, c5, 0, 0, 64, 32);
    bind_prog(c5, g_progM);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    etr_vkn_hiz_loop_begin(g_hz_arg, 0);
    for (int k = 0; k < nsurf; k++) {
        const NVNbufferRange r0 = {A(0x1100 + 256 * (uint64_t)k), 256}, v0 = {A(0x2000 + 16 * (uint64_t)k), 64 * 16};
        bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_vbs(c5, 0, 1, &v0);
        update_ubo(c5, A(PC_BUF), PC_SZ, 0, 16, k_pd[k % 4]);
        etr_vkn_hiz_surf((uint32_t)k, 100u + (uint32_t)k, 0);
        reset_c(c5); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3 + k % 2, A(0x3000) + 2 * (uint64_t)k); report_c(c5, A(SURF) + 32 * (uint64_t)k);
        etr_vkn_hiz_surf_end();
    }
    etr_vkn_hiz_loop_end(g_hz_ctx);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    return nsurf;
}
// the ops of g_cb5 since g_since in order (pass ends / begins, dispatches, draws): a string, one letter each (E end, B begin, D dispatch,
// I indirect dispatch, d draw, c count draw)
static void hz_seq(char *out, size_t cap) {
    size_t n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq && n + 1 < cap; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != g_cb5) continue;
        char ch = 0;
        if (e->op == MK_E_END_RP) ch = 'E'; else if (e->op == MK_E_BEGIN_RP) ch = 'B'; else if (e->op == MK_E_DISPATCH) ch = e->u[7] ? 'I' : 'D';
        else if (e->op == MK_E_DRAW_IDX) ch = e->u[6] == 0xc0 ? 'c' : 'd';
        if (ch) out[n++] = ch;
    }
    out[n] = 0;
    pthread_mutex_unlock(&mk_mu);
}
static void run_hiz_case(int mode, int ext) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    mk_dic_fn = ext ? (PFN_vkVoidFunction)hz_dic : NULL; dm_vk_indirect_count = ext;
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_WPC", "1", 1);
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", "1", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    vkn_hiz_reset_all(); vkn_hiz_audit_set(1);   // [5.4д] (every recording audited)
    etr_vkn_hiz_test_set(mode, 2, 0); etr_vkn_hiz_test_view(g_hz_fwd ? k_hz_mf : k_hz_m);
    hz_world();
    char seq[256];
    // frames 1..4: every surface "unknown", then "hidden" (the mock writes no flag; a slot's verdicts are read at its next begin - frame 3),
    // the entities seen first at frame 3 and moved until 2 frames later: one phase
    for (int f = 1; f <= 4; f++) { etr_vkn_hiz_test_frame((uint64_t)f); g_since = mk_seq; frame_hz(f & 1, HZ_N); }
    CHECK_EQ(etr_vkn_hiz_stat("bnd"), 0);
    CHECK_EQ(etr_vkn_hiz_stat("p2"), 0);
    // (a recording's first bracket has no writer - the context's guess of the bracket kind, hle_etr_vkn_vis.c: no stamp, phase 1 - so HZ_N - 1)
    if (mode) CHECK(etr_vkn_hiz_stat("moved") >= 2 * (HZ_N - 1));   // (frames 3, 4: hidden by the predictor, but the entities moved)
    const uint64_t ns0 = etr_vkn_hiz_stat("p1_nostamp");
    // frame 5 (slot 1): still entities, all hidden last time - phase 2, one boundary
    etr_vkn_hiz_test_frame(5); g_since = mk_seq; g_hz_cnt = 0;
    frame_hz(1, HZ_N);
    hz_seq(seq, sizeof seq);
    fprintf(stderr, "HZOPS %d %d: %s\n", mode, ext, seq);
    uint32_t cap = 0; uint32_t *wd = NULL; int n_odd = -1, n_even = -1;
    const uint32_t N2 = (uint32_t)etr_vkn_hiz_stat("p2"); (void)ns0;   // (the first surface: a stamp only from a later frame on - unknown to the predictor yet)
    if (mode) {
        CHECK(N2 >= HZ_N - 1);
        CHECK_EQ(etr_vkn_hiz_stat("p2"), N2); CHECK_EQ(etr_vkn_hiz_stat("bnd"), 1); CHECK_EQ(etr_vkn_hiz_stat("bnd_draws"), N2);
        CHECK(strstr(seq, "EDDIB") != NULL);   // the pass ends, the pyramid (2), the test (indirect), the pass reopens
        const char *after = strstr(seq, "EDDIB");
        if (after) { CHECK(strchr(after, ext && mode == 1 ? 'c' : 'd') != NULL); }
        CHECK_EQ(etr_vkn_pre2_stat("min:hz_cull"), N2); CHECK_EQ(etr_vkn_pre2_stat("min:hz_lost"), 0);
        // the region of context 5 (its visibility context 5), slot 0
        wd = etr_vkn_hiz_test_region(5, 1, &cap);
        CHECK(wd != NULL);
    } else { CHECK(strstr(seq, "EDDIB") == NULL); CHECK_EQ(etr_vkn_hiz_stat("bnd"), 0); }
    if (wd) {
        CHECK(wd[4] >= 1); CHECK_EQ(wd[0], wd[4]); CHECK_EQ(wd[3], 0);   // (the boundary's runs: its dispatch size)
        const uint32_t nr = wd[4];
        uint32_t ncmd = 0; for (uint32_t r = 0; r < nr; r++) ncmd += wd[VKN_HIZ_HDR + r] >> 20;
        CHECK_EQ(ncmd, N2);
        // every command's entry: a box, the bracket's stamp, BOX; the box is the surface's (identity transform, + the pad)
        int boxes = 0, odd_box = 0, even_box = 0;
        for (uint32_t j = 0; j < N2; j++) {
            const uint32_t *e = wd + VKN_HIZ_HDR + cap + VKN_HIZ_ENT * j;
            float b[6]; memcpy(b, e, 24);
            CHECK(e[6] != 0); CHECK(e[7] & VKN_HIZ_F_BOX);
            if (mode == 2) CHECK(e[7] & VKN_HIZ_F_VERIFY);
            boxes += (e[7] & VKN_HIZ_F_BOX) != 0;
            if (b[0] > 0) odd_box++; else even_box++;
        }
        CHECK_EQ(boxes, (int)N2); CHECK(odd_box >= HZ_N / 2 - 1); CHECK(even_box >= HZ_N / 2 - 1);
        n_odd = odd_box; n_even = even_box;
        // the GPU: the depth (left half 0.5, right half far) -> the pyramid -> the test
        static float dep[64 * 32], pyr[64 * 64];
        for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) dep[y * 64 + x] = x < 32 ? 0.5f : 0.0f;
        vkn_hiz_model_pyr(dep, 64, 32, 0, pyr);
        vkn_hiz_view v; memset(&v, 0, sizeof v); memcpy(v.m, k_hz_m, sizeof v.m);
        { vkn_hiz_view lv; vkn_hiz_test_last_view(&lv); CHECK_EQ(lv.flip, 0);   // [Р14] the matrix the boundary handed the GPU: k_hz_m kept, k_hz_mf remapped to d = K / w
          if (g_hz_fwd) { CHECK(lv.m[8] == 0 && lv.m[10] == 0 && lv.m[11] > 1.0f && lv.m[11] < 1.02f); CHECK_EQ(etr_vkn_hiz_stat("fit_rev"), 1); }
          else { CHECK(!memcmp(lv.m, k_hz_m, sizeof lv.m)); CHECK_EQ(etr_vkn_hiz_stat("fit_rev"), 0); }
          memcpy(v.m, lv.m, sizeof v.m); }
        v.vp[0] = 0; v.vp[1] = 32; v.vp[2] = 64; v.vp[3] = -32; v.dr[0] = 0; v.dr[1] = 1; v.verify = mode == 2;
        vkn_hiz_model_boundary(wd, cap, 0, pyr, 64, 32, &v, ext && mode == 1);
        int hidden = 0, drawn_ok = 1;
        for (uint32_t j = 0; j < N2; j++) {
            const uint32_t *e = wd + VKN_HIZ_HDR + cap + VKN_HIZ_ENT * j; float b[6]; memcpy(b, e, 24);
            const uint32_t vis = wd[VKN_HIZ_HDR + 20 * cap + j], want = b[0] > 0 ? 1u : 0u;
            CHECK_EQ(vis, want); hidden += !vis;
            const uint32_t *c = wd + VKN_HIZ_HDR + 9 * cap + 5 * j;
            if (mode == 1 && !ext) drawn_ok &= c[1] == vis;
            if (mode == 2) drawn_ok &= c[1] == 1;
        }
        CHECK_EQ(hidden, even_box); CHECK(drawn_ok);
        if (mode == 1 && ext) {   // the counts of the runs: the visible ones, compacted in order
            uint32_t tot = 0;
            for (uint32_t r = 0; r < wd[4]; r++) { const uint32_t f0 = wd[VKN_HIZ_HDR + r] & 0xfffff; tot += wd[VKN_HIZ_HDR + 19 * cap + f0]; }
            CHECK_EQ(tot, (uint32_t)odd_box); CHECK(g_hz_cnt >= 1);   // (the odd ones)
        }
    }
    // [5.4д 2.12] the audit at the slot's next begin (frame 7, slot 1): every phase-2 command of frame 5 has the test's verdict - drawn (the
    // odd ones) or hidden (the even ones), none LOST, the runs' counts and compacted commands as the verdicts say
    if (mode && wd) {
        const uint64_t c0 = etr_vkn_hiz_stat("a_cmds"), v0 = etr_vkn_hiz_stat("a_vis"), h0 = etr_vkn_hiz_stat("a_hid"), l0 = etr_vkn_hiz_stat("a_lost"), x0 = etr_vkn_hiz_stat("a_bad");
        etr_vkn_hiz_test_frame(7); g_since = mk_seq; frame_hz(1, HZ_N);
        CHECK_EQ(etr_vkn_hiz_stat("a_cmds") - c0, N2); CHECK_EQ(etr_vkn_hiz_stat("a_vis") - v0, (uint64_t)n_odd); CHECK_EQ(etr_vkn_hiz_stat("a_hid") - h0, (uint64_t)n_even);
        CHECK_EQ(etr_vkn_hiz_stat("a_lost") - l0, 0); CHECK_EQ(etr_vkn_hiz_stat("a_bad") - x0, 0);
        fprintf(stderr, "HIZ %d ext %d: audit of frame 5: %u phase-2 commands, drawn %d, hidden %d, lost %llu\n", mode, ext, N2, n_odd, n_even,
                (unsigned long long)(etr_vkn_hiz_stat("a_lost") - l0));
    }
    // frames 11..15 with the minimum above the draws (the tables forgotten: warmed up again): phase 2 kept to the loop's end, then drawn at
    // once - no boundary
    const uint64_t b0 = etr_vkn_hiz_stat("bnd");
    etr_vkn_hiz_test_set(mode, HZ_N + 1, 0); etr_vkn_hiz_test_view(k_hz_m);
    for (int f = 11; f <= 15; f++) { etr_vkn_hiz_test_frame((uint64_t)f); g_since = mk_seq; frame_hz(f & 1, HZ_N); }
    hz_seq(seq, sizeof seq);
    CHECK(strstr(seq, "EDDIB") == NULL); CHECK_EQ(etr_vkn_hiz_stat("bnd"), 0); (void)b0;
    if (mode) { CHECK(etr_vkn_hiz_stat("bnd_few") >= 1); CHECK(etr_vkn_pre2_stat("min:hz_plain") >= HZ_N - 1); }
    etr_vkn_hiz_census(); etr_vkn_pre2_census();
    fprintf(stderr, "HIZ %d ext %d: frame 15 (fewer than the minimum) ops %s; boundaries %llu, phase-2 draws %llu, runs %llu\n", mode, ext, seq, (unsigned long long)etr_vkn_hiz_stat("bnd"),
            (unsigned long long)etr_vkn_hiz_stat("p2"), (unsigned long long)etr_vkn_hiz_stat("runs"));
    mk_dic_fn = NULL; dm_vk_indirect_count = 0; vkn_hiz_audit_set(8);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_hiz1(void) { run_hiz_case(1, 0); }
static void run_hiz1x(void) { run_hiz_case(1, 1); }
static void run_hiz2(void) { run_hiz_case(2, 1); }
static void run_hiz0(void) { run_hiz_case(0, 1); }
static void run_hiz1f(void) { g_hz_fwd = 1; run_hiz_case(1, 1); g_hz_fwd = 0; }   // [Р14] the game's forward matrix
static void run_rec1_fold_case(int m) {
    g_p2_r1 = m; run_pre2_case(0);
    if (m == 1) { CHECK(etr_vkn_rec1_stat("fold") >= 40); CHECK(etr_vkn_rec1_stat("draws") >= 80); CHECK_EQ(etr_vkn_rec1_stat("bad"), 0); }
    else CHECK_EQ(etr_vkn_rec1_stat("draws"), 0);
    etr_vkn_rec1_census();
    fprintf(stderr, "REC1FOLD %d: record draws %llu (from a counter record %llu), window set binds %llu, old path %llu\n", m, (unsigned long long)etr_vkn_rec1_stat("draws"),
            (unsigned long long)etr_vkn_rec1_stat("fold"), (unsigned long long)etr_vkn_rec1_stat("binds"), (unsigned long long)etr_vkn_rec1_stat("old"));
}
static void run_rec1_fold(void) { run_rec1_fold_case(1); }
// [5.15c 30.11] DM_VK_NATIVE_REC1_BDA=1 (the mock hands out device addresses): program M's merged VS reads its delta blocks through the
// addresses in the record - the frames of run_rec1 (256-byte blocks 256 apart; 64 KB ranges 16 KB apart): ONE window set bind for the 7
// draws in both (5.15b: 1 / 2 - the 5th past the window), what every draw reads = the base's, =2 decodes the addresses (0 mismatches),
// RUNS=1 one series of 6 + the 7th alone in both
static void run_rec1_bda(void) {
    dm_vk_bda_vkn = 1; mk_bda_ext = 1; g_r1_bdaj = 1; setenv("DM_VK_NATIVE_REC1_BDA", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", "0", 1);   // [5.4в]
    setenv("DM_VK_NATIVE_REC1_VTX", "0", 1);   // [5.15д] (5.15в as it was: M's VS reads no input - pulled, its 7th draw would join the series: run_rec1_vtx)
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    for (int cs = 0; cs < 2; cs++) {
        const uint64_t base = cs ? 0x10000 : 0x1100, step = cs ? 0x4000 : 256, range = cs ? 0x10000 : 256;
        mdr b0[16], b1[16], b3[16]; int s0 = 0, s1 = 0, s3 = 0, f0 = 0, f1 = 0, f3 = 0;
        etr_vkn_runs_test_set(0);
        etr_vkn_rec1_test_set(0); g_since = mk_seq; frame_r1(0, N, base, step, range);
        const int n0 = r1_journal(g_cb5, b0, 16, 0, &s0, &f0);
        etr_vkn_rec1_test_set(1); g_since = mk_seq; frame_r1(1, N, base, step, range);
        const int n1 = r1_journal(g_cb5, b1, 16, 1, &s1, &f1);
        CHECK_EQ(etr_vkn_rec1_stat("draws"), N); CHECK_EQ(etr_vkn_rec1_stat("old"), 0);
        CHECK_EQ(etr_vkn_rec1_stat("binds"), 1); CHECK_EQ(etr_vkn_rec1_stat("bind:7"), 1); CHECK_EQ(etr_vkn_rec1_stat("bind:5"), 0);   // (FIRST only: no window)
        etr_vkn_rec1_census();
        etr_vkn_rec1_test_set(2); g_since = mk_seq; frame_r1(0, N, base, step, range);
        CHECK_EQ(etr_vkn_rec1_stat("checks"), N); CHECK_EQ(etr_vkn_rec1_stat("bad"), 0); CHECK_EQ(etr_vkn_rec1_stat("shbinds"), 1);
        etr_vkn_rec1_test_set(1); etr_vkn_runs_test_set(1); g_r1_multi = 0; g_r1_longest = 0; g_since = mk_seq; frame_r1(1, N, base, step, range);
        const int n3 = r1_journal(g_cb5, b3, 16, 1, &s3, &f3);
        CHECK_EQ(n0, N); CHECK_EQ(n1, N); CHECK_EQ(n3, N); CHECK_EQ(s1, 1); CHECK_EQ(s3, 1);
        CHECK_EQ(g_r1_multi, 1); CHECK_EQ(g_r1_longest, 6u); CHECK_EQ(etr_vkn_runs_stat("lost"), 0);
        int same1 = n1 == n0, same3 = n3 == n0;
        for (int k = 0; k < n0 && k < n1 && k < n3; k++) {
            const int e1 = mdr_same(&b0[k], &b1[k]);
            if (!e1) fprintf(stderr, "bda case %d draw %d: base dyn %u/%u | record dyn %u/%u\n", cs, k, b0[k].dyn[0], b0[k].dyn[1], b1[k].dyn[0], b1[k].dyn[1]);
            same1 &= e1; same3 &= mdr_same(&b0[k], &b3[k]);
        }
        CHECK(same1); CHECK(same3);
        CHECK(etr_vkn_draw_stat("bda_prog") >= 1);   // (program M merged with its blocks through addresses)
        fprintf(stderr, "BDA case %d: window set binds %d (draws %d), series longest %u\n", cs, s1, n1, g_r1_longest);
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [5.15д 1.12] DM_VK_NATIVE_REC1_VTX (hle_etr_vkn_vtx.h): program V = M's VS reading a vertex input (location 0, the engine's RGBA32F stream of
// stride 16) - frame_r1's 7 draws, each stream one stride further, the 7th half a stride off. =1: V's merged VS pulls - no stream is bound for
// any of the 7 (no bind at binding 0), the record's slot 0 = each draw's stream address, vertexOffset 0, ONE series of all 7 (5.15в: 6 + the
// 7th alone, its stream at another base); what every draw reads (its stream from the record) = the base's (REC1=0); REC1=2 decodes the slot
// (0 mismatches). =2: the streams bound as before (6 + 1), every record draw's pulled plan checked: 7 checks a frame, 0 mismatches. =0: as
// 5.15в. PASS=2 (only programs with a fragment stage): V (VS-only) not pulled. The validator stays clean.
static void bundle_vtx(void) {
    const uint32_t in0 = 0;
    const xb vs[] = {{6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0}, {18, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 8, ~0u, 0}};
    write_bundle(g_ctrl[12], 0, vs, 2, 0, &in0, 1, k_synth_in, sizeof k_synth_in / 4);
}
static uint8_t g_progV[0x2c10] __attribute__((aligned(16)));
static int vb0_binds(VkCommandBuffer cb) { int n = 0; mk_ev e; for (int k = 0; nth_op(cb, MK_E_BIND_VB, k, &e); k++) n += e.u[0] == 0; return n; }
static void run_rec1_vtx_case(int vm, int pass) {
    char e[8]; snprintf(e, sizeof e, "%d", vm); setenv("DM_VK_NATIVE_REC1_VTX", e, 1); snprintf(e, sizeof e, "%d", pass); setenv("DM_VK_NATIVE_REC1_VTX_PASS", e, 1);
    dm_vk_bda_vkn = 1; mk_bda_ext = 1; g_r1_bdaj = 1; setenv("DM_VK_NATIVE_REC1_BDA", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", "0", 1);
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setup(NULL); bundle_pc16(); bundle_vtx();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[12]}; set_shaders(g_progV, 1, p); etr_vkn_draw_drain();
    g_r1_prog = g_progV;
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7 };
    const int pulled = vm == 1 && (pass & 1);
    CHECK_EQ(etr_vkn_vtx_stat("prog:0"), pulled ? 1 : 0);   // (V's modules: pulled)
    if (vm == 1 && !(pass & 1)) CHECK_EQ(etr_vkn_vtx_stat("prog:1"), 1);   // (not this pass)
    mdr b0[16], b1[16], b3[16]; int s0 = 0, s1 = 0, s3 = 0, f0 = 0, f1 = 0, f3 = 0;
    etr_vkn_runs_test_set(0);
    etr_vkn_rec1_test_set(0); g_since = mk_seq; frame_r1(0, N, 0x1100, 256, 256);
    const int n0 = r1_journal(g_cb5, b0, 16, 0, &s0, &f0);
    // =1 (REC1): single record draws
    g_r1_pullw = pulled ? 12 : -1; g_r1_recw = pulled ? 16 : 12;   // (V's record: VS push 0..3, FS 4..7, the deltas of blocks 6 / 18 at 8..11, slot 0 at 12 / 13)
    etr_vkn_rec1_test_set(1); g_since = mk_seq; frame_r1(1, N, 0x1100, 256, 256);
    const int n1 = r1_journal(g_cb5, b1, 16, 1, &s1, &f1), vb1 = vb0_binds(g_cb5);
    CHECK_EQ(etr_vkn_rec1_stat("draws"), N); CHECK_EQ(etr_vkn_rec1_stat("old"), 0);
    CHECK_EQ(vb1, pulled ? 0 : 2);   // (pulled: no stream bound at all; else [1.4] once for the 6 at its base + the 7th)
    if (pulled) { CHECK_EQ(etr_vkn_vtx_stat("pulled"), N); CHECK_EQ(etr_vkn_vtx_stat("old"), 0); CHECK_EQ(etr_vkn_vtx_stat("idx"), 3 * 4 + 4 * 3); }
    etr_vkn_rec1_census(); etr_vkn_vtx_census();
    // REC1=2: the records decoded against the binds (a pulled draw: its slot against its stream)
    etr_vkn_rec1_test_set(2); g_since = mk_seq; frame_r1(0, N, 0x1100, 256, 256);
    CHECK_EQ(etr_vkn_rec1_stat("checks"), N); CHECK_EQ(etr_vkn_rec1_stat("bad"), 0);
    // =1 + RUNS=1: the series
    etr_vkn_rec1_test_set(1); etr_vkn_runs_test_set(1); g_r1_multi = 0; g_r1_longest = 0; g_since = mk_seq; frame_r1(1, N, 0x1100, 256, 256);
    const int n3 = r1_journal(g_cb5, b3, 16, 1, &s3, &f3);
    CHECK_EQ(g_r1_multi, 1); CHECK_EQ(g_r1_longest, pulled ? 7u : 6u); CHECK_EQ(etr_vkn_runs_stat("lost"), 0);
    CHECK_EQ(etr_vkn_runs_stat("bind:4"), pulled ? 0 : 1);   // (5.15в: the 7th draw's stream at another base of its buffer)
    if (vm == 2) { CHECK_EQ(etr_vkn_vtx_stat("checks"), 3 * N); CHECK_EQ(etr_vkn_vtx_stat("bad_addr"), 0); CHECK_EQ(etr_vkn_vtx_stat("bad_fmt"), 0); }
    else CHECK_EQ(etr_vkn_vtx_stat("checks"), 0);
    etr_vkn_runs_census(); etr_vkn_vtx_census();
    CHECK_EQ(n0, N); CHECK_EQ(n1, N); CHECK_EQ(n3, N);
    int same1 = n1 == n0, same3 = n3 == n0;
    for (int k = 0; k < n0 && k < n1 && k < n3; k++) {
        const int e1 = mdr_same(&b0[k], &b1[k]);
        if (!e1) fprintf(stderr, "vtx draw %d: base vbo %llu dyn %u/%u | record vbo %llu dyn %u/%u\n", k, (unsigned long long)b0[k].vbo, b0[k].dyn[0], b0[k].dyn[1],
                         (unsigned long long)b1[k].vbo, b1[k].dyn[0], b1[k].dyn[1]);
        same1 &= e1; same3 &= mdr_same(&b0[k], &b3[k]);
    }
    CHECK(same1); CHECK(same3);
    CHECK(b0[1].vbo == b0[0].vbo + 16 && b0[6].vbo == b0[0].vbo + 6 * 16 + 8);   // (the frame's streams: one stride apart, the 7th half a stride off)
    fprintf(stderr, "VTX mode %d pass %d: pulled %d, stream binds at binding 0 %d, series longest %u, vtx checks %llu\n", vm, pass, pulled, vb1, g_r1_longest,
            (unsigned long long)etr_vkn_vtx_stat("checks"));
    g_r1_pullw = -1; g_r1_recw = 12; g_r1_prog = g_progM; etr_vkn_runs_test_set(0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_rec1_vtx(void) { run_rec1_vtx_case(1, 3); }
static void run_rec1_vtx2(void) { run_rec1_vtx_case(2, 3); }
static void run_rec1_vtx0(void) { run_rec1_vtx_case(0, 3); }
static void run_rec1_vtxp(void) { run_rec1_vtx_case(1, 2); }
// [5.15в 30.11] the counter is armed again after a quiet stretch when every "в" draw goes through the record (5.15). fast56: once disarmed
// (more than VKN_VIS_C_KEEP recordings took nothing) REC1's draws never asked again - only a refused take arms the next recording - so
// "from a counter record 0.0" for the rest of the run (the hidden drawn by the merged VS's condition). 4 frames with "в", 12 without,
// 8 with: REC1_ASK=1 - the last frames come from counter records again; =0 - none at all (as before: the record draws never ask).
// Program P with a fragment stage the merge rewrites (the synthetic stage given a Fragment entry point): its merged VS carries the
// condition word - the phone's OPAQUE path (cplain), not the "other visibility work" path that asks through fold_rec
static void run_rec1_rearm_case(int ask) {
    setenv("DM_VK_NATIVE_REC1_ASK", ask ? "1" : "0", 1);
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1); setenv("DM_VK_NATIVE_PRE2", "0", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32);
    etr_vkn_rec1_test_set(1); etr_vkn_runs_test_set(0);
    {   // (a fragment stage the merge rewrites: the synthetic one with a Fragment entry point - the merged VS then carries the condition word)
        static uint32_t fs1[sizeof g_fs0 / 4]; memcpy(fs1, g_fs0, sizeof fs1);
        for (size_t i = 5; i < sizeof fs1 / 4; i += fs1[i] >> 16) if ((fs1[i] & 0xffff) == 15) fs1[i + 1] = 4;
        const xb fs[] = {{10, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 0, ~0u, 0}, {22, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 8, ~0u, 0}};
        write_bundle(g_ctrl[8], 4, fs, 2, 0, NULL, 0, fs1, sizeof fs1 / 4);
    }
    const uint8_t *p[2] = {g_ctrl[7], g_ctrl[8]}; set_shaders(g_progP, 2, p); etr_vkn_draw_drain(); g_p2_fs = 1;   // (the merged VS with the condition word)
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    for (int s = 0; s < 8; s++) g_p2_pred[s] = 1;
    uint64_t fold[3]; int f = 0;
    for (int ph = 0; ph < 3; ph++) {
        g_p2_nocond = ph == 1;
        for (int n = ph == 0 ? 4 : ph == 1 ? 12 : 8; n > 0; n--, f++) {
            frame_pre2(f & 1);
            uint32_t *pred = vkn_vis_test_buf("pred"); if (pred) for (int s = 0; s < 8; s++) pred[s] = 1;
        }
        fold[ph] = etr_vkn_rec1_stat("fold");
    }
    g_p2_nocond = 0; g_p2_fs = 0;
    CHECK(etr_vkn_rec1_stat("draws") >= 8 * 24 - 16);   // (every draw through the record: the program's merged pipeline)
    CHECK_EQ(fold[1], fold[0]);    // (the quiet stretch: nothing under a condition)
    if (ask) { CHECK(fold[0] >= 8); CHECK(fold[2] - fold[1] >= 40); }   // (armed by the first frames, armed again after the stretch)
    else CHECK_EQ(fold[2], 0);     // (as on the phone: nothing asks - never armed; fast55 was armed by old-path draws only)
    CHECK_EQ(etr_vkn_rec1_stat("bad"), 0);
    etr_vkn_rec1_census(); etr_vkn_merge_census();
    fprintf(stderr, "REARM ask=%d: from counter records %llu before, %llu over the quiet stretch, %llu after\n", ask, (unsigned long long)fold[0],
            (unsigned long long)(fold[1] - fold[0]), (unsigned long long)(fold[2] - fold[1]));
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_rec1_rearm(void) { run_rec1_rearm_case(1); }
static void run_rec1_rearm0(void) { run_rec1_rearm_case(0); }
// [5.16 30.11] DM_VK_NATIVE_RUNS on the OPAQUE frames of 5.4 (8 surfaces under counter-carried "в" conditions): =1 at PRE2=0 - one multi-draw
// over the 8 counter records a frame (they bind nothing between them), every record drawn exactly once, drawn = visible; =1 at PRE2=1 - the
// held series of 5.4 and the record series together, still every record once; =2 - single commands, the shadow's joins checked
static void run_runs_fold(void) { g_p2_r1 = 1; g_p2_rn = 1; run_pre2_case(0); }
static void run_runs_pre2(void) { g_p2_r1 = 1; g_p2_rn = 1; run_pre2_case(1); }
static void run_runs_fold2(void) { g_p2_r1 = 1; g_p2_rn = 2; run_pre2_case(0); }
static void run_rec1_fold0(void) { run_rec1_fold_case(0); }
// ---- [mrg3 27.11] the merge's CPU on frames like the phone's: runs of L draws (a stream half a stride off ends a run: the next group
// starts at the other residue), L = 1 (every draw alone), 3 (the phone's ~2.4 / 3.7 a run), 200 (one run). ETR_MBENCH=1 runs it alone
// (no fork: gprof / timing), the test runs it once (MBENCH lines). us a draw of context 5's draws and its end, MERGE=0 against 1.
static double frame_mb(int slot, int n, int L) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x2000); setrt(c5, NULL, &g_tex[CTX_N]); set4(i_vp, c5, 0, 0, 64, 32);
    bind_prog(c5, g_progM);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ);
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < n; k++) {
        const uint64_t half = (k / L) % 2 ? 8 : 0;
        const NVNbufferRange r0 = {A(0x1100 + 256 * (uint64_t)k), 0x10000}, v0 = {A(0x2000 + 16 * (uint64_t)k + half), 64 * 16};
        bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_vbs(c5, 0, 1, &v0);
        update_ubo(c5, A(PC_BUF), PC_SZ, 0, 16, k_pd[k % 4]);
        draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3 + k % 2, A(0x3000) + 2 * (uint64_t)k);
    }
    const NVNcommandHandle e5 = end(c5); clock_gettime(CLOCK_MONOTONIC, &t1);
    for (int c = 0; c < CTX_N; c++) { submit(c == 5 ? e5 : end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);   // (the mock's log starts again: nothing in flight)
    return (double)(t1.tv_sec - t0.tv_sec) * 1e6 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e3;
}
static void run_mbench(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setenv("DM_VK_NATIVE_REC1", "0", 1);   // [5.15 30.11] (MERGE against the old path)
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(1, 256);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    const char *e = getenv("ETR_MBENCH"); const int BF = e && atoi(e) > 1 ? atoi(e) : 20, only = getenv("ETR_MBENCH_MODE") ? atoi(getenv("ETR_MBENCH_MODE")) : -1;
    enum { BN = 200 };
    static const int Ls[3] = {1, 3, 200};
    const int onlyL = getenv("ETR_MBENCH_L") ? atoi(getenv("ETR_MBENCH_L")) : 0;
    for (int li = 0; li < 3; li++) {
        if (onlyL && Ls[li] != onlyL) continue;
        double us[2] = {0, 0}; uint64_t runs = 0, rd = 0;
        for (int m = 0; m < 2; m++) {
            if (only >= 0 && m != only) continue;
            etr_vkn_merge_test_reset(m, 256);
            frame_mb(m, BN, Ls[li]);   // (warm)
            double t = 0;
            for (int f = 0; f < BF; f++) t += frame_mb((f + m) & 1, BN, Ls[li]);
            us[m] = t / (BF * (double)BN);
            if (m) { runs = etr_vkn_merge_stat("runs"); rd = etr_vkn_merge_stat("run_draws"); }
        }
        fprintf(stderr, "MBENCH L=%d: %.3f us a draw at MERGE=0, %.3f at MERGE=1 (%+.3f; runs %llu, draws in runs %llu)\n", Ls[li], us[0], us[1], us[1] - us[0],
                (unsigned long long)runs, (unsigned long long)rd);
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [1.4 27.11] the vertex streams once per buffer (hle_etr_vkn_vb1.h) on the merge's frame (program M, one stream of stride 16, 7 draws
// one stride apart, the 7th half a stride off): VB1=0 (the base), 1, 2 with MERGE=0, and VB1=1 with MERGE=1. What every draw reads (its
// stream offset = the bound offset + vertexOffset x 16) equals the base's in each; stream 0 is bound once a draw at 0 and 2, twice at 1 (the
// 7th's other residue); the merged run's commands carry V0 + k from a binding at the lowest base of the buffer.
static int vb_binds(VkCommandBuffer cb, uint32_t binding, int *nvo) {
    int n = 0; *nvo = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = g_since; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BIND_VB && binding >= e->u[0] && binding < e->u[0] + e->u[1]) n++;
        if (e->op == MK_E_DRAW_IDX && !e->a[3] && e->u[3]) (*nvo)++;   // (a plain draw with a vertexOffset)
    }
    pthread_mutex_unlock(&mk_mu);
    return n;
}
static void run_vb1(void) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1);
    setenv("DM_VK_NATIVE_REC1", "0", 1);   // [5.15 30.11] (VB1 of the old path and of MERGE's runs)
    setup(NULL); bundle_pc16();
    CHECK_EQ(etr_vkn_vb1_mode(), 1);   // (the default)
    etr_vkn_merge_test_reset(1, 256);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
    enum { N = 7, M = 4 };
    static const int k_vb[M] = {0, 1, 2, 1}, k_mg[M] = {0, 0, 0, 1};
    mdr j[M][16]; int n[M], nc[M], vb[M], nvo[M];
    for (int m = 0; m < M; m++) {
        etr_vkn_vb1_test_set(k_vb[m]); etr_vkn_merge_test_reset(k_mg[m], 256);
        g_since = mk_seq; frame_merge(m & 1, N);
        n[m] = merge_journal(g_cb5, j[m], 16, &nc[m]); vb[m] = vb_binds(g_cb5, 0, &nvo[m]);
    }
    fprintf(stderr, "VB1 binds of stream 0: base %d, =1 %d, =2 %d, =1 merged %d; plain draws with a vertexOffset %d %d %d %d; commands %d %d %d %d\n", vb[0], vb[1], vb[2], vb[3],
            nvo[0], nvo[1], nvo[2], nvo[3], nc[0], nc[1], nc[2], nc[3]);
    for (int m = 0; m < M; m++) {
        CHECK_EQ(n[m], N);
        int same = n[m] == n[0];
        for (int k = 0; k < n[0] && k < n[m]; k++) {
            const mdr *a = &j[0][k], *b = &j[m][k];
            const int e = a->count == b->count && a->ibo == b->ibo && a->vbo == b->vbo && a->ndyn == b->ndyn && !memcmp(a->dyn, b->dyn, 4 * a->ndyn) && !memcmp(a->pc, b->pc, 16);
            if (!e) fprintf(stderr, "vb1 mode %d draw %d: base vbo %llu, here %llu\n", m, k, (unsigned long long)a->vbo, (unsigned long long)b->vbo);
            same &= e;
        }
        CHECK(same);
    }
    CHECK_EQ(vb[0], N); CHECK_EQ(nvo[0], 0);   // the base: a bind a draw, no vertexOffset
    CHECK_EQ(vb[2], N); CHECK_EQ(nvo[2], 0);   // =2 draws as the base
    CHECK_EQ(etr_vkn_draw_stat("vb1_vid"), 0);  // (M's VS reads no VertexIndex)
    CHECK_EQ(vb[1], 2); CHECK(nvo[1] >= N - 2);   // =1: once for the 6, once for the 7th (another residue)
    CHECK_EQ(nc[3], 2); CHECK(vb[3] <= 2); CHECK(etr_vkn_draw_stat("vb1_run") >= 1);   // the run folded
    CHECK(etr_vkn_draw_stat("vb1_vcmp") >= N); CHECK_EQ(etr_vkn_draw_stat("vb1_vmis"), 0);
    CHECK(etr_vkn_draw_stat("vb1_draw") >= 2 * N);
    {   // the CPU of the draw path a draw on the mock (one thread, -O1; the driver's cost of a bind is not in it - the phone shows that)
        enum { BN = 200, BF = 30 }; double us[2] = {0, 0}; uint64_t binds[2] = {0, 0};
        etr_vkn_merge_test_reset(0, 256);
        for (int m = 0; m < 2; m++) {
            etr_vkn_vb1_test_set(m); frame_merge(m, BN);
            pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
            g_mrg_rec_us = 0; const uint64_t b0 = etr_vkn_draw_stat("vb_bind");
            for (int f = 0; f < BF; f++) { frame_merge((f + m) & 1, BN); pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu); }
            us[m] = g_mrg_rec_us / (BF * (double)BN); binds[m] = etr_vkn_draw_stat("vb_bind") - b0;
        }
        CHECK(binds[1] * 10 < binds[0]);
        fprintf(stderr, "VB1BENCH frames of %d draws: %.3f us a draw at VB1=0 (stream binds %.2f a draw), %.3f at VB1=1 (%.2f a draw)\n", BN, us[0],
                (double)binds[0] / (BF * (double)BN), us[1], (double)binds[1] / (BF * (double)BN));
    }
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_sets(void) {
    // ids 40 (binding 0, set 0), 41 (pool texture binding 16), 42 (pool sampler binding 22), 43 (set 5: left alone)
    uint32_t w[5 + 8 * 4] = {0x07230203u, 0x10000, 0, 100, 0}; size_t n = 5;
    const uint32_t ids[4][3] = {{40, 0, 0}, {41, 16, 0}, {42, 22, 0}, {43, 7, 5}};
    for (int i = 0; i < 4; i++) { const uint32_t a[4] = {4u << 16 | 71, ids[i][0], 33, ids[i][1]}, s[4] = {4u << 16 | 71, ids[i][0], 34, ids[i][2]}; memcpy(w + n, a, 16); n += 4; memcpy(w + n, s, 16); n += 4; }
    const uint32_t pb[2] = {16, 22}, ps[2] = {0, 1};
    CHECK_EQ(etr_vkn_draw_spv_sets(w, n, pb, ps, 2, 2), 4);   // 40 -> set 2; 41 -> binding 0 (its set 0 stays); 42 -> set 1 + binding 0
    CHECK(w[5 + 3] == 0 && w[5 + 7] == 2);                    // id 40: binding 0, set 2
    CHECK(w[13 + 3] == 0 && w[13 + 7] == 0);                  // id 41: binding 0, set 0
    CHECK(w[21 + 3] == 0 && w[21 + 7] == 1);                  // id 42: binding 0, set 1
    CHECK(w[29 + 3] == 7 && w[29 + 7] == 5);                  // id 43: untouched
    uint32_t bad[6] = {0x07230203u, 0x10000, 0, 10, 0, 0}; CHECK_EQ(etr_vkn_draw_spv_sets(bad, 6, pb, ps, 2, 2), -1);   // a zero word count
}
static void run_oldoff(void) {
    // =1: forced at boot (before flags_init and every reader), logged
    setenv("DM_GFX_WARM_SHADERS", "1", 1); unsetenv("DM_GFX_NO_WARM"); setenv("DM_GFX_PREP_SHADERS", "1", 1); setenv("DM_GFX_SHADER_REUSE", "1", 1);
    setenv("DM_GFX_BINDLESS_HEAP", "1", 1); setenv("DM_GFX_DESC_BUF", "1", 1);
    setenv("DM_VK_NATIVE", "1", 1); unsetenv("DM_VK_NATIVE_OLD_OFF");
    etr_vkn_boot();
    CHECK(!strcmp(getenv("DM_GFX_WARM_SHADERS"), "0") && !strcmp(getenv("DM_GFX_NO_WARM"), "1") && !strcmp(getenv("DM_GFX_PREP_SHADERS"), "0") && !strcmp(getenv("DM_GFX_SHADER_REUSE"), "0"));
    CHECK(!strcmp(getenv("DM_GFX_BINDLESS_HEAP"), "1") && !strcmp(getenv("DM_GFX_DESC_BUF"), "1"));   // the device's switches stay
    char b[600]; CHECK_EQ(etr_vkn_old_layers_off(b, sizeof b), 0);   // twice: nothing left to change
}
static void run_oldoff_bisect(void) {
    setenv("DM_GFX_WARM_SHADERS", "1", 1); setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_OLD_OFF", "0", 1);
    etr_vkn_boot();
    CHECK(!strcmp(getenv("DM_GFX_WARM_SHADERS"), "1") && !getenv("DM_GFX_NO_WARM"));
}
static void run_oldoff_mode2(void) {   // the safe-mode rule: at =2 and =0 the old path keeps every switch
    setenv("DM_GFX_WARM_SHADERS", "1", 1); setenv("DM_VK_NATIVE", "2", 1); unsetenv("DM_VK_NATIVE_OLD_OFF"); unsetenv("DM_GFX_NO_WARM");
    etr_vkn_boot();
    CHECK(etr_vkn_mode() == 2 && !strcmp(getenv("DM_GFX_WARM_SHADERS"), "1") && !getenv("DM_GFX_NO_WARM"));
}
static void run_oldoff_mode0(void) {
    setenv("DM_GFX_WARM_SHADERS", "1", 1); unsetenv("DM_VK_NATIVE"); unsetenv("DM_GFX_NO_WARM");
    etr_vkn_boot();
    CHECK(etr_vkn_mode() == 0 && !strcmp(getenv("DM_GFX_WARM_SHADERS"), "1") && !getenv("DM_GFX_NO_WARM"));
}

// ---- [3.6 / 3.8 26.11] the sort (hle_etr_vkn_sort.c) on the draw path, under the mock's DEPTH MODEL (mk_depth_on: every draw writes a
// rectangle of a depth hashed from what it reads - its indices at the bound offset + firstIndex, its streams, its set's buffers, the
// viewport - through the pipeline's compare op): a depth-only GEQUAL pass of programs A (own fragment stage, no storage) and B (vertex
// only) interleaved, with an ALWAYS draw (keeps its place) and a depth clear inside the pass in the middle. The same frame recorded with
// SORT=0 (base) and SORT=1 / PREMERGE=1 must leave the SAME depth texels; the sorted one binds fewer pipelines and indices.
static tex_t g_d16;
static int frame_sort(int slot, int extras) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot);
    g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    engine_cache(5, NULL, &g_d16, 0x2000); setrt(c5, NULL, &g_d16);   // 0x2000: depth test + write, GEQUAL (the engine's reverse Z)
    set4(i_vp, c5, 0, 0, 64, 32);
    bind_vbs(c5, 0, 1, &v0);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}}, b1 = {A(0x1500), 256};
    int draws = 0;
    for (int k = 0; k < 16; k++) {
        if (extras && k == 7) {   // a draw whose result depends on its place (ALWAYS): the held ones go first, it keeps its place
            engine_cache(5, NULL, &g_d16, 0x4000); bind_prog(c5, g_prog[1]); bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
            draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3002)); draws++;
            engine_cache(5, NULL, &g_d16, 0x2000);
        }
        if (extras && k == 11) ((void (*)(NVNcommandBuffer *, float, uint32_t, int, int))i_clds)(c5, 0.25f, 0xff, 0, 0);   // a clear inside the pass
        if (k & 1) { bind_prog(c5, g_prog[1]); bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1); }
        else {
            bind_prog(c5, g_prog[0]); bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c5, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
            bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
            const uint32_t d[4] = {(uint32_t)k * 77u, 1, 2, 3}; update_ubo(c5, A(0x1800), 16, 0, 16, d);
        }
        draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000) + 2 * (uint64_t)(k % 5)); draws++;   // (other indices: another rectangle)
    }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
    return draws;
}
static int depth_copy(uint16_t *out, size_t n) {
    vkn_img *im = etr_vkn_tex_img(&g_d16); uint32_t w = 0, h = 0;
    const uint16_t *px = im ? mk_depth_px(im->img, &w, &h) : NULL;
    if (!px || (size_t)w * h != n) return -1;
    memcpy(out, px, n * 2);
    return 0;
}
static void depth_reset(void) {   // (the next frame LOADs the previous content: start each recorded frame from the same texels)
    vkn_img *im = etr_vkn_tex_img(&g_d16); uint32_t w = 0, h = 0;
    uint16_t *px = im ? (uint16_t *)mk_depth_px(im->img, &w, &h) : NULL;
    if (px) for (size_t i = 0; i < (size_t)w * h; i++) px[i] = 0;
}
static void run_sort(void) {
    setenv("DM_VK_NATIVE_PCEN", "1", 1);
    mk_depth_on = 1;
    setup(NULL);
    mktex(&g_d16, NVN_FORMAT_DEPTH16, 64, 32, 500);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)(k * 7 % 13);
    static uint16_t base[64 * 32], sorted[64 * 32];
    for (int extras = 0; extras < 2; extras++) {
        // the base: SORT=0 (draws recorded at once)
        etr_vkn_sort_test_reset(0, 1, 1);
        frame_sort(0, extras); depth_reset();   // (the first frame enters the image: prologue, zero fill)
        g_since = mk_seq; const int nd = frame_sort(1, extras);
        CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), nd); const int pb0 = gfx_binds(g_cb5), ib0 = count_ops(g_cb5, MK_E_BIND_IB);
        CHECK_EQ(depth_copy(base, 64 * 32), 0);
        int nonzero = 0; for (int i = 0; i < 64 * 32; i++) nonzero += base[i] != 0;
        CHECK(nonzero > 200);   // (the model drew)
        // sorted: SORT=1, PREMERGE=1, from the same texels
        depth_reset();
        etr_vkn_sort_test_reset(1, 1, 1);
        g_since = mk_seq; CHECK_EQ(frame_sort(0, extras), nd);
        CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), nd);
        const int pb1 = gfx_binds(g_cb5), ib1 = count_ops(g_cb5, MK_E_BIND_IB);
        CHECK_EQ(depth_copy(sorted, 64 * 32), 0);
        int diff = 0; for (int i = 0; i < 64 * 32; i++) diff += base[i] != sorted[i];
        CHECK_EQ(diff, 0);   // THE CHECK: bit for bit the base depth
        if (extras) { CHECK(pb1 < pb0); CHECK_EQ(etr_vkn_sort_stat("lists"), 3); }   // (cut by the ALWAYS draw and by the clear)
        else { CHECK_EQ(pb1, 2); CHECK(pb0 >= 15); CHECK_EQ(etr_vkn_sort_stat("lists"), 1); CHECK_EQ(ib1, 1); CHECK(ib0 >= (etr_vkn_draw_ib1() == 1 ? 1 : 15)); }
        if (etr_vkn_draw_ib1() == 1) CHECK(ib1 <= ib0); else CHECK(ib1 < ib0);   // ([5.12] IB1=1: the base binds once a buffer too)
        CHECK_EQ(etr_vkn_sort_stat("taken"), 16); CHECK_EQ(etr_vkn_sort_stat("check_bad"), 0); CHECK(etr_vkn_sort_stat("moved") > 0);
        CHECK_EQ(etr_vkn_sort_stat("firstidx"), 16);
        { mk_ev e; int fi = 0; for (int k = 0; nth_op(g_cb5, MK_E_DRAW_IDX, k, &e); k++) fi += e.u[2] != 0; CHECK(fi > 0); }   // (firstIndex carries the offsets)
        // the journal mode: the base order replayed, the sort checked
        depth_reset();
        etr_vkn_sort_test_reset(2, 2, 1);
        g_since = mk_seq; frame_sort(1, extras);
        CHECK_EQ(gfx_binds(g_cb5), pb0); CHECK_EQ(count_ops(g_cb5, MK_E_BIND_IB), ib0);
        CHECK(etr_vkn_sort_stat("checks") >= 1); CHECK_EQ(etr_vkn_sort_stat("check_bad"), 0); CHECK_EQ(etr_vkn_sort_stat("firstidx"), 0);
        CHECK_EQ(depth_copy(sorted, 64 * 32), 0);
        diff = 0; for (int i = 0; i < 64 * 32; i++) diff += base[i] != sorted[i];
        CHECK_EQ(diff, 0);
        depth_reset();
    }
    // the census of the pre-pass context: 16 draws a frame, kinds, order-free share, distinct pipelines a recording
    etr_vkn_sort_test_reset(1, 1, 1);
    g_since = mk_seq; frame_sort(0, 0);
    etr_vkn_sort_cen(5, "close");
    CHECK_EQ(etr_vkn_sort_cen(5, "draws"), 16); CHECK_EQ(etr_vkn_sort_cen(5, "ownfs"), 8); CHECK_EQ(etr_vkn_sort_cen(5, "plain"), 8);
    CHECK_EQ(etr_vkn_sort_cen(5, "c_max"), 16); CHECK_EQ(etr_vkn_sort_cen(5, "taken"), 16); CHECK_EQ(etr_vkn_sort_cen(5, "indices"), 48);
    CHECK_EQ(etr_vkn_sort_cen(5, "ch_pipe"), 15); CHECK_EQ(etr_vkn_sort_cen(5, "recs"), 1); CHECK_EQ(etr_vkn_sort_cen(5, "distinct"), 2);
    etr_vkn_sort_census(); etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d DEPTH DRAWS %llu\n", mk_val_errors, mk_errors, (unsigned long long)mk_depth_draws);
}
static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); close(p[0]); g_fails = 0; const int c0 = g_checks; fn(); fprintf(stderr, "\nCHECKS %d\n", g_checks - c0); fflush(stderr); fflush(stdout); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
// [fast32 26.11] a bindless texture handle in a uniform word that an UpdateUniformBuffer of this recording rewrote: the draw must take the
// update's handle (NVN runs the update in GPU order; route B never writes it into the game's memory), as the old path's ubo_word does.
// The game's memory says texture id 3, the update says id 5; DM_VK_NATIVE_UBOWORD=0: id 3 (fast32). The draw dump names the program.
static void uboword_frame(void) {
    ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, 5, &g_tex[CTX_N + 2], NULL);   // texture id 5 (the update's)
    swait(&g_slot_sync[7][0], UINT64_MAX); begin(cbuf(7, 0));
    void *c7 = cbuf(7, 0); g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7));
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[1] = {{A(0x1100), 256}}, fs[1] = {{A(0x1000), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);
    const uint32_t h5[4] = {5, 0, 0, 0}; update_ubo(c7, A(0x1000), 256, 0, 16, h5);   // the handle word rewritten in the command stream
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    submit(end(c7)); qfence(&g_slot_sync[7][0]); flush(); swait(&g_slot_sync[7][0], UINT64_MAX);
}
static void uboword_check(int want_id) {
    mk_ev s0; CHECK(sets_at(g_cb7, 2, &s0, 0));
    const mk_dw *t = mk_set_dw((VkDescriptorSet)(uintptr_t)s0.a[1], 10, 0);
    vkn_img *want = etr_vkn_tex_img(&g_tex[want_id == 5 ? CTX_N + 2 : CTX_N + 1]), *other = etr_vkn_tex_img(&g_tex[want_id == 5 ? CTX_N + 1 : CTX_N + 2]);
    const mk_obj *v = t ? mk_obj_of(MK_H(t->view)) : NULL;
    CHECK(v && want && other && v->vci.image == want->img && v->vci.image != other->img);
}
static void run_uboword(void) {
    char key[17];   // (the key of A's fragment control bytes as bundles() fills them)
    for (int i = 0; i < NCTRL; i++) memset(g_ctrl[i], 0x40 + i, sizeof g_ctrl[i]);
    xbg_shader_control_key(g_ctrl[1], key); setenv("DM_VK_NATIVE_DRAWDUMP", key, 1); fprintf(stderr, "DUMPKEY %s\n", key);
    setup(NULL); mktex(&g_tex[CTX_N + 2], NVN_FORMAT_RGBA8, 8, 8, 301);
    g_since = mk_seq; uboword_frame();
    CHECK_EQ(etr_vkn_draw_stat("uw_ov"), 2); CHECK_EQ(etr_vkn_draw_stat("uw_ov_diff"), 1);   // (the handle word and the sampler word, both in the update; the handle differs)
    uboword_check(5);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_uboword0(void) {
    setenv("DM_VK_NATIVE_UBOWORD", "0", 1); setenv("DM_VK_NATIVE_DRAWDUMP", "0", 1);
    setup(NULL); mktex(&g_tex[CTX_N + 2], NVN_FORMAT_RGBA8, 8, 8, 301);
    g_since = mk_seq; uboword_frame();
    CHECK_EQ(etr_vkn_draw_stat("uw_ov"), 0); CHECK(etr_vkn_draw_stat("uw_mem") >= 1);
    uboword_check(3);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static int run(void (*fn)(void), const char *name, char *buf, size_t n) {
    const int r = child(fn, buf, n);
    const char *c = strstr(buf, "\nCHECKS "); if (c) g_checks += atoi(c + 8);
    if (r || getenv("ETR_TEST_VERBOSE")) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
// ---- [3.15 26.11] the pre-pass without the culling geometry stage ----
#include "etr_vkn_tricull_synth.inc"
#include "../hle_etr_vkn_tricull.h"
static uint8_t g_progG[2][0x2c10] __attribute__((aligned(16)));   // VS + GS (prezdraw), VS + GS + FS (prezdrawalpha)
static void gs_setup(int fwd, const char *mode) {
    g_fwd = fwd; if (mode) setenv("DM_VK_NATIVE_TRICULL", mode, 1); else unsetenv("DM_VK_NATIVE_TRICULL");
    setup(NULL);
    const uint32_t in0 = 0;
    write_bundle(g_ctrl[9], 0, NULL, 0, 0, &in0, 1, k_vs_vert_O0, sizeof k_vs_vert_O0 / 4);
    const xb gb[] = {{21, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 65536, 2, 1, ~0u, 0}};   // its block (gp_c4, uniform slot 1)
    write_bundle(g_ctrl[10], 3, gb, 1, 0, NULL, 0, k_gs_pass_geom_O0, sizeof k_gs_pass_geom_O0 / 4);
    write_bundle(g_ctrl[11], 4, NULL, 0, 0, NULL, 0, k_fs_ok_frag_O0, sizeof k_fs_ok_frag_O0 / 4);
    const uint8_t *a[2] = {g_ctrl[9], g_ctrl[10]}, *b[3] = {g_ctrl[9], g_ctrl[10], g_ctrl[11]};
    set_shaders(g_progG[0], 2, a); set_shaders(g_progG[1], 3, b); etr_vkn_draw_drain();
}
static void gs_frame(int slot) {   // DEPTH_OCCLUSION: one draw of each program
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c5 = cbuf(5, slot); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c5, 0, 1, &v0);
    bind_prog(c5, g_progG[0]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    bind_prog(c5, g_progG[1]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
}
static void gs_pipes(VkShaderStageFlagBits want1, VkShaderStageFlagBits want2) {   // the stages of the two pre-pass pipelines bound (the mock keeps 2)
    mk_ev p0, p1; CHECK(nth_op(g_cb5, MK_E_BIND_PIPE, 0, &p0) && nth_op(g_cb5, MK_E_BIND_PIPE, 1, &p1));
    mk_obj *o0 = mk_obj_of(p0.a[0]), *o1 = mk_obj_of(p1.a[0]);
    CHECK(o0 && o1);
    if (!o0 || !o1) return;
    CHECK_EQ(o0->gp.stage[0], VK_SHADER_STAGE_VERTEX_BIT); CHECK_EQ(o1->gp.stage[0], VK_SHADER_STAGE_VERTEX_BIT);
    if (want1) { CHECK_EQ(o0->gp.nst, 2); CHECK_EQ(o0->gp.stage[1], want1); } else CHECK_EQ(o0->gp.nst, 1);
    CHECK_EQ(o1->gp.nst, 2); CHECK_EQ(o1->gp.stage[1], want2);
}
static void run_gsdrop(void) {   // =1 (default) with fwd_direct: both programs lose the geometry stage (the alpha one keeps VS + FS)
    gs_setup(1, NULL);
    CHECK_EQ(etr_vkn_tricull_mode(), 1); CHECK_EQ(etr_vkn_tricull_stat("drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("bindings"), 2);   // (the stage's block left the set layouts)
    g_since = mk_seq; gs_frame(0);
    CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 2);
    gs_pipes(0, VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK_EQ(etr_vkn_tricull_stat("draws_drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("idx_drop"), 9); CHECK_EQ(etr_vkn_tricull_stat("draws_keep"), 0);
    g_since = mk_seq; gs_frame(1); CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 2);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_gskeep(void) {   // no fwd_direct in the image: the records are read, the stage stays
    gs_setup(0, NULL);
    CHECK_EQ(etr_vkn_tricull_stat("drop"), 0); CHECK_EQ(etr_vkn_tricull_stat("k_records"), 2); CHECK_EQ(etr_vkn_tricull_stat("bindings"), 0);
    g_since = mk_seq; gs_frame(0);
    gs_pipes(VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_GEOMETRY_BIT);
    CHECK_EQ(etr_vkn_tricull_stat("draws_keep"), 2);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// [3.15б 27.11] the records are read (no fwd_direct) but our compute cull writes them: the stage leaves the pipelines, every pre-pass draw
// is noted with the GS word its uniform slot 1 holds (an update of this recording first), the index list, the vertex stream, the VS rows;
// an indirect draw of the context flushes the pending packets first (reason "indirect"); without the writer the stage stays (run_gskeep)
static void run_gsncull(void) {
    g_nc_writer = 1;
    gs_setup(2, NULL);
    CHECK_EQ(etr_vkn_tricull_stat("drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("k_records"), 0);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c5 = cbuf(5, 0); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c5, 0, 1, &v0);
    const uint32_t mem_word[2] = {0, 0x4009};   // the GS block in memory: slot 9, back-face test
    memcpy((void *)(uintptr_t)A(0x5000), mem_word, 8);
    const float vrow[4] = {1.5f, 2.5f, 3.5f, 4.5f}; memcpy((void *)(uintptr_t)A(0x5400), vrow, 16);
    bind_ubo(c5, NVN_SHADER_STAGE_GEOMETRY, 1, A(0x5000), 256); bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 0, A(0x5400), 256);
    g_since = mk_seq;
    bind_prog(c5, g_progG[0]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    const uint32_t upd[4] = {0, 0xc00b, 0, 0}; update_ubo(c5, A(0x5000), 256, 0, 16, upd);   // the GPU-ordered 16 bytes: slot 11, mirrored view
    bind_prog(c5, g_progG[1]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000));
    const uint32_t rec[5] = {0, 1, 0, 0, 0}; memcpy((void *)(uintptr_t)A(0x6000), rec, 20);
    bind_prog(c5, g_progG[0]); draw_ind(c5, A(0x3000), A(0x6000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    CHECK_EQ(g_nc_notes, 2);
    CHECK_EQ(g_nc_in[0].word, 0x4009); CHECK_EQ(g_nc_in[1].word, 0xc00b);
    CHECK_EQ(g_nc_in[0].count, 6); CHECK_EQ(g_nc_in[1].count, 3); CHECK_EQ(g_nc_in[0].isz, 2); CHECK_EQ(g_nc_in[0].ib, A(0x3000));
    CHECK_EQ(g_nc_in[0].vb.addr, A(0x2000)); CHECK_EQ(g_nc_in[0].vb.size, 64 * 16); CHECK_EQ(g_nc_in[0].nrows, 2);
    CHECK(g_nc_rows[0][0] == 1.5f && g_nc_rows[0][3] == 4.5f);
    CHECK_EQ(g_nc_flush[ETR_NC_W_INDIRECT], 2);   // the indirect draw found both packets pending
    CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 3);   // (the mock counts the indirect one as an indexed draw too)
    gs_pipes(0, VK_SHADER_STAGE_FRAGMENT_BIT);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d NC %d\n", mk_val_errors, mk_errors, g_nc_notes);
}
// [cull4 28.11] the phone (fast37c): "our own loops (2.3 / 2.4) bypass the cull's feed". They draw through the 2.1 twins' ONE call per draw
// (etr_vkn_draw_wrapped: the 16 bytes, the vertex streams and the draw in one) - here the same draws as run_gsncull made that way: the
// notes carry exactly what the NVN-call path's carry (word from the draw's own 16 bytes, count, index list, stream, VS rows), the shading
// pass's indirect draw is read by the ledger (ind_read) and flushes the pending packets first
static void run_gsncull_own(void) {
    g_nc_writer = 1;
    gs_setup(2, NULL);
    CHECK_EQ(etr_vkn_tricull_stat("drop"), 2); CHECK_EQ(etr_vkn_tricull_stat("k_records"), 0);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c5 = cbuf(5, 0); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    const uint32_t mem_word[2] = {0, 0x4009};
    memcpy((void *)(uintptr_t)A(0x5000), mem_word, 8);
    const float vrow[4] = {1.5f, 2.5f, 3.5f, 4.5f}; memcpy((void *)(uintptr_t)A(0x5400), vrow, 16);
    bind_ubo(c5, NVN_SHADER_STAGE_GEOMETRY, 1, A(0x5000), 256); bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 0, A(0x5400), 256);
    g_since = mk_seq;
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    const uint32_t u0[4] = {0, 0x4009, 0, 0}, u1[4] = {0, 0xc00b, 0, 0};   // (the twins' 16 bytes of each draw: slot 9 back-face; slot 11 mirrored)
    etr_vkn_wdraw d = {.ubo_buf = A(0x5000), .ubo_size = 256, .ubo_off = 0, .ubo_n = 16, .ubo_data = u0, .has_ubo = 1, .has_vb = 1, .nvb = 1, .vb = &v0,
                       .ind = 0, .prim = NVN_DRAW_PRIMITIVE_TRIANGLES, .itype = NVN_INDEX_TYPE_UNSIGNED_SHORT, .count = 6, .ib = A(0x3000), .ind_addr = 0};
    bind_prog(c5, g_progG[0]); etr_vkn_draw_wrapped(c5, &d);
    d.ubo_data = u1; d.count = 3; bind_prog(c5, g_progG[1]); etr_vkn_draw_wrapped(c5, &d);
    const uint32_t rec[5] = {0, 1, 0, 0, 0}; memcpy((void *)(uintptr_t)A(0x6000), rec, 20);
    d.ubo_data = u0; d.has_vb = 0; d.ind = 1; d.count = 0; d.ind_addr = A(0x6000); bind_prog(c5, g_progG[0]); etr_vkn_draw_wrapped(c5, &d);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    CHECK_EQ(g_nc_notes, 2);
    CHECK_EQ(g_nc_in[0].word, 0x4009); CHECK_EQ(g_nc_in[1].word, 0xc00b);
    CHECK_EQ(g_nc_in[0].count, 6); CHECK_EQ(g_nc_in[1].count, 3); CHECK_EQ(g_nc_in[0].isz, 2); CHECK_EQ(g_nc_in[0].ib, A(0x3000));
    CHECK_EQ(g_nc_in[0].vb.addr, A(0x2000)); CHECK_EQ(g_nc_in[0].vb.size, 64 * 16); CHECK_EQ(g_nc_in[0].nrows, 2);
    CHECK(g_nc_rows[0][0] == 1.5f && g_nc_rows[0][3] == 4.5f);
    CHECK_EQ(g_nc_flush[ETR_NC_W_INDIRECT], 2);
    CHECK_EQ(g_nc_reads, 1); CHECK_EQ(g_nc_read[0], A(0x3000)); CHECK_EQ(g_nc_read[1], 2); CHECK_EQ(g_nc_read[2], A(0x6000));
    CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 3);
    gs_pipes(0, VK_SHADER_STAGE_FRAGMENT_BIT);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d NC %d READS %d\n", mk_val_errors, mk_errors, g_nc_notes, g_nc_reads);
}
// [fast40] S_SSBO_UBO widening (automap 2.47 MiB bitfield + paired pointers where word+2 is the next pointer's low word)
static void run_ssbo_widen_case(int widen) {
    setenv("DM_VK_NATIVE_SSBO_WIDEN", widen ? "1" : "0", 1);
    setup(NULL);
    const char *why = NULL;
    vkn_pool *big = vkn_pool_create(4u << 20, 4096, VKN_PU_STREAM, 1, &why); CHECK(big != NULL);
    static uint8_t ctrl_sw[0x880], prog_sw[0x2c10] __attribute__((aligned(16)));
    memset(ctrl_sw, 0x79, sizeof ctrl_sw);
    const xb fs_sw[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0},
                        {10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 3u << 16 | 4, ~0u, 0}};
    spv_with((const uint32_t[][2]){{50, 4}, {51, 10}}, 2);
    write_bundle(ctrl_sw, 4, fs_sw, 2, 0, NULL, 0, g_spv, g_nspv);
    const uint8_t *ps[2] = {g_ctrl[0], ctrl_sw}; set_shaders(prog_sw, 2, ps); etr_vkn_draw_drain();
    // FS slot 0 words 4..6: pointer into 4 MiB pool at +0x10000, word+2 = 0x1234 (looks like next ptr low 32 bits)
    const uint64_t pa = (uint64_t)(uintptr_t)(big->cpu + 0x10000);
    uint32_t *w = (uint32_t *)(g_mem + 0x1000);
    w[4] = (uint32_t)pa; w[5] = (uint32_t)(pa >> 32); w[6] = 0x1234u;
    g_since = mk_seq;
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c7 = cbuf(7, 0); g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7));
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]); set4(i_vp, c7, 0, 0, 64, 32);
    bind_prog(c7, prog_sw);
    const NVNbufferRange r0 = {A(0x1000), 256}, v0 = {A(0x2000), 64 * 16};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, &r0); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, &r0); bind_vbs(c7, 0, 1, &v0);
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    // second draw: word+2 invalid (0xffffffff) -> widens to full rest (3.94 MiB) at =1, capped to 256 KiB at =0
    w[6] = 0xffffffffu;
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    mk_ev e0, e1;
    CHECK(sets_at(g_cb7, 2, &e0, 0));
    const mk_dw *dw0 = mk_set_dw((VkDescriptorSet)(uintptr_t)e0.a[1], 10, 0); CHECK(dw0 != NULL);
    if (dw0) CHECK_EQ(dw0->range, widen ? (4u << 20) - 0x10000 : 0x1234u);
    if (!widen) {
        CHECK(sets_at(g_cb7, 2, &e1, 1));
        const mk_dw *dw1 = mk_set_dw((VkDescriptorSet)(uintptr_t)e1.a[1], 10, 0); CHECK(dw1 && dw1->range == 256 * 1024);
    }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_ssbo_widen(void) { run_ssbo_widen_case(1); }
static void run_ssbo_widen0(void) { run_ssbo_widen_case(0); }
// [fast41] nc_row when VS UBO sits in the last 64 KiB of its pool (r->addr + 0x10000 > pool_end, while the read row [a, a+16) is inside)
static void run_ncrow_tail_case(int on) {
    setenv("DM_VK_NATIVE_NCROW_TAIL", on ? "1" : "0", 1);
    g_nc_writer = 1;
    gs_setup(2, NULL);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c5 = cbuf(5, 0); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c5, 0, 1, &v0);
    const uint32_t mem_word[2] = {0, 0x4009}; memcpy((void *)(uintptr_t)A(0x5000), mem_word, 8);
    const uint64_t tail = (1u << 20) - 256u;   // 256 B before pool end, bound with 64 KiB range (as Eternal binds c3/c4/c13)
    const float vrow[4] = {7.25f, -1.5f, 2.0f, -3.5f}; memcpy((void *)(uintptr_t)A(tail), vrow, 16);
    bind_ubo(c5, NVN_SHADER_STAGE_GEOMETRY, 1, A(0x5000), 256);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 0, A(tail), 0x10000);
    bind_prog(c5, g_progG[0]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    CHECK_EQ(g_nc_notes, 1);
    if (on) CHECK(g_nc_rows[0][0] == 7.25f && g_nc_rows[0][3] == -3.5f);
    else CHECK(g_nc_rows[0][0] == 0.0f && g_nc_rows[0][3] == 0.0f);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_ncrow_tail(void) { run_ncrow_tail_case(1); }
// [ubo 29.11] a device with maxUniformBufferRange 16 KiB (the spec's minimum; Adreno 5xx class): every uniform range the draws write stays
// inside it - the 64 KiB pool-tail block (cut), the blocks without a resource (the zero block) - and every dynamic offset is checked (mk_dyn_check)
static void run_ubo_lim_case(uint32_t lim) {
    mk_ubo_range = lim; setenv("DM_VK_NATIVE_NCROW_TAIL", "1", 1);
    gs_setup(2, NULL);
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c5 = cbuf(5, 0); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c5, 0, 1, &v0);
    bind_ubo(c5, NVN_SHADER_STAGE_VERTEX, 0, A((1u << 20) - 256u), 0x10000);   // (the pool tail: cut to the pool end)
    bind_prog(c5, g_progG[0]); draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));   // the GS block (65536 declared) without a resource: the zero block
    bind_ubo(c5, NVN_SHADER_STAGE_GEOMETRY, 1, A(0x8000), 0x10000);   // a 64 KiB block: cut to maxUniformBufferRange
    draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    bind_ubo(c5, NVN_SHADER_STAGE_GEOMETRY, 1, A((1u << 20) - 256u), 0x10000);   // [fast41] a 64 KiB block 256 B before the pool end: range to the end
    draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_ubo16k(void) { run_ubo_lim_case(16384); }
static void run_ubo64k(void) { run_ubo_lim_case(0); }
static void run_ncrow_tail0(void) { run_ncrow_tail_case(0); }
// [ghostfix] End-to-end draw resolve_one + bin_of: depth sampled layout (DM_VK_NATIVE_DEPTH_GENERAL) +
// compare_by_use (DM_VK_NATIVE_COMPARE_BY_USE: plain binding gets compareEnable=FALSE, Dref bit 14 gets compareEnable=TRUE).
static void run_ghostfix_draw_case(int on) {
    setenv("DM_VK_NATIVE_DEPTH_GENERAL", on ? "1" : "0", 1);
    setenv("DM_VK_NATIVE_COMPARE_BY_USE", on ? "1" : "0", 1);
    setenv("DM_VK_NATIVE_SAMP_FIX", on ? "1" : "0", 1);
    setup(NULL);
    // Register depth texture g_tex[CTX_N] at id 4 and a compare sampler at id 5
    ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, 4, &g_tex[CTX_N], NULL);
    static uint8_t cmp_so[64];
    samp_builder_t sb; memset(&sb, 0, sizeof sb);
    sb.p.minf = 1; sb.p.magf = 1; sb.p.ws = sb.p.wt = sb.p.wr = 7;
    sb.p.lod_min = -1000.0f; sb.p.lod_max = 1000.0f; sb.p.aniso = 1.0f;
    sb.p.cmp_mode = 1; sb.p.cmp_func = 4;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(cmp_so, &sb) == 1);
    ((void (*)(const void *, int, const void *))i_sreg)(g_spool, 5, cmp_so);
    // Custom FS bundle with binding 10 (plain) and binding 11 (Dref bit 14) both sampling depth id 4 + sampler id 5
    static uint8_t gf_ctrl[0x880], gf_prog[0x2c10] __attribute__((aligned(16)));
    memset(gf_ctrl, 0x9a, sizeof gf_ctrl);
    const xb fs[] = {
        {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0},
        {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u},
        {11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u | (1u << 14)},
    };
    spv_with((const uint32_t[][2]){{50, 4}, {51, 10}, {52, 11}}, 3);
    write_bundle(gf_ctrl, 4, fs, 3, 0, NULL, 0, g_spv, g_nspv);
    const uint8_t *gf[2] = {g_ctrl[0], gf_ctrl};
    set_shaders(gf_prog, 2, gf); etr_vkn_draw_drain();
    // FS slot 0 words: tex id 4, sampler id 5
    uint32_t *w = (uint32_t *)(g_mem + 0x1000); w[0] = 4; w[1] = 5;
    g_since = mk_seq;
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][0], UINT64_MAX); begin(cbuf(c, 0)); }
    void *c7 = cbuf(7, 0); g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7));
    engine_cache(7, &g_tex[7], NULL, 0x4000);
    setrt(c7, &g_tex[7], NULL);
    set4(i_vp, c7, 0, 0, 64, 32); set4(i_sc, c7, 0, 0, 64, 32);
    bind_prog(c7, gf_prog);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fsr[1] = {{A(0x1000), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 1, fsr);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(c7, 0, 1, &v0);
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));   // second draw exercises bin_of memo
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, 0))); qfence(&g_slot_sync[c][0]); }
    qfence(&g_frame_sync[0]); flush(); swait(&g_frame_sync[0], UINT64_MAX);
    mk_ev e0; CHECK(sets_at(g_cb7, 2, &e0, 0));
    const mk_dw *dw10 = mk_set_dw((VkDescriptorSet)(uintptr_t)e0.a[1], 10, 0);
    const mk_dw *dw11 = mk_set_dw((VkDescriptorSet)(uintptr_t)e0.a[1], 11, 0);
    CHECK(dw10 && dw11);
    if (dw10 && dw11) {
        const VkImageLayout want_lay = on ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        CHECK_EQ(dw10->layout, want_lay);
        CHECK_EQ(dw11->layout, want_lay);
        mk_obj *s10 = mk_obj_of(MK_H(dw10->smp)), *s11 = mk_obj_of(MK_H(dw11->smp));
        CHECK(s10 && s11);
        if (s10 && s11) {
            CHECK_EQ(s10->sci.compareEnable, on ? VK_FALSE : VK_TRUE);
            CHECK_EQ(s11->sci.compareEnable, VK_TRUE);
            CHECK(on ? dw10->smp != dw11->smp : dw10->smp == dw11->smp);
            CHECK(s10->sci.minLod == (on ? 0.0f : -1000.0f) && s10->sci.maxLod == (on ? 0.25f : -999.75f));
        }
    }
    CHECK(on ? etr_vkn_samp_cmp_stripped() >= 1 : etr_vkn_samp_cmp_stripped() == 0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_ghostfix_draw(void) { run_ghostfix_draw_case(1); }
static void run_ghostfix_draw0(void) { run_ghostfix_draw_case(0); }
static void run_gs0(void) {   // DM_VK_NATIVE_TRICULL=0: as fast32
    gs_setup(1, "0");
    CHECK_EQ(etr_vkn_tricull_stat("k_mode"), 2);
    g_since = mk_seq; gs_frame(0);
    gs_pipes(VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_GEOMETRY_BIT);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;   // [ubo 29.11] every vkCmdBindDescriptorSets: dynamic offsets aligned, inside their buffers (the children inherit it)
    if (getenv("ETR_MBENCH")) { setvbuf(stderr, NULL, _IONBF, 0); run_mbench(); return g_fails; }   // [mrg3 27.11]
    static char out[1 << 21];
    CHECK(run(run_draw, "run_draw", out, sizeof out) == 0);
    HAS("[vkn] draw (package 2.3): 21 native entries"); HAS("[vkn] old layers off (2.7):");
    HAS("[vkn] draw/10s: 14 draws recorded since start"); HAS("[vkn] draw programs: set 5");
    HAS(RED "[vkn] draw: graphics program"); HAS(RED "[vkn] draw: a draw was dropped (program failed)");
    HAS(RED "[vkn] draw: a draw was dropped (index buffer in no pool)"); CHECK(!strstr(out, "dropped (byte indices)"));
    HAS("programs with a 3D pool array on the texture heap 1 (DM_VK_NATIVE_POOL3D=1)");
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_cost0, "run_cost0", out, sizeof out) == 0); HAS("DM_VK_NATIVE_COST=0");
    CHECK(run(run_pool3d0, "run_pool3d0", out, sizeof out) == 0); HAS("DM_VK_NATIVE_POOL3D=0"); HAS(RED "[vkn] draw: graphics program"); HAS("3D pool array");   // [хвосты 26.11]
    CHECK(run(run_v, "run_v", out, sizeof out) == 0); HAS("scheme 3 = \"в\" (the pre-pass flag)");   // (the PERF / draw-part lines need presents: the stats above)
    HAS("\"в\" writer: variant draws 3, own fragment stage (unknown) 2, variant failed 0"); HAS("byte-index draws widened 2 (12 indices)"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    for (g_wpc_mode = 0; g_wpc_mode <= 2; g_wpc_mode++) {   // [5.13 30.11]
        CHECK(run(run_wpc, "run_wpc", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        char w[64]; snprintf(w, sizeof w, "DM_VK_NATIVE_VIS_WPC=%d in effect %d", g_wpc_mode, g_wpc_mode); HAS(w);
        if (g_wpc_mode == 2) HAS("[vkn] vis \"в\" writer stamp verify [5.13]: fragments whose pushed stamp differs from the ring's 0");
    }
    CHECK(run(run_fold, "run_fold", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] vis fold [2.2]: DM_VK_NATIVE_VIS_FOLD=1");   // [2.2 27.11]
    CHECK(run(run_passkey, "run_passkey", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *a = strstr(out, "AKEY "); char want[160] = "?"; if (a) snprintf(want, sizeof want, "OPAQUE pass fs=%.16s RGBA8 +D32FS8 64x32", a + 5); HAS(want); }
    HAS("DEPTH_OCCLUSION pass fs=none depth-only D32FS8 64x32"); CHECK(!strstr(out, "pass fs=?"));
    CHECK(run(run_sets, "run_sets", out, sizeof out) == 0);
    CHECK(run(run_pc16, "run_pc16", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.7]
    HAS("[vkn] pc16 [3.7] DM_VK_NATIVE_PC16=1: block-8 stages rewritten VS 1 (block kept for dynamic rows 1), FS 1 (0)"); HAS("draws by push constant 5 (pushes 5, 160 B)");
    HAS("DM_VK_NATIVE_PC16=1");
    CHECK(run(run_pc16_0, "run_pc16_0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_pc16_sort, "run_pc16_sort", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.6 / 3.8 + 3.7 26.11]
    CHECK(run(run_pc16_2, "run_pc16_2", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[=2] stages that would be rewritten 2, compared ");
    CHECK(strstr(out, "mismatches 0") != NULL);
    CHECK(run(run_merge, "run_merge", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.6б 27.11]
    HAS("[vkn] merge/10s [3.6б] (MERGE=1, device ok)"); HAS("programs since start: merged 1");
    CHECK(run(run_pre2, "run_pre2", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] pre2 (5.4): DM_VK_NATIVE_PRE2=1"); HAS("[vkn] pre2/10s [5.4] (PRE2=1");   // [5.4 30.11]
    CHECK(run(run_pre2_st, "run_pre2_st", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [5.16 30.11]
    CHECK(run(run_pre2_0, "run_pre2_0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] pre2 (5.4): DM_VK_NATIVE_PRE2=0");
    CHECK(run(run_rec1, "run_rec1", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] rec1 [5.15]/10s (REC1=1"); HAS("[vkn] rec1 [5.15]/10s (REC1=2");   // [5.15 30.11]
    { const char *v = out; while ((v = strstr(v, "REC1 case"))) { printf("%.*s\n", (int)strcspn(v, "\n"), v); v++; } }
    { const char *v = out; while ((v = strstr(v, "RUNS case"))) { printf("%.*s\n", (int)strcspn(v, "\n"), v); v++; } }   // [5.16 30.11]
    CHECK(run(run_rec1_min, "run_rec1_min", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] pre2 min (5.4в): DM_VK_NATIVE_PRE2_MIN=1"); HAS("[vkn] pre2 min/10s [5.4в] (PRE2_MIN=1"); HAS("[vkn] pre2 min/10s [5.4в] (PRE2_MIN=2");   // [5.4в 1.12]
    CHECK(run(run_rec1_min_single, "run_rec1_min_single", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [5.4г 1.12]
    { static void (*const k_hz[5])(void) = {run_hiz1, run_hiz1x, run_hiz2, run_hiz1f, run_hiz0}; static const char *const k_hzn[5] = {"run_hiz1", "run_hiz1x", "run_hiz2", "run_hiz1f", "run_hiz0"};
      for (int k = 0; k < 5; k++) {   // [5.4г 1.12] the two-phase pre-pass; [Р14] run_hiz1f: the game's forward matrix
          CHECK(run(k_hz[k], k_hzn[k], out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
          const char *v = strstr(out, "HIZ "); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v);
          v = strstr(out, "HZOPS"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v);
          if (k < 4) { HAS("[vkn] pre2 hiz/10s [5.4г]"); HAS("[vkn] pre2 min/10s [5.4г] phase 2"); HAS("[vkn] pre2 hiz conv/10s [Р14]"); }
          if (k == 3) HAS("REMAPPED to the reverse buffer");
      } }
    { const char *v = strstr(out, "PRE2_MIN single"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_rec1_fold, "run_rec1_fold", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *v = strstr(out, "REC1FOLD"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_rec1_fold0, "run_rec1_fold0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_rec1_bda, "run_rec1_bda", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_REC1_BDA=1");   // [5.15c 30.11]
    CHECK(run(run_rec1_vtx, "run_rec1_vtx", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_REC1_VTX=1"); HAS("[vkn] vtx [5.15д]/10s (REC1_VTX=1");   // [5.15д 1.12]
    CHECK(run(run_rec1_vtx2, "run_rec1_vtx2", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_REC1_VTX=2"); HAS("MISMATCHES addresses 0, formats 0");
    CHECK(run(run_rec1_vtx0, "run_rec1_vtx0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_REC1_VTX=0");
    CHECK(run(run_rec1_vtxp, "run_rec1_vtxp", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *v = out; while ((v = strstr(v, "BDA case"))) { printf("%.*s\n", (int)strcspn(v, "\n"), v); v++; } }
    CHECK(run(run_rec1_rearm, "run_rec1_rearm", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_REC1_ASK=1");   // [5.15в 30.11]
    { const char *v = strstr(out, "REARM"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_rec1_rearm0, "run_rec1_rearm0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *v = strstr(out, "REARM"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_runs_fold, "run_runs_fold", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] runs [5.16]/10s (RUNS=1, REC1=1)");   // [5.16 30.11]
    { const char *v = strstr(out, "RUNSFOLD"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_runs_pre2, "run_runs_pre2", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *v = strstr(out, "RUNSFOLD"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    CHECK(run(run_runs_fold2, "run_runs_fold2", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] runs [5.16]/10s (RUNS=2, REC1=1)");
    { const char *v = strstr(out, "RUNSFOLD"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }
    { const char *mb = strstr(out, "MERGEBENCH"); if (mb) { const char *e = strchr(mb, '\n'); printf("%.*s\n", e ? (int)(e - mb) : 200, mb); } }   // [3.6б-2]
    CHECK(run(run_mbench, "run_mbench", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [mrg3 27.11] the bench (MBENCH lines with ETR_TEST_VERBOSE)
    for (const char *m = strstr(out, "MBENCH L="); m; m = strstr(m + 1, "MBENCH L=")) { const char *e = strchr(m, 10); printf("%.*s%c", e ? (int)(e - m) : (int)strlen(m), m, 10); }
    CHECK(run(run_vb1, "run_vb1", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); { const char *v = strstr(out, "VB1 binds"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); } { const char *v = strstr(out, "VB1BENCH"); if (v) printf("%.*s\n", (int)strcspn(v, "\n"), v); }   // [1.4 27.11]
    CHECK(run(run_fit_pure, "run_fit_pure", out, sizeof out) == 0);   // [2.13]
    CHECK(run(run_fit, "run_fit", out, sizeof out) == 0); HAS("pool arrays fitted to the heap 1 in 1 programs (DM_VK_NATIVE_POOLFIT=1)"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_fit0, "run_fit0", out, sizeof out) == 0); HAS(RED "[vkn] draw: graphics program"); HAS("bindless heaps absent / too small (bundle ");
    CHECK(run(run_park, "run_park", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_transient, "run_transient", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[5.5f.6] parked after a temporary read failure ");   // [5.5f.6]
    CHECK(run(run_copyfb, "run_copyfb", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("copied into the ring: index 1"); HAS("(lookup: no pool), game call site main+"); HAS("engine-own pool");
    CHECK(run(run_reuse, "run_reuse", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [С4/1 26.11] crash27
    HAS("DM_VK_NATIVE_RECID=1 (a recording = command buffer + its serial"); HAS("binding tables reset on a reused command buffer (a new recording by its serial, DM_VK_NATIVE_RECID=1) 2");
    CHECK(run(run_reuse0, "run_reuse0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("DM_VK_NATIVE_RECID=0 (a recording = its command buffer only"); HAS(RED "[vkn] comp: context 3: the cache said pipeline bound, but not in this recording");
    CHECK(run(run_oldoff, "run_oldoff", out, sizeof out) == 0); HAS("[vkn] old layers off (2.7): 7 switches forced: DM_GFX_NO_WARM=1 (was unset), DM_GFX_WARM_SHADERS=0 (was 1)");
    CHECK(run(run_oldoff_bisect, "run_oldoff_bisect", out, sizeof out) == 0); HAS("DM_VK_NATIVE_OLD_OFF=0");
    CHECK(run(run_oldoff_mode2, "run_oldoff_mode2", out, sizeof out) == 0); CHECK(!strstr(out, "old layers off"));
    CHECK(run(run_oldoff_mode0, "run_oldoff_mode0", out, sizeof out) == 0); CHECK(!strstr(out, "old layers off"));
    CHECK(run(run_sort, "run_sort", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.6 / 3.8 26.11]
    HAS("[vkn] sort (packages 3.6 / 3.8): DM_VK_NATIVE_SORT=1 = exact draws sorted by pipeline"); HAS("[vkn] sort/10s [3.6 / 3.8] (SORT=1, PREMERGE=1)");
    CHECK(run(run_gsdrop, "run_gsdrop", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.15 26.11]
    HAS("[vkn] tricull [3.15]: DM_VK_NATIVE_TRICULL=1 = the pass-through geometry stage left out"); HAS("are dead - nobody reads them");
    HAS("programs with a geometry stage: dropped 2, kept 0"); HAS("since start without 4 (indirect 0), with 0");
    CHECK(run(run_gskeep, "run_gskeep", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("unknown (another build): the geometry stage stays");
    CHECK(run(run_gsncull, "run_gsncull", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0 NC 2") != NULL);   // [3.15б 27.11]
    CHECK(run(run_gsncull_own, "run_gsncull_own", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0 NC 2 READS 1") != NULL);   // [cull4 28.11]
    HAS("READ: the geometry stage stays unless the compute cull writes them"); HAS("programs with a geometry stage: dropped 2, kept 0");
    CHECK(run(run_gs0, "run_gs0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_TRICULL=0 = every stage in the pipeline (fast32)");
    CHECK(run(run_uboword, "run_uboword", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [fast32]
    HAS("[vkn] draw [fast32]: DM_VK_NATIVE_UBOWORD=1"); HAS("DM_VK_NATIVE_DRAWDUMP: 1 program key(s)");
    { const char *k = strstr(out, "DUMPKEY "); char want[64] = "?"; if (k) snprintf(want, sizeof want, "[vkn] drawdump [fast32] fs %.16s", k + 8); HAS(want); }
    HAS("handle 0x5 FROM AN UPDATE (game memory 0x3) -> id 5 image #12d"); HAS("FS slot 0 "); HAS(" 00000003*00000005");
    HAS("[vkn] ubo words [fast32] (DM_VK_NATIVE_UBOWORD=1): read at record time from the game's memory ");
    CHECK(run(run_uboword0, "run_uboword0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("DM_VK_NATIVE_UBOWORD=0"); CHECK(!strstr(out, "[vkn] drawdump"));
    CHECK(run(run_ssbo_widen, "run_ssbo_widen", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [fast40]
    CHECK(run(run_ssbo_widen0, "run_ssbo_widen0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_ncrow_tail, "run_ncrow_tail", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("nc_row pool-tail 1 miss 0 (DM_VK_NATIVE_NCROW_TAIL=1)");   // [fast41]
    CHECK(run(run_ubo16k, "run_ubo16k", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("buffer limits: uniform align 64 range 16384");   // [ubo 29.11]
    CHECK(run(run_ubo64k, "run_ubo64k", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("buffer limits: uniform align 64 range 65536");
    CHECK(run(run_ncrow_tail0, "run_ncrow_tail0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("nc_row pool-tail 0 miss 1 (DM_VK_NATIVE_NCROW_TAIL=0)");
    CHECK(run(run_ghostfix_draw, "run_ghostfix_draw", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_DEPTH_GENERAL=1"); HAS("DM_VK_NATIVE_COMPARE_BY_USE=1");
    CHECK(run(run_ghostfix_draw0, "run_ghostfix_draw0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_DEPTH_GENERAL=0"); HAS("DM_VK_NATIVE_COMPARE_BY_USE=0");
    (void)count;
    if (g_fails) { printf("etr_vkn_draw_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_draw_test: %d checks passed\n", g_checks);
    return 0;
}
