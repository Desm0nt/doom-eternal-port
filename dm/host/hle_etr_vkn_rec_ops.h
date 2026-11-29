// [ETERNAL route B] Package 2.5 (docs/NATIVE_PLAN_2026-11-25.md 3.4, 3.9, stage 2 table row 2.5): compute passes, barriers and the
// remaining recording entries of our own driver. hle_etr_vkn_rec_ops.c = the native NVN entries and the barrier mapping;
// hle_etr_vkn_comp.c = compute programs (bundle -> pipeline) and the per-dispatch bindings. Everything here writes Vulkan at once into
// the open command buffer of the game context (the recorder of package 2.1, hle_etr_vkn_rec.h).
#ifndef DM_HLE_ETR_VKN_REC_OPS_H
#define DM_HLE_ETR_VKN_REC_OPS_H
#include <stdint.h>
#include <vulkan/vulkan.h>

// ---- the recorder interface (owner: package 2.1, dm/host/hle_etr_vkn_rec.h; fixed in work/wave1-brief.md). Until that header exists in
// the tree the five functions are declared here and hle_etr_vkn_rec_ops.c gives WEAK definitions (no recorder: NULL / nothing), so the
// tree builds and package 2.1's strong definitions replace them at the merge. ----
#if defined(__has_include)
#if __has_include("hle_etr_vkn_rec.h")
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_ctx.h"   // [P3]
#define ETR_VKN_REC_IFACE 1
#endif
#endif
#ifndef ETR_VKN_REC_IFACE
typedef struct etr_vkn_rec etr_vkn_rec;
etr_vkn_rec *etr_vkn_rec_cur(void *nvn_cmdbuf);
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r);
void etr_vkn_rec_outside_pass(etr_vkn_rec *r);
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why);   // [4.2] the same, naming the outside call (VKN_RP_WHY_*: the census)
int etr_vkn_rec_inside_pass(etr_vkn_rec *r);   // [2.4] 0 = the pass is open, -1 = drop
int etr_vkn_rec_ctx_index(etr_vkn_rec *r);
// [2.4] the resting layouts of package 2.4 (vkn_rpass.h; weak fallbacks in hle_etr_vkn_rec_ops.c with the same rule until it is merged):
// every image rests in one layout (GENERAL storage, DEPTH_STENCIL_READ_ONLY sampled depth, SHADER_READ_ONLY sampled colour) and enters
// it once in the frame prologue (vkn_rp_use, before its first sampled read / shader write outside a pass)
#include "../gfx/vkn/vkn_heap.h"
VkImageLayout vkn_rp_rest(const vkn_img *im);
int vkn_rp_use(vkn_img *im);
#endif

enum { ETR_OPS_CTX = ETR_CTX_REC, ETR_OPS_STAGES = 6,   // [P3] the 13 + the chunk recorders (hle_etr_vkn_ctx.h)
       ETR_OPS_SLOTS = 16, ETR_OPS_TEX = 32 };

// DM_VK_NATIVE_BARRIER as decided at install: 1 the game's barriers (default), 2 + a full barrier before every compute dispatch,
// 3 every game barrier full (bisect). 0 before the install / at DM_VK_NATIVE=0.
int etr_vkn_ops_barrier_level(void);

// hle_etr_vkn.c etr_vkn_after_load, DM_VK_NATIVE 1 and 2, before the game resolves NVN names: the switches, the native entries
// (mode 1) or the verify wrappers (mode 2), the compute programs (both modes). Mode 0 never calls it.
void etr_vkn_ops_install(const void *main_base, uint64_t main_size);
void etr_vkn_ops_census(void);   // the 10 s census thread

// ---- what the other packages call ----
// [2.1] At the end of a frame, in the LAST command buffer of the submit, before its vkEndCommandBuffer (outside a pass): every GPU write
// of the frame -> host reads (plan 3.9: what the CPU reads after the fence - query results, GPU particle counters, readback pools -
// needs a memory dependency into the HOST domain; the fence alone does not make device writes host-visible).
void etr_vkn_ops_end_of_frame(etr_vkn_rec *r);

// [2.3] The binding table the game's proc-table NVN calls keep per context (the 13 engine contexts; each context's bindings belong to
// its current recording and reset with it). The engine's UBO-table wrapper W_UBOtab 0x328bd4c also binds COMPUTE slots 1..8: when
// package 2.3 hooks that wrapper it must hand the compute slots over with etr_vkn_ops_ubo_set (stage 5), or compute loses them.
typedef struct { uint64_t addr, size; } etr_vkn_range;
typedef struct etr_vkn_ops_ctx {
    etr_vkn_range ub[ETR_OPS_STAGES][ETR_OPS_SLOTS], sb[ETR_OPS_STAGES][ETR_OPS_SLOTS];
    uint64_t tex[ETR_OPS_STAGES][ETR_OPS_TEX];   // BindTexture handles (texture id | sampler id << 20)
    const void *gfx_prog; int gfx_stages;        // the last graphics BindProgram (stages != COMPUTE) of the proc-table sites
    const void *cs_prog;                         // the last compute program
    VkCommandBuffer cb;                          // the recording the bindings belong to
    uint64_t gen;                                // bumped on every binding change (2.3's caches)
    uint64_t rid;                                // [С4/1 26.11] its serial (etr_vkn_ops_rec_serial; 0 = unknown): cb + rid = the recording
} etr_vkn_ops_ctx;
// [С4/1 26.11] crash27: the recording's serial of package 2.1 (hle_etr_vkn_rec.h etr_vkn_rec_serial; 0 without it) and whether the
// per-recording caches key on it (DM_VK_NATIVE_RECID, default 1). Caches of what is bound in a recording (this package's g_ctx / comp
// state, 2.3's draw state, 2.2's bound pipeline) are "the same recording" only when both the VkCommandBuffer and this serial match.
uint64_t etr_vkn_ops_rec_serial(etr_vkn_rec *r);
int etr_vkn_ops_rec_keyed(void);
const etr_vkn_ops_ctx *etr_vkn_ops_state(int ctx);
// [P3] recorder `to` goes on with `from`'s bindings in buffer cb, recording serial rid (from == to: the same recording in a new buffer
// after a split; else a chunk recorder starting where `from` stands); 2.3's caches see a new generation, compute state is new.
void etr_vkn_ops_fork(int from, int to, VkCommandBuffer cb, uint64_t rid);
void etr_vkn_ops_ubo_set(int ctx, int stage, int first, int n, const etr_vkn_range *r);
// [2.3 / 2.2] The support block of the translated shaders (1392 bytes: 1 / viewport size, viewport size, 73 render scales of 1.0)
// follows the current viewport for graphics; compute bundles take it at this size (default 1280 x 720).
void etr_vkn_ops_support_size(float w, float h);

// [2.6 26.11] Visibility (ResetCounter / ReportCounter / ReportValue / SetRenderEnable(Conditional)) is package 2.6's: hle_etr_vkn_vis.h.
// The scheme-"б" stub that lived here (DM_VK_NATIVE_OPS_VIS=1, DM_VK_NATIVE_QVIS) moved there; the switch names still work.

// ---- the entry table of this package (host tests; the census) ----
// owner of each of the 58 command-buffer entries (+ nvnQueueSubmitCommands) of hle_etr_vkn_sites.h: "2.5" = a native function here;
// otherwise the package that answers it and why. NULL = not in the table (the host test fails on such an entry).
const char *etr_vkn_ops_owner(const char *name, const char **why);
void *etr_vkn_ops_native_fn(const char *name);   // this package's native function of an entry (NULL = none)
void *etr_vkn_ops_verify_fn(const char *name);   // its mode-2 verify wrapper

// ---- compute programs (hle_etr_vkn_comp.c) ----
struct etr_comp;
int etr_vkn_comp_install(int mode);                           // 0 = ok
const struct etr_comp *etr_vkn_comp_of(const void *nvn_prog);  // the compute bundle of a program (NULL = none / not compute)
// Records the compute dispatch on cb (outside a pass: the caller made sure): pipeline, sets, the shadow copies of unaligned SSBOs,
// vkCmdDispatch / vkCmdDispatchIndirect (ibuf != 0). 0 = recorded; else a reason (ETR_CD_*), nothing recorded.
enum { ETR_CD_OK, ETR_CD_NOPROG, ETR_CD_PENDING, ETR_CD_FAILED, ETR_CD_UBO, ETR_CD_SSBO, ETR_CD_SET, ETR_CD_N };
int etr_vkn_comp_dispatch(VkCommandBuffer cb, int ctx, const etr_vkn_ops_ctx *st, const struct etr_comp *c, uint32_t x, uint32_t y, uint32_t z,
                          VkBuffer ibuf, uint64_t ioff);
// Mode 2: resolves every binding as the dispatch would (no Vulkan recorded) and counts what fails. Same reasons.
int etr_vkn_comp_verify(int ctx, const etr_vkn_ops_ctx *st, const struct etr_comp *c);
void etr_vkn_comp_new_recording(int ctx);                     // the context's command buffer changed: its bound pipeline / sets are gone
void etr_vkn_comp_census(void);
void etr_vkn_comp_drain(void);                                 // host tests: wait until the build queue is empty
// [3.9] The boot self-test of GPU-written pool memory: a compute shader writes a pattern into a pool buffer of every pool use, a host
// barrier, the CPU reads it (two rounds). 0 = every use passed (or nothing to test); else the number of uses that failed (red lines).
int etr_vkn_comp_selftest(void);

// the SPIR-V rewrites a compute module of the packs needs before it is ours (hle_etr_vkn_spv.cpp; weak: absent = none). 0 = unchanged,
// n > 0 = *out (malloc'ed) holds the n rewritten words.
size_t etr_vkn_spv_compute(const uint32_t *w, size_t n, uint32_t subgroup_size, uint32_t **out) __attribute__((weak));
// [pic29 26.11] the old path's whole compute chain (lone-lane / warp32 opt-ins / tidy-ups; DM_VK_NATIVE_CSREWRITE, default 1); applied = bits
// 1 lone-lane, 2 warp32, 4 warp32 by DM_GFX_LIGHTING_WARP32 / DM_GFX_WARP32_KEYS, 16 NaN, 32 ldc fold, 64 forwarded temps, 128 ldc canon, 256 f2i
size_t etr_vkn_spv_compute_key(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t *applied, uint32_t **out) __attribute__((weak));
int etr_vkn_spv_cs_mode(void) __attribute__((weak));
// [1.5 accessors] the texture-pool and sampler-pool registrations (hle_etr_vkn_tex.c / _create.c; weak: absent = placeholders)
struct vkn_img;
int etr_vkn_tex_id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, struct vkn_img **img) __attribute__((weak));
VkSampler etr_vkn_samp_id(uint32_t id) __attribute__((weak));
VkSampler etr_vkn_samp_id_use(uint32_t id, int dref) __attribute__((weak));
VkSampler etr_vkn_samp_id_peek(uint32_t id, int dref) __attribute__((weak));
void *etr_vkn_tex_heap_any(void) __attribute__((weak));    // vkn_heap * of the texture pool (the bindless arrays, sources 12 / 14)
void *etr_vkn_samp_heap_any(void) __attribute__((weak));   // vkn_heap * of the sampler pool (source 13)
#endif
