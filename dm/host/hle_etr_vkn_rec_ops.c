// [ETERNAL route B] Package 2.5 (docs/NATIVE_PLAN_2026-11-25.md 3.4 / 3.9, row 2.5 of the stage 2 table; docs/native/ETR-MAP-3.md 4 - 8):
// compute passes, barriers and the remaining recording entries of our own driver, as NATIVE functions of the NVN entry table
// (hle_etr_vkn.c etr_vkn_native: at DM_VK_NATIVE=1 they take the entry's implementation slot and write Vulkan at once into the open
// command buffer of the game context, etr_vkn_rec_cb of package 2.1). At DM_VK_NATIVE=2 the same entries get VERIFY wrappers instead
// (DM_VK_NATIVE_OPSCHECK=1, a diagnostic: default 0): today's HLE function runs, and the wrapper only resolves what the native one would record
// (programs, bindings, pool addresses, barrier bits) and counts what would fail. DM_VK_NATIVE=0 never gets here.
//
// The entries (owner table k_owner below covers all 58 command-buffer entries + nvnQueueSubmitCommands of hle_etr_vkn_sites.h):
//   Barrier (178 sites)             the NVN bits -> one memory dependency (etr_vkn_nvn_barrier_dep), the open pass ended first (a
//                                   barrier inside a Vulkan render pass needs a subpass self-dependency the pass module does not
//                                   declare); sync2 where the device enabled it, vkCmdPipelineBarrier otherwise (vkn_sync.c)
//   BindProgram (155)               the compute program (stages = COMPUTE) or the graphics one (kept for package 2.3)
//   BindUniformBuffer(s) (156)      the per-context binding table (etr_vkn_ops_state): compute slots for the dispatches, all stages for 2.3
//   BindStorageBuffer (2), BindTexture (1)   the same table (graphics stages: the pre-pass 0x3313f20)
//   DispatchCompute(Indirect) (149) hle_etr_vkn_comp.c: pipeline + set + vkCmdDispatch(Indirect); the pass ended first;
//                                   DM_VK_NATIVE_BARRIER=2 puts a full barrier before each one
//   ClearBuffer (1)                 vkCmdFillBuffer outside a pass;  CopyBufferToBuffer (3): vkCmdCopyBuffer outside a pass
//   ResetCounter / ReportCounter / SetRenderEnable(Conditional) / ReportValue (48)   [2.6 26.11] package 2.6 (hle_etr_vkn_vis.c; the old
//                                   DM_VK_NATIVE_OPS_VIS=1 / DM_VK_NATIVE_QVIS stub of this file moved there and maps onto its switches);
//                                   a dispatch under an engine condition asks it first (etr_vkn_vis_dispatch_begin / _end)
//   WaitEvent (1)                   package 2.1 (END_FRAME's GPU-side wait: its submit is gated on the EventSignal)
//   WaitSync (1, view pass 0x32d6a30: its own FenceSync in the same buffer)   a full barrier
//   SaveZCullData / RestoreZCullData (9)      nothing (no ZCull RAM in Vulkan; counted)
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_sync.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak)
int etr_vkn_tex_bufwrite(VkCommandBuffer cb, int ctx, uint64_t a, uint64_t n, int is_copy, uint32_t value) __attribute__((weak));   // [bufwr 28.11] hle_etr_vkn_tex.c
int etr_vkn_ghost_mem(int ev, int ctx, uint64_t addr, uint64_t n) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
extern int dm_vk_sync2 __attribute__((weak));
void etr_vkn_state_set_program(int ctx_index, const void *nvn_program) __attribute__((weak));   // [2.3] hle_etr_vkn_state.c (the draws' program)   // android/vulkan_present.cpp: synchronization2 enabled on the device (DM_VK_NATIVE=1 only)

// ---- the recorder of package 2.1 until it is in the tree (hle_etr_vkn_rec_ops.h) ----
#ifndef ETR_VKN_REC_IFACE
__attribute__((weak)) etr_vkn_rec *etr_vkn_rec_cur(void *nvn_cmdbuf) { (void)nvn_cmdbuf; return NULL; }
__attribute__((weak)) VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { (void)r; return VK_NULL_HANDLE; }
__attribute__((weak)) void etr_vkn_rec_outside_pass(etr_vkn_rec *r) { (void)r; }
__attribute__((weak)) int etr_vkn_rec_inside_pass(etr_vkn_rec *r) { (void)r; return -1; }
__attribute__((weak)) int etr_vkn_rec_ctx_index(etr_vkn_rec *r) { (void)r; return -1; }
__attribute__((weak)) VkImageLayout vkn_rp_rest(const vkn_img *im) {
    if (im && (im->d.usage & VK_IMAGE_USAGE_STORAGE_BIT)) return VK_IMAGE_LAYOUT_GENERAL;
    return im && vkn_fmt_is_depth(im->d.format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}
__attribute__((weak)) int vkn_rp_use(vkn_img *im) { return im && im->bound ? 0 : -1; }
#endif
// [4.2 27.11] (hle_etr_vkn_pass.c names the end for the census; without it: the plain end)
__attribute__((weak)) void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why) { (void)why; etr_vkn_rec_outside_pass(r); }

// ---------------------------------------------------------------- switches, state
static int g_on, g_mode, g_bar = 1, g_check;
static const uint8_t *g_base;
int etr_vkn_ops_barrier_level(void) { return g_on ? g_bar : 0; }
enum { E_BARRIER, E_PROG, E_UBOS, E_UBO, E_SSBO, E_TEX, E_DISP, E_DISPI, E_CLRBUF, E_COPY, E_RESET, E_REPORT, E_VALUE, E_ENABLE, E_COND, E_WAITEV, E_WAITSYNC,
       E_SAVEZ, E_RESTZ, E_N };
static const char *const k_ename[E_N] = {"Barrier", "BindProgram", "BindUniformBuffers", "BindUniformBuffer", "BindStorageBuffer", "BindTexture", "DispatchCompute",
                                         "DispatchComputeIndirect", "ClearBuffer", "CopyBufferToBuffer", "ResetCounter", "ReportCounter", "ReportValue", "SetRenderEnable",
                                         "SetRenderEnableConditional", "WaitEvent", "WaitSync", "SaveZCullData", "RestoreZCullData"};
#include "../gfx/vkn/vkn_pcnt.h"
// [mrg3 27.11] c_call: every NVN call of every recording thread counts here - per-thread shards (vkn_pcnt.h)
VKN_PCNT(c_call, E_N); static _Atomic uint64_t c_norec[E_N], c_fail[E_N];
static _Atomic uint64_t c_bar_none, c_bar_frag, c_bar_full_disp, c_disp_zero, c_unmapped, c_eof, c_prog_both;
static _Atomic uint64_t c_split, c_copy_nobuf, c_copy_overlap;   // [2.13] copies / fills over several pieces; copies with a side without a buffer; overlapping regions
enum { BH = 32 };
static _Atomic uint32_t g_bh_bits[BH]; static _Atomic uint64_t g_bh_n[BH], c_bh_lost;   // barrier histogram: bits value -> calls
static void bh_note(int bits) {
    const uint32_t k = (uint32_t)bits | 0x80000000u;
    for (uint32_t i = ((uint32_t)bits * 2654435761u) % BH, n = 0; n < BH; n++, i = (i + 1) % BH) {
        uint32_t v = atomic_load_explicit(&g_bh_bits[i], RLX);
        if (!v && atomic_compare_exchange_strong(&g_bh_bits[i], &v, k)) v = k;
        if (v == k) { atomic_fetch_add_explicit(&g_bh_n[i], 1, RLX); return; }
    }
    atomic_fetch_add_explicit(&c_bh_lost, 1, RLX);
}

static etr_vkn_ops_ctx g_ctx[ETR_OPS_CTX];
const etr_vkn_ops_ctx *etr_vkn_ops_state(int ctx) { return ctx >= 0 && ctx < ETR_OPS_CTX ? &g_ctx[ctx] : NULL; }
void etr_vkn_ops_fork(int from, int to, VkCommandBuffer cb, uint64_t rid) {   // [P3]
    if (from < 0 || from >= ETR_OPS_CTX || to < 0 || to >= ETR_OPS_CTX) return;
    const uint64_t gen = (g_ctx[to].gen > g_ctx[from].gen ? g_ctx[to].gen : g_ctx[from].gen) + 1;
    if (from != to) g_ctx[to] = g_ctx[from];
    g_ctx[to].cb = cb; g_ctx[to].rid = rid; g_ctx[to].gen = gen;
    etr_vkn_comp_new_recording(to);
}
void etr_vkn_ops_ubo_set(int ctx, int stage, int first, int n, const etr_vkn_range *r) {
    if (ctx < 0 || ctx >= ETR_OPS_CTX || stage < 0 || stage >= ETR_OPS_STAGES || first < 0 || n < 0 || first + n > ETR_OPS_SLOTS || !r) return;
    etr_vkn_ops_ctx *s = &g_ctx[ctx];
    for (int i = 0; i < n; i++) s->ub[stage][first + i] = r[i];
    s->gen++;
}
// [2.6] package 2.6's condition around a dispatch (hle_etr_vkn_vis.h); weak: host tests without it
int etr_vkn_vis_dispatch_begin(etr_vkn_rec *r) __attribute__((weak));
void etr_vkn_vis_dispatch_end(etr_vkn_rec *r) __attribute__((weak));

// The context of a game command buffer at mode 2 (no recorder): the 13 context objects hold their two NVNcommandBuffers at +0x738 /
// +0x868; their pointers are main+0x788ab20 + 8 * i (ETR-MAP-3 2.1 / 2.4).
enum { CTX_GLOBALS = 0x788ab20, CB_SLOT0 = 0x738, CB_SLOT1 = 0x868 };
static __thread const void *t_vcb; static __thread int t_vci = -1;
static int ctx_of_nvn(const void *cb) {
    if (cb == t_vcb && cb) return t_vci;
    if (!g_base) return -1;
    for (int i = 0; i < ETR_CTX_GAME; i++) {   // [P3] (the game's 13 only)
        const uint64_t p = __atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE);
        if (p && ((uint64_t)(uintptr_t)cb == p + CB_SLOT0 || (uint64_t)(uintptr_t)cb == p + CB_SLOT1)) { t_vcb = cb; t_vci = i; return i; }
    }
    return -1;
}
// mode 1: the recorder, its context and the binding table of the current recording (a new command buffer starts an empty table)
static etr_vkn_rec *rec_of(void *c, int k) {
    VKN_PCNT_ADD(c_call, k, 1);
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r) atomic_fetch_add_explicit(&c_norec[k], 1, RLX);
    return r;
}
static pthread_once_t g_dev_once = PTHREAD_ONCE_INIT;
static int g_dev_done;   // [5.15з 2.12] (Fable review 15) set after dev_init ran: state_of asks pthread_once only until then
static void dev_init(void) {
    const vkn_dev *d = vkn_device();
    PFN_vkCmdPipelineBarrier2KHR b2 = NULL;
    if (d && &dm_vk_sync2 && dm_vk_sync2) {
        b2 = (PFN_vkCmdPipelineBarrier2KHR)vkGetDeviceProcAddr(d->dev, "vkCmdPipelineBarrier2KHR");
        if (!b2) b2 = (PFN_vkCmdPipelineBarrier2KHR)vkGetDeviceProcAddr(d->dev, "vkCmdPipelineBarrier2");
    }
    vkn_sync_init(b2, d && d->feat.geometryShader, d && d->feat.tessellationShader);
    LOG("[vkn] ops: barriers through %s (DM_VK_NATIVE_BARRIER=%d)", b2 ? "vkCmdPipelineBarrier2 (synchronization2 enabled)" : "vkCmdPipelineBarrier (Vulkan 1.0 form)", g_bar);
    __atomic_store_n(&g_dev_done, 1, __ATOMIC_RELEASE);
}
// [С4/1 26.11] the recording's serial (package 2.1; weak: host tests with a stub recorder have none -> 0, the command buffer alone)
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r) __attribute__((weak));
int etr_vkn_rec_serial_keyed(void) __attribute__((weak));
uint64_t etr_vkn_ops_rec_serial(etr_vkn_rec *r) { return etr_vkn_rec_serial ? etr_vkn_rec_serial(r) : 0; }
int etr_vkn_ops_rec_keyed(void) { return etr_vkn_rec_serial_keyed ? etr_vkn_rec_serial_keyed() : 1; }
static _Atomic uint64_t c_rec_reuse;   // [С4/1] a recording on the command buffer of the table's recording (the ring gave it back): reset by the serial
static etr_vkn_ops_ctx *state_of(etr_vkn_rec *r, int *ci, VkCommandBuffer *cbp) {
    if (!__atomic_load_n(&g_dev_done, __ATOMIC_ACQUIRE)) pthread_once(&g_dev_once, dev_init);
    const int i = etr_vkn_rec_ctx_index(r);
    if (i < 0 || i >= ETR_OPS_CTX) return NULL;
    const VkCommandBuffer cb = etr_vkn_rec_cb(r);
    const uint64_t rid = etr_vkn_ops_rec_serial(r);
    etr_vkn_ops_ctx *s = &g_ctx[i];
    const int reused = s->cb == cb && s->rid != rid && etr_vkn_ops_rec_keyed();   // (crash27: the same VkCommandBuffer, a new recording)
    if (s->cb != cb || reused) {
        if (reused) atomic_fetch_add_explicit(&c_rec_reuse, 1, RLX);
        const uint64_t gen = s->gen + 1;
        memset(s, 0, sizeof *s); s->cb = cb; s->gen = gen; s->rid = rid;
        etr_vkn_comp_new_recording(i);
    }
    s->rid = rid;   // (DM_VK_NATIVE_RECID=0: not a key, still the compute guard's truth)
    *ci = i; if (cbp) *cbp = cb;
    return s;
}
int etr_vkn_pool_resolve_any(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) __attribute__((weak));               // [2.13] hle_etr_vkn_pool.c
int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len) __attribute__((weak));
static int resolve(uint64_t addr, uint64_t n, VkBuffer *b, uint64_t *off) {
    if (etr_vkn_pool_resolve_any) return etr_vkn_pool_resolve_any((const void *)(uintptr_t)addr, n ? n : 1, b, off) < 0 ? -1 : 0;   // [2.13] + virtual pools
    vkn_pool *p = vkn_pool_find((const void *)(uintptr_t)addr, n ? n : 1);
    return p && !p->wrapped && !vkn_pool_resolve((const void *)(uintptr_t)addr, n ? n : 1, b, off) ? 0 : -1;
}
// [2.13] [addr, addr+n) piece by piece (a virtual pool's range lies on several physical pools): up to max pieces; 0 = all of it, -1 = a part has no buffer
typedef struct { VkBuffer b; uint64_t off, at, len; } piece;
static int pieces(uint64_t addr, uint64_t n, piece *pc, int max, int *np) {
    *np = 0;
    if (!etr_vkn_pool_piece) { if (resolve(addr, n, &pc[0].b, &pc[0].off)) return -1; pc[0].at = 0; pc[0].len = n; *np = 1; return 0; }
    for (uint64_t at = 0; at < n;) {
        if (*np >= max) return -1;
        piece *q = &pc[*np]; uint64_t len = 0;
        if (etr_vkn_pool_piece((const void *)(uintptr_t)(addr + at), n - at, &q->b, &q->off, &len) < 0 || !len) return -1;
        q->at = at; q->len = len; (*np)++; at += len;
    }
    return 0;
}

// ---------------------------------------------------------------- barriers
// [4.4 29.11] DM_VK_NATIVE_LIGHT1 (hle_etr_vkn_light1.c, weak): the barrier between the light and the fog application held in their pass
int etr_vkn_light1_barrier(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const vkn_dep *d) __attribute__((weak));
void etr_vkn_light1_dep_done(int ctx, etr_vkn_rec *r) __attribute__((weak));
// NVN bits (nvn.h NVNbarrierBits): 1 ORDER_PRIMITIVES, 2 ORDER_FRAGMENTS, 4 ORDER_FRAGMENTS_TILED, 8 ORDER_INDIRECT_DATA, 0x10
// INVALIDATE_TEXTURE, 0x20 INVALIDATE_SHADER, 0x40 INVALIDATE_TEXTURE_DESCRIPTOR, 0x80 INVALIDATE_ZCULL (the last two: never in the
// image, ETR-MAP-3 6). An NVN barrier names what must be ordered / which caches invalidated, never what was written: the source scope
// is every write the scope's stages can make.
//   order primitives / indirect / only invalidations   source: all commands, every write
//   order fragments (without primitives)               source: the fragment stages and attachment writes
//   destination: primitives -> everything; fragments -> the fragment stages + attachment read / write; indirect -> DRAW_INDIRECT
//   indirect reads; texture -> every shader stage, sampled / input-attachment reads; shader -> every shader stage, shader + uniform
//   reads and writes.
// Returns 0 = nothing to record (no bit Vulkan needs; fragment order alone: rasterization order and the pass dependencies keep it),
// 1 = *d. level 3: every barrier full.
int etr_vkn_nvn_barrier_dep(int bits, int level, vkn_dep *d);
int etr_vkn_nvn_barrier_dep(int bits, int level, vkn_dep *d) {
    const int prim = bits & 1, frag = bits & 6, ind = bits & 8, tex = bits & 0x10, sh = bits & 0x20;
    if (!(bits & 0x3f)) return 0;
    if (level == 3) { *d = (vkn_dep){VKN_S2_ALL_COMMANDS, VKN_S2_ALL_COMMANDS, VKN_A2_MEMORY_WRITE, VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE, 0}; return 1; }
    if (frag && !prim && !ind && !tex && !sh) return 0;
    const uint64_t fs = VKN_S2_FRAGMENT_SHADER | VKN_S2_EARLY_TESTS | VKN_S2_LATE_TESTS | VKN_S2_COLOR_OUTPUT, shaders = vkn_sync_shader_stages();
    memset(d, 0, sizeof *d);
    if (prim || ind || !frag) { d->src_stage = VKN_S2_ALL_COMMANDS; d->src_access = VKN_A2_MEMORY_WRITE; }
    else { d->src_stage = fs; d->src_access = VKN_A2_COLOR_WRITE | VKN_A2_DS_WRITE | VKN_A2_SHADER_WRITE; }
    if (prim) { d->dst_stage |= VKN_S2_ALL_COMMANDS; d->dst_access |= VKN_A2_MEMORY_READ | VKN_A2_MEMORY_WRITE; }
    if (frag) { d->dst_stage |= fs; d->dst_access |= VKN_A2_COLOR_READ | VKN_A2_COLOR_WRITE | VKN_A2_DS_READ | VKN_A2_DS_WRITE; }
    if (ind) { d->dst_stage |= VKN_S2_DRAW_INDIRECT; d->dst_access |= VKN_A2_INDIRECT_READ; }
    if (tex) { d->dst_stage |= shaders; d->dst_access |= VKN_A2_SHADER_READ | VKN_A2_INPUT_ATT_READ; }
    if (sh) { d->dst_stage |= shaders; d->dst_access |= VKN_A2_SHADER_READ | VKN_A2_SHADER_WRITE | VKN_A2_UNIFORM_READ; }
    return 1;
}
static void n_barrier(NVNcommandBuffer *c, int bits) {
    etr_vkn_rec *r = rec_of(c, E_BARRIER); if (!r) return;
    int ci; VkCommandBuffer cb; if (!state_of(r, &ci, &cb)) { atomic_fetch_add_explicit(&c_fail[E_BARRIER], 1, RLX); return; }
    bh_note(bits);
    vkn_dep d;
    if (!etr_vkn_nvn_barrier_dep(bits, g_bar, &d)) { atomic_fetch_add_explicit(bits & 6 ? &c_bar_frag : &c_bar_none, 1, RLX); return; }
    if (g_bar == 1 && etr_vkn_light1_barrier && etr_vkn_light1_barrier(ci, r, cb, &d)) return;   // [4.4 29.11] held to the end of the light's pass
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_BARRIER);   // [4.2] (the census names the end)
    vkn_cmd_dep(cb, &d);
    if (etr_vkn_light1_dep_done) etr_vkn_light1_dep_done(ci, r);   // [4.4]
}

// ---------------------------------------------------------------- bindings
static void n_bind_program(NVNcommandBuffer *c, const NVNprogram *p, int stages) {
    etr_vkn_rec *r = rec_of(c, E_PROG); if (!r) return;
    int ci; etr_vkn_ops_ctx *s = state_of(r, &ci, NULL); if (!s) return;
    if (stages & NVN_SHADER_STAGE_COMPUTE_BIT) { s->cs_prog = p; if (stages & ~NVN_SHADER_STAGE_COMPUTE_BIT) atomic_fetch_add_explicit(&c_prog_both, 1, RLX); }
    if (stages & ~NVN_SHADER_STAGE_COMPUTE_BIT) { s->gfx_prog = p; s->gfx_stages = stages; if (etr_vkn_state_set_program) etr_vkn_state_set_program(ci, p); }   // [2.3] W_Draw_A / W_DrawInd2 bind theirs here
    s->gen++;
}
static void n_bind_ubos(NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    etr_vkn_rec *r = rec_of(c, E_UBOS); if (!r) return;
    int ci; etr_vkn_ops_ctx *s = state_of(r, &ci, NULL);
    if (!s || (unsigned)st >= ETR_OPS_STAGES || first < 0 || n < 0 || first + n > ETR_OPS_SLOTS || (n && !rg)) { atomic_fetch_add_explicit(&c_fail[E_UBOS], 1, RLX); return; }
    for (int i = 0; i < n; i++) s->ub[st][first + i] = (etr_vkn_range){rg[i].address, rg[i].size};
    s->gen++;
}
// [dl 28.11] DM_VK_NATIVE_DIRECTDRAW (hle_etr_vkn_wrap.c): n_bind_ubos of a recording the caller already has (no lookup of the buffer)
int etr_vkn_ops_bind_ubos_rec(void *rec, int st, int first, int n, const void *rgv);
int etr_vkn_ops_bind_ubos_rec(void *rec, int st, int first, int n, const void *rgv) {
    etr_vkn_rec *r = rec; const NVNbufferRange *rg = rgv;
    int ci; etr_vkn_ops_ctx *s = r ? state_of(r, &ci, NULL) : NULL;
    if (!s || (unsigned)st >= ETR_OPS_STAGES || first < 0 || n < 0 || first + n > ETR_OPS_SLOTS || (n && !rg)) { atomic_fetch_add_explicit(&c_fail[E_UBOS], 1, RLX); return -1; }
    for (int i = 0; i < n; i++) s->ub[st][first + i] = (etr_vkn_range){rg[i].address, rg[i].size};
    s->gen++;
    return ci;
}
static void n_bind_ubo(NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    etr_vkn_rec *r = rec_of(c, E_UBO); if (!r) return;
    int ci; etr_vkn_ops_ctx *s = state_of(r, &ci, NULL);
    if (!s || (unsigned)st >= ETR_OPS_STAGES || i < 0 || i >= ETR_OPS_SLOTS) { atomic_fetch_add_explicit(&c_fail[E_UBO], 1, RLX); return; }
    s->ub[st][i] = (etr_vkn_range){a, n}; s->gen++;
}
static void n_bind_ssbo(NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    etr_vkn_rec *r = rec_of(c, E_SSBO); if (!r) return;
    int ci; etr_vkn_ops_ctx *s = state_of(r, &ci, NULL);
    if (!s || (unsigned)st >= ETR_OPS_STAGES || i < 0 || i >= ETR_OPS_SLOTS) { atomic_fetch_add_explicit(&c_fail[E_SSBO], 1, RLX); return; }
    s->sb[st][i] = (etr_vkn_range){a, n}; s->gen++;
    if (etr_vkn_ghost_mem && a && n) etr_vkn_ghost_mem(ETR_GW_SSBO_BIND, ci, a, n);   // [fast33]
}
static void n_bind_tex(NVNcommandBuffer *c, NVNshaderStage st, int i, NVNtextureHandle h) {
    etr_vkn_rec *r = rec_of(c, E_TEX); if (!r) return;
    int ci; etr_vkn_ops_ctx *s = state_of(r, &ci, NULL);
    if (!s || (unsigned)st >= ETR_OPS_STAGES || i < 0 || i >= ETR_OPS_TEX) { atomic_fetch_add_explicit(&c_fail[E_TEX], 1, RLX); return; }
    s->tex[st][i] = h; s->gen++;
}

// ---------------------------------------------------------------- dispatches, fills, copies
static void dispatch(NVNcommandBuffer *c, int k, uint32_t x, uint32_t y, uint32_t z, NVNbufferAddress ind) {
    etr_vkn_rec *r = rec_of(c, k); if (!r) return;
    int ci; VkCommandBuffer cb; const etr_vkn_ops_ctx *s = state_of(r, &ci, &cb);
    if (!s) { atomic_fetch_add_explicit(&c_fail[k], 1, RLX); return; }
    VkBuffer ib = VK_NULL_HANDLE; uint64_t ioff = 0;
    if (k == E_DISPI && (resolve(ind, 12, &ib, &ioff) || (ioff & 3))) { atomic_fetch_add_explicit(&c_unmapped, 1, RLX); atomic_fetch_add_explicit(&c_fail[k], 1, RLX); return; }
    if (k == E_DISP && (!x || !y || !z)) { atomic_fetch_add_explicit(&c_disp_zero, 1, RLX); return; }   // (an empty dispatch records nothing on NVN either)
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_DISPATCH);   // [4.2] (the census names the end)
    if (g_bar == 2) { const vkn_dep d = vkn_dep_full(); vkn_cmd_dep(cb, &d); atomic_fetch_add_explicit(&c_bar_full_disp, 1, RLX); }
    if (etr_vkn_vis_dispatch_begin && etr_vkn_vis_dispatch_begin(r)) return;   // [2.6] rendering disabled by the engine (SetRenderEnable(false))
    if (etr_vkn_comp_dispatch(cb, ci, s, etr_vkn_comp_of(s->cs_prog), x, y, z, ib, ioff)) atomic_fetch_add_explicit(&c_fail[k], 1, RLX);
    if (etr_vkn_vis_dispatch_end) etr_vkn_vis_dispatch_end(r);
}
static void n_dispatch(NVNcommandBuffer *c, int x, int y, int z) {
    if (x < 0 || y < 0 || z < 0) { VKN_PCNT_ADD(c_call, E_DISP, 1); atomic_fetch_add_explicit(&c_fail[E_DISP], 1, RLX); return; }
    dispatch(c, E_DISP, (uint32_t)x, (uint32_t)y, (uint32_t)z, 0);
}
static void n_dispatch_ind(NVNcommandBuffer *c, NVNbufferAddress a) { dispatch(c, E_DISPI, 0, 0, 0, a); }
void etr_vkn_shc_gpu_wrote(uint64_t addr, uint64_t n) __attribute__((weak));   // [4.6 27.11] hle_etr_vkn_shcache.c: game memory the GPU writes
void etr_vkn_shc_gpu_wrote_k(uint64_t addr, uint64_t n, int kind) __attribute__((weak));   // [Р10 3.12] + who (2 = a fill, 3 = a copy)
static void shc_wrote(uint64_t a, uint64_t n, int kind) { if (etr_vkn_shc_gpu_wrote_k) etr_vkn_shc_gpu_wrote_k(a, n, kind); else if (etr_vkn_shc_gpu_wrote) etr_vkn_shc_gpu_wrote(a, n); }
static void n_clear_buffer(NVNcommandBuffer *c, NVNbufferAddress a, size_t n, uint32_t v) {
    etr_vkn_rec *r = rec_of(c, E_CLRBUF); if (!r) return;
    int ci; VkCommandBuffer cb; VkBuffer b; uint64_t off;
    if (!state_of(r, &ci, &cb) || !n) return;
    (void)b; (void)off;
    piece pc[16]; int np = 0;   // [2.13] piece by piece (virtual pools)
    if ((n & 3) || pieces(a, n, pc, 16, &np)) { atomic_fetch_add_explicit(&c_fail[E_CLRBUF], 1, RLX); return; }
    for (int k = 0; k < np; k++) if ((pc[k].off & 3) || (pc[k].len & 3)) { atomic_fetch_add_explicit(&c_fail[E_CLRBUF], 1, RLX); return; }
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_COPY);   // [4.2] (the census names the end)
    if (etr_vkn_ghost_mem) etr_vkn_ghost_mem(ETR_GW_CLEARBUF, ci, a, n);   // [fast33]
    for (int k = 0; k < np; k++) vkCmdFillBuffer(cb, pc[k].b, pc[k].off, pc[k].len, v);
    if (etr_vkn_tex_bufwrite) etr_vkn_tex_bufwrite(cb, ci, a, n, 0, v);   // [bufwr 28.11] the texture images over the cleared range (the old path's invalidate_cpu_range)
    shc_wrote(a, n, 2 /* ETR_SHC_W_FILL */);   // [4.6]
    if (np > 1) atomic_fetch_add_explicit(&c_split, 1, RLX);
}
static void n_copy_b2b(NVNcommandBuffer *c, NVNbufferAddress src, NVNbufferAddress dst, size_t n, int flags) {
    (void)flags;
    etr_vkn_rec *r = rec_of(c, E_COPY); if (!r) return;
    int ci; VkCommandBuffer cb;
    if (!state_of(r, &ci, &cb) || !n) return;
    piece ps[16], pd[16]; int ns = 0, nd = 0;   // [2.13] both sides piece by piece (a virtual pool's range lies on several physical pools)
    if (pieces(src, n, ps, 16, &ns) || pieces(dst, n, pd, 16, &nd)) { atomic_fetch_add_explicit(&c_fail[E_COPY], 1, RLX); atomic_fetch_add_explicit(&c_copy_nobuf, 1, RLX); return; }
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_COPY);   // [4.2] (the census names the end)
    shc_wrote(dst, n, 3 /* ETR_SHC_W_COPY */);   // [4.6]
    if (etr_vkn_ghost_mem) etr_vkn_ghost_mem(ETR_GW_COPY, ci, dst, n);   // [fast33]
    if (etr_vkn_tex_bufwrite) etr_vkn_tex_bufwrite(VK_NULL_HANDLE, ci, dst, n, 1, 0);   // [bufwr 28.11] named and counted (a copy is not taken back yet)
    int i = 0, j = 0; uint64_t at = 0, regions = 0;
    while (at < n && i < ns && j < nd) {
        const uint64_t si = at - ps[i].at, di = at - pd[j].at, k1 = ps[i].len - si, k2 = pd[j].len - di, k = k1 < k2 ? k1 : k2;
        if (ps[i].b == pd[j].b && ps[i].off + si < pd[j].off + di + k && pd[j].off + di < ps[i].off + si + k) { atomic_fetch_add_explicit(&c_copy_overlap, 1, RLX); }   // (vkCmdCopyBuffer: no overlap; counted)
        const VkBufferCopy bc = {ps[i].off + si, pd[j].off + di, k};
        vkCmdCopyBuffer(cb, ps[i].b, pd[j].b, 1, &bc); regions++;
        at += k; if (k == k1) i++; if (k == k2) j++;
    }
    if (regions > 1) atomic_fetch_add_explicit(&c_split, 1, RLX);
}

// ---------------------------------------------------------------- syncs
void etr_vkn_ops_end_of_frame(etr_vkn_rec *r) {
    if (!g_on || !r) return;
    const VkCommandBuffer cb = etr_vkn_rec_cb(r); if (!cb) return;
    pthread_once(&g_dev_once, dev_init);
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_CLOSE);   // [4.2] (the census names the end)
    const vkn_dep d = vkn_dep_host(); vkn_cmd_dep(cb, &d);
    atomic_fetch_add_explicit(&c_eof, 1, RLX);
}
static void n_wait_sync(NVNcommandBuffer *c, const NVNsync *s) {
    (void)s;
    etr_vkn_rec *r = rec_of(c, E_WAITSYNC); if (!r) return;
    int ci; VkCommandBuffer cb; if (!state_of(r, &ci, &cb)) return;
    etr_vkn_rec_outside_pass_why(r, VKN_RP_WHY_WAIT);   // [4.2] (the census names the end)
    const vkn_dep d = vkn_dep_full(); vkn_cmd_dep(cb, &d);
}
static void n_save_zcull(NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; VKN_PCNT_ADD(c_call, E_SAVEZ, 1); }
static void n_restore_zcull(NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; VKN_PCNT_ADD(c_call, E_RESTZ, 1); }

// ---------------------------------------------------------------- mode 2: verify wrappers (today's HLE function runs first)
static void *o_[E_N];
static etr_vkn_ops_ctx *vstate(const void *c, int *ci) { const int i = ctx_of_nvn(c); *ci = i; return i >= 0 ? &g_ctx[i] : NULL; }
#define VCALL(k) VKN_PCNT_ADD(c_call, k, 1)
#define VNOCTX(k) atomic_fetch_add_explicit(&c_norec[k], 1, RLX)
static void v_barrier(NVNcommandBuffer *c, int bits) {
    if (o_[E_BARRIER]) ((void (*)(NVNcommandBuffer *, int))o_[E_BARRIER])(c, bits);
    VCALL(E_BARRIER); bh_note(bits);
    vkn_dep d; if (!etr_vkn_nvn_barrier_dep(bits, g_bar, &d)) atomic_fetch_add_explicit(bits & 6 ? &c_bar_frag : &c_bar_none, 1, RLX);
}
static void v_bind_program(NVNcommandBuffer *c, const NVNprogram *p, int stages) {
    if (o_[E_PROG]) ((void (*)(NVNcommandBuffer *, const NVNprogram *, int))o_[E_PROG])(c, p, stages);
    VCALL(E_PROG); int ci; etr_vkn_ops_ctx *s = vstate(c, &ci); if (!s) { VNOCTX(E_PROG); return; }
    if (stages & NVN_SHADER_STAGE_COMPUTE_BIT) s->cs_prog = p;
    if (stages & ~NVN_SHADER_STAGE_COMPUTE_BIT) { s->gfx_prog = p; s->gfx_stages = stages; }
}
static void v_bind_ubos(NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    if (o_[E_UBOS]) ((void (*)(NVNcommandBuffer *, NVNshaderStage, int, int, const NVNbufferRange *))o_[E_UBOS])(c, st, first, n, rg);
    VCALL(E_UBOS); int ci; etr_vkn_ops_ctx *s = vstate(c, &ci); if (!s) { VNOCTX(E_UBOS); return; }
    if ((unsigned)st >= ETR_OPS_STAGES || first < 0 || n < 0 || first + n > ETR_OPS_SLOTS || (n && !rg)) { atomic_fetch_add_explicit(&c_fail[E_UBOS], 1, RLX); return; }
    for (int i = 0; i < n; i++) s->ub[st][first + i] = (etr_vkn_range){rg[i].address, rg[i].size};
}
static void v_bind_ubo(NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    if (o_[E_UBO]) ((void (*)(NVNcommandBuffer *, NVNshaderStage, int, NVNbufferAddress, size_t))o_[E_UBO])(c, st, i, a, n);
    VCALL(E_UBO); int ci; etr_vkn_ops_ctx *s = vstate(c, &ci); if (!s) { VNOCTX(E_UBO); return; }
    if ((unsigned)st < ETR_OPS_STAGES && i >= 0 && i < ETR_OPS_SLOTS) s->ub[st][i] = (etr_vkn_range){a, n};
}
static void v_bind_ssbo(NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    if (o_[E_SSBO]) ((void (*)(NVNcommandBuffer *, NVNshaderStage, int, NVNbufferAddress, size_t))o_[E_SSBO])(c, st, i, a, n);
    VCALL(E_SSBO); int ci; etr_vkn_ops_ctx *s = vstate(c, &ci); if (!s) { VNOCTX(E_SSBO); return; }
    if ((unsigned)st < ETR_OPS_STAGES && i >= 0 && i < ETR_OPS_SLOTS) s->sb[st][i] = (etr_vkn_range){a, n};
}
static void v_dispatch_common(NVNcommandBuffer *c, int k, NVNbufferAddress ind) {
    VCALL(k); int ci; etr_vkn_ops_ctx *s = vstate(c, &ci); if (!s) { VNOCTX(k); return; }
    VkBuffer ib; uint64_t io;
    if (k == E_DISPI && (resolve(ind, 12, &ib, &io) || (io & 3))) { atomic_fetch_add_explicit(&c_unmapped, 1, RLX); atomic_fetch_add_explicit(&c_fail[k], 1, RLX); return; }
    if (etr_vkn_comp_verify(ci, s, etr_vkn_comp_of(s->cs_prog))) atomic_fetch_add_explicit(&c_fail[k], 1, RLX);
}
static void v_dispatch(NVNcommandBuffer *c, int x, int y, int z) {
    if (o_[E_DISP]) ((void (*)(NVNcommandBuffer *, int, int, int))o_[E_DISP])(c, x, y, z);
    v_dispatch_common(c, E_DISP, 0);
}
static void v_dispatch_ind(NVNcommandBuffer *c, NVNbufferAddress a) {
    if (o_[E_DISPI]) ((void (*)(NVNcommandBuffer *, NVNbufferAddress))o_[E_DISPI])(c, a);
    v_dispatch_common(c, E_DISPI, a);
}
static void v_clear_buffer(NVNcommandBuffer *c, NVNbufferAddress a, size_t n, uint32_t v) {
    if (o_[E_CLRBUF]) ((void (*)(NVNcommandBuffer *, NVNbufferAddress, size_t, uint32_t))o_[E_CLRBUF])(c, a, n, v);
    VCALL(E_CLRBUF); VkBuffer b; uint64_t off;
    if (n && ((n & 3) || resolve(a, n, &b, &off) || (off & 3))) atomic_fetch_add_explicit(&c_fail[E_CLRBUF], 1, RLX);
}
static void v_copy_b2b(NVNcommandBuffer *c, NVNbufferAddress src, NVNbufferAddress dst, size_t n, int flags) {
    if (o_[E_COPY]) ((void (*)(NVNcommandBuffer *, NVNbufferAddress, NVNbufferAddress, size_t, int))o_[E_COPY])(c, src, dst, n, flags);
    VCALL(E_COPY); VkBuffer b; uint64_t off;
    if (n && (resolve(src, n, &b, &off) || resolve(dst, n, &b, &off))) atomic_fetch_add_explicit(&c_fail[E_COPY], 1, RLX);
}
// ---------------------------------------------------------------- the entry tables
typedef struct { const char *name; void *fn, *vfn; int k, vis; } opdef;   // vis: unused since 2.6 took the visibility entries
static const opdef k_ops[] = {
    {"nvnCommandBufferBarrier", (void *)n_barrier, (void *)v_barrier, E_BARRIER, 0},
    {"nvnCommandBufferBindProgram", (void *)n_bind_program, (void *)v_bind_program, E_PROG, 0},
    {"nvnCommandBufferBindStorageBuffer", (void *)n_bind_ssbo, (void *)v_bind_ssbo, E_SSBO, 0},
    {"nvnCommandBufferBindTexture", (void *)n_bind_tex, NULL, E_TEX, 0},
    {"nvnCommandBufferBindUniformBuffer", (void *)n_bind_ubo, (void *)v_bind_ubo, E_UBO, 0},
    {"nvnCommandBufferBindUniformBuffers", (void *)n_bind_ubos, (void *)v_bind_ubos, E_UBOS, 0},
    {"nvnCommandBufferClearBuffer", (void *)n_clear_buffer, (void *)v_clear_buffer, E_CLRBUF, 0},
    {"nvnCommandBufferCopyBufferToBuffer", (void *)n_copy_b2b, (void *)v_copy_b2b, E_COPY, 0},
    {"nvnCommandBufferDispatchCompute", (void *)n_dispatch, (void *)v_dispatch, E_DISP, 0},
    {"nvnCommandBufferDispatchComputeIndirect", (void *)n_dispatch_ind, (void *)v_dispatch_ind, E_DISPI, 0},
    {"nvnCommandBufferRestoreZCullData", (void *)n_restore_zcull, NULL, E_RESTZ, 0},
    {"nvnCommandBufferSaveZCullData", (void *)n_save_zcull, NULL, E_SAVEZ, 0},
    {"nvnCommandBufferWaitSync", (void *)n_wait_sync, NULL, E_WAITSYNC, 0},
};
enum { NOPS = sizeof k_ops / sizeof k_ops[0] };
// Who answers each command-buffer entry at DM_VK_NATIVE=1 (work/wave1-brief.md split; plan 3.4).
static const struct { const char *name, *owner, *why; } k_owner[] = {
    {"nvnCommandBufferAddCommandMemory", "2.1", "command memory of the engine's ring: the recorder keeps its own Vulkan buffers"},
    {"nvnCommandBufferAddControlMemory", "2.1", "as AddCommandMemory"},
    {"nvnCommandBufferBarrier", "2.5", NULL},
    {"nvnCommandBufferBeginRecording", "2.1", "W_BeginRec 0x3289658: vkBeginCommandBuffer"},
    {"nvnCommandBufferBindBlendState", "2.3", "native nothing (hle_etr_vkn_draw.c): the pipeline key reads the engine's word (2.2)"},
    {"nvnCommandBufferBindChannelMaskState", "2.3", "native nothing (hle_etr_vkn_draw.c): the pipeline key reads the engine's word (2.2)"},
    {"nvnCommandBufferBindColorState", "2.3", "native nothing (hle_etr_vkn_draw.c): the pipeline key reads the engine's word (2.2)"},
    {"nvnCommandBufferBindDepthStencilState", "2.3", "native nothing (hle_etr_vkn_draw.c): the pipeline key reads the engine's word (2.2)"},
    {"nvnCommandBufferBindPolygonState", "2.3", "native nothing (hle_etr_vkn_draw.c): the pipeline key reads the engine's word (2.2; the 7 proc-table sites are followed by RB_GL_State)"},
    {"nvnCommandBufferBindProgram", "2.5", NULL},
    {"nvnCommandBufferBindStorageBuffer", "2.5", NULL},
    {"nvnCommandBufferBindTexture", "2.5", NULL},
    {"nvnCommandBufferBindUniformBuffer", "2.5", NULL},
    {"nvnCommandBufferBindUniformBuffers", "2.5", NULL},
    {"nvnCommandBufferBindVertexAttribState", "2.3", "native nothing (hle_etr_vkn_draw.c): the vertex layout of the key comes from the engine's cache (2.2)"},
    {"nvnCommandBufferBindVertexBuffers", "2.3", "native (hle_etr_vkn_draw.c): the draw's vertex buffers = pool buffer + offset"},
    {"nvnCommandBufferBindVertexStreamState", "2.3", "native nothing (hle_etr_vkn_draw.c): the vertex layout of the key comes from the engine's cache (2.2)"},
    {"nvnCommandBufferClearBuffer", "2.5", NULL},
    {"nvnCommandBufferClearColor", "2.4", "clears of the current targets: load-op clears / vkCmdClearAttachments"},
    {"nvnCommandBufferClearDepthStencil", "2.4", "as ClearColor"},
    {"nvnCommandBufferCopyBufferToBuffer", "2.5", NULL},
    {"nvnCommandBufferDispatchCompute", "2.5", NULL},
    {"nvnCommandBufferDispatchComputeIndirect", "2.5", NULL},
    {"nvnCommandBufferDrawElements", "2.3", "native (hle_etr_vkn_draw.c): the five draw wrappers' draws, vkCmdDrawIndexed"},
    {"nvnCommandBufferDrawElementsIndirect", "2.3", "native (hle_etr_vkn_draw.c): vkCmdDrawIndexedIndirect"},
    {"nvnCommandBufferEndRecording", "2.1", "W_EndSubmit 0x328cd04: vkEndCommandBuffer, the frame list"},
    {"nvnCommandBufferFenceSync", "2.1", "a sync signalled by this point of the GPU stream = the frame's submit fence (ETR-MAP-3 3.2)"},
    {"nvnCommandBufferInitialize", "2.1", "the 26 context command buffers -> the 13 recorders"},
    {"nvnCommandBufferIsRecording", "2.1", "the recorder's own state"},
    {"nvnCommandBufferReportCounter", "2.6", "hle_etr_vkn_vis.c: occlusion queries (schemes а / в) or nothing (б); CPU-read and view counters real"},
    {"nvnCommandBufferReportValue", "2.6", "hle_etr_vkn_vis.c: {value, GPU time} - vkCmdWriteTimestamp converted to NVN ticks"},
    {"nvnCommandBufferResetCounter", "2.6", "hle_etr_vkn_vis.c: opens the counter bracket"},
    {"nvnCommandBufferRestoreZCullData", "2.5", NULL},
    {"nvnCommandBufferSaveZCullData", "2.5", NULL},
    {"nvnCommandBufferSetDepthBounds", "2.3", "native (hle_etr_vkn_draw.c): nothing, counted (no depth-bounds feature on every GPU)"},
    {"nvnCommandBufferSetDepthRange", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, the viewport's depth range"},
    {"nvnCommandBufferSetLineWidth", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, width 1"},
    {"nvnCommandBufferSetMemoryCallback", "2.1", "command-memory callback: never called by our recorder"},
    {"nvnCommandBufferSetMemoryCallbackData", "2.1", "as SetMemoryCallback"},
    {"nvnCommandBufferSetPolygonOffsetClamp", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, dynamic depth bias"},
    {"nvnCommandBufferSetPrimitiveRestart", "2.3", "native (hle_etr_vkn_draw.c): the pipeline key (restart on a strip)"},
    {"nvnCommandBufferSetRenderEnable", "2.6", "hle_etr_vkn_vis.c: false = draws / dispatches skipped"},
    {"nvnCommandBufferSetRenderEnableConditional", "2.6", "hle_etr_vkn_vis.c: conditional rendering on the report (а), on pred[slot] (в), none (б)"},
    {"nvnCommandBufferSetRenderTargets", "2.4", "the targets of the lazily begun pass"},
    {"nvnCommandBufferSetSamplerPool", "2.1", "W_BeginRec: the heap set is bound once per command buffer"},
    {"nvnCommandBufferSetScissor", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter + the clears' scissor (2.4)"},
    {"nvnCommandBufferSetShaderScratchMemory", "2.1", "W_BeginRec: Vulkan has no scratch memory to give"},
    {"nvnCommandBufferSetStencilMask", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, dynamic stencil write mask"},
    {"nvnCommandBufferSetStencilRef", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, dynamic stencil reference"},
    {"nvnCommandBufferSetStencilValueMask", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, dynamic stencil compare mask"},
    {"nvnCommandBufferSetTexturePool", "2.1", "W_BeginRec: the heap set"},
    {"nvnCommandBufferSetTiledCacheAction", "2.4", "tiled cache: the pass module's tile policy"},
    {"nvnCommandBufferSetTiledCacheTileSize", "2.4", "as SetTiledCacheAction"},
    {"nvnCommandBufferSetViewport", "2.3", "native (hle_etr_vkn_draw.c): 2.2's setter, flipped as the translator does (2.4)"},
    {"nvnCommandBufferUpdateUniformBuffer", "2.3", "native (hle_etr_vkn_draw.c): the 16-byte block per draw, a ring copy in GPU order"},
    {"nvnCommandBufferWaitEvent", "2.1", "the GPU-side wait of END_FRAME 0x3297c34: package 2.1 gates END_FRAME's submit on the EventSignal"},
    {"nvnCommandBufferWaitSync", "2.5", NULL},
    {"nvnQueueSubmitCommands", "2.1", "W_EndSubmit: no submit per buffer, one per frame"},
};
const char *etr_vkn_ops_owner(const char *name, const char **why) {
    for (unsigned i = 0; i < sizeof k_owner / sizeof *k_owner; i++)
        if (!strcmp(k_owner[i].name, name)) { if (why) *why = k_owner[i].why; return k_owner[i].owner; }
    return NULL;
}
void *etr_vkn_ops_native_fn(const char *name) { for (int i = 0; i < NOPS; i++) if (!strcmp(k_ops[i].name, name)) return k_ops[i].fn; return NULL; }
void *etr_vkn_ops_verify_fn(const char *name) { for (int i = 0; i < NOPS; i++) if (!strcmp(k_ops[i].name, name)) return k_ops[i].vfn; return NULL; }

// host tests: counters of an entry (calls / fails / no recorder) and the global ones by name
uint64_t etr_vkn_ops_stat(const char *n);
uint64_t etr_vkn_ops_stat(const char *n) {
    for (int k = 0; k < E_N; k++) {
        const size_t l = strlen(k_ename[k]);
        if (!strncmp(n, k_ename[k], l) && n[l] == '.') return !strcmp(n + l, ".calls") ? VKN_PCNT_GET(c_call, k) : !strcmp(n + l, ".fails") ? atomic_load(&c_fail[k]) : atomic_load(&c_norec[k]);
    }
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {{"bar_none", &c_bar_none}, {"bar_frag", &c_bar_frag}, {"bar_full_disp", &c_bar_full_disp}, {"disp_zero", &c_disp_zero},
        {"unmapped", &c_unmapped}, {"eof", &c_eof}, {"rec_reuse", &c_rec_reuse}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, n)) return atomic_load(t[i].c);
    return 0;
}
// ---------------------------------------------------------------- install / census
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_ops_install(const void *main_base, uint64_t main_size) {
    (void)main_size;
    if (g_on) return;
    g_mode = etr_vkn_mode(); g_base = main_base;
    if (g_mode != VKN_NATIVE && g_mode != VKN_ALONGSIDE) return;
    g_bar = env_int("DM_VK_NATIVE_BARRIER", 1);
    if (g_bar < 1 || g_bar > 3) { LOG(RED "[vkn] DM_VK_NATIVE_BARRIER=%d: not 1 / 2 / 3, using 1 (the game's barriers)", g_bar); g_bar = 1; }
    g_check = env_int("DM_VK_NATIVE_OPSCHECK", 0);
    if (env_int("DM_VK_NATIVE_OPS", 1) == 0) { LOG("[vkn] ops: DM_VK_NATIVE_OPS=0: package 2.5 off (compute, barriers and the other recording entries stay on the old HLE)"); return; }
    if (g_mode == VKN_ALONGSIDE && !g_check) {   // (a diagnostic: off by default, the old path untouched; the GPU-memory self-test still runs)
        g_on = 1;
        LOG("[vkn] ops (package 2.5): alongside, nothing wrapped (DM_VK_NATIVE_OPSCHECK=1 verifies compute / barriers / the other recording entries)");
        return;
    }
    int n = 0, bad = 0;
    for (int i = 0; i < NOPS; i++) {
        if (g_mode == VKN_NATIVE) { bad |= etr_vkn_native(k_ops[i].name, k_ops[i].fn); n++; }
        else if (g_check && k_ops[i].vfn) { bad |= etr_vkn_alongside(k_ops[i].name, k_ops[i].vfn, &o_[k_ops[i].k]); n++; }
    }
    const int comp = etr_vkn_comp_install(g_mode);
    g_on = 1;
    LOG("%s[vkn] ops (package 2.5): %d entries %s; compute programs %s; DM_VK_NATIVE_BARRIER=%d; visibility / timestamp entries: package 2.6",
        bad || comp ? RED : "", n, g_mode == VKN_NATIVE ? "native" : g_check ? "verified alongside (DM_VK_NATIVE_OPSCHECK=1)" : "untouched (DM_VK_NATIVE_OPSCHECK=0)",
        comp ? "NOT installed" : "on", g_bar);
}
void etr_vkn_ops_census(void) {
    if (!g_on) return;
    static int selftested;
    if (!selftested && vkn_device() && env_int("DM_VK_NATIVE_CS_SELFTEST", 1)) { selftested = 1; pthread_once(&g_dev_once, dev_init); etr_vkn_comp_selftest(); }
    static uint64_t last;
    uint64_t sum = 0; for (int k = 0; k < E_N; k++) sum += VKN_PCNT_GET(c_call, k);
    if (sum != last) {
        last = sum;
        char b[1500]; int o = 0; uint64_t fails = 0;
        for (int k = 0; k < E_N && o < (int)sizeof b - 120; k++) {
            const uint64_t c = VKN_PCNT_GET(c_call, k); if (!c) continue;
            const uint64_t f = atomic_load(&c_fail[k]), nr = atomic_load(&c_norec[k]); fails += f;
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", k_ename[k], (unsigned long long)c);
            if (f || nr) o += snprintf(b + o, sizeof b - (size_t)o, " (%s %llu, no %s %llu)", g_mode == VKN_NATIVE ? "dropped" : "would fail", (unsigned long long)f,
                                       g_mode == VKN_NATIVE ? "recorder" : "context", (unsigned long long)nr);
        }
        LOG("%s[vkn] ops calls since start: %s", fails ? RED : "", o ? b : "none");
        o = 0;
        for (int i = 0; i < BH && o < (int)sizeof b - 40; i++) { const uint32_t v = atomic_load(&g_bh_bits[i]); if (v) o += snprintf(b + o, sizeof b - (size_t)o, "%s%#x %llu", o ? ", " : "", v & 0x7fffffffu, (unsigned long long)atomic_load(&g_bh_n[i])); }
        vkn_sync_stats s; vkn_sync_stats_get(&s);
        LOG("[vkn] ops barriers by NVN bits: %s%s; recorded %llu (sync2 %llu, 1.0 form %llu), nothing to record %llu, fragment order only %llu, full before a dispatch %llu; "
            "empty dispatches %llu; unmapped addresses %llu; end-of-frame host barriers %llu; program bound for compute and graphics at once %llu; "
            "[С4/1] binding tables reset on a reused command buffer (a new recording by its serial, DM_VK_NATIVE_RECID=%d) %llu",
            o ? b : "none", atomic_load(&c_bh_lost) ? " (more values not kept)" : "", (unsigned long long)s.deps, (unsigned long long)s.deps2, (unsigned long long)s.deps1,
            (unsigned long long)atomic_load(&c_bar_none), (unsigned long long)atomic_load(&c_bar_frag), (unsigned long long)atomic_load(&c_bar_full_disp), (unsigned long long)atomic_load(&c_disp_zero),
            (unsigned long long)atomic_load(&c_unmapped), (unsigned long long)atomic_load(&c_eof), (unsigned long long)atomic_load(&c_prog_both), etr_vkn_ops_rec_keyed(),
            (unsigned long long)atomic_load(&c_rec_reuse));
        LOG("[vkn] ops copies [2.13]: CopyBufferToBuffer / ClearBuffer over several pieces (virtual pools) %llu; copies dropped for a side without a buffer %llu (see the pools [2.13] line); "
            "overlapping regions %llu", (unsigned long long)atomic_load(&c_split), (unsigned long long)atomic_load(&c_copy_nobuf), (unsigned long long)atomic_load(&c_copy_overlap));
    }
    etr_vkn_comp_census();
}
#endif
