// [ETERNAL route B] Package 2.2: state and pipelines (hle_etr_vkn_state.c; core: dm/gfx/vkn/vkn_pso.h). The game side: the six engine
// wrappers of the state (RB_GL_State, W_SetRT, W_PolyOfs, W_Viewport, W_Viewport2, W_VtxLayout), the pipeline of a draw from the
// engine's cache, the dynamic state of a context, DM_VK_NATIVE_PIPECHECK.
#ifndef DM_HLE_ETR_VKN_STATE_H
#define DM_HLE_ETR_VKN_STATE_H
#include <stdint.h>
#include <vulkan/vulkan.h>

// hle_etr_vkn.c etr_vkn_after_load (modes 2 and 1), after the command-buffer router (hle_etr_vkn_cmd.c) and the resources:
// DM_VK_NATIVE_PIPECHECK / DM_VK_NATIVE_STATE, the hooks (each site checked word for word first), the old path's comparer.
void etr_vkn_state_install(uint8_t *main_base, uint64_t main_size, uint64_t text_end);
void etr_vkn_state_census(void);   // every 10 s (the census thread)
int etr_vkn_state_pipecheck(void); // DM_VK_NATIVE_PIPECHECK as decided at install (0 off, 1 counters, 2 counters + compare)

// ---- the command-buffer router's notes (hle_etr_vkn_cmd.c; mode 2 with PIPECHECK != 0). Called on the guest stack: light; a draw
// moves onto the host stack itself. ctx = the context index 0..12, cb = the NVNcommandBuffer, a1 = the call's second argument. ----
extern int etr_vkn_state_watch;
enum { ETR_ST_NOTE_DRAW = 0, ETR_ST_NOTE_PROG = 1, ETR_ST_NOTE_BEGIN = 2 };
void etr_vkn_state_note(int what, uint32_t ctx, uint64_t cb, uint64_t a1);

// ---- DM_VK_NATIVE=1: what the draws (package 2.3), the other recording entries (2.5) and the passes (2.4) call ----
typedef struct etr_vkn_state_bind {
    VkPipelineLayout layout;       // the draw's pipeline layout (2.3)
    VkRenderPass pass;             // the open pass (2.4); subpass 0 unless given
    uint32_t subpass;
    uint16_t pass_compat;          // its compatibility id (0 = the targets' formats are the identity)
    uint8_t restart;               // primitive restart on for this draw (SetPrimitiveRestart on and a strip)
    uint8_t variant;               // [хвосты 26.11] vkn_pso_key.variant: 1 = the "в" flag writer pipeline (mod / layout are the variant's)
    // [2.3 26.11] the draw's own modules (VS, TCS, TES, GS, FS: rewritten for its set layout, hle_etr_vkn_draw.c) and the vertex inputs
    // they read; NULL = the raw modules of hle_etr_vkn_create.c. prog_id (non-zero) names the program in the key instead of the
    // NVNprogram address (a program object set again / an address reused by a new program is another pipeline).
    const VkShaderModule *mod; uint16_t vs_inputs; uint64_t prog_id;
    uint8_t dry;                   // [3.8 26.11] 1 = only find / build the pipeline: no bind, no dynamic-state flush (the sort records it later)
    uint8_t ceil;                  // [5.1 29.11] vkn_pso_key.ceil (DM_VK_NATIVE_CEIL, hle_etr_vkn_ceil.h; mod[4] is then the stub when VKN_PSO_CEIL_FS); 0 = as before
} etr_vkn_state_bind;
// The pipeline of the next draw of context ctx (engine context pointer, its index) with NVN primitive prim: the key from the engine's
// cache (a per-context copy of the last inputs: an unchanged draw costs one compare), the shared table, a build on a miss (modules of
// the bound program, hle_etr_vkn_create.c); bound into cb when it differs from the last one bound there; the dynamic state flushed.
// VK_NULL_HANDLE = no pipeline (modules not made yet / build failed): the caller skips the draw (counted here).
VkPipeline etr_vkn_state_draw(const void *ctx, int ctx_index, VkCommandBuffer cb, int prim, const etr_vkn_state_bind *b);
void etr_vkn_state_set_program(int ctx_index, const void *nvn_program);   // nvnCommandBufferBindProgram (graphics stages)
void etr_vkn_state_new_recording(int ctx_index);   // [С4/1 26.11] a new recording on the same VkCommandBuffer: bound pipeline / dynamic state gone
// Dynamic state of a context (NVN values; emitted at the next draw, all of it again in a new command buffer).
void etr_vkn_state_fork(int from, int to);   // [P3] a chunk recorder starts with from's state; to binds again (from == to: a new buffer)
void etr_vkn_state_viewport(int ctx_index, float x, float y, float w, float h);
void etr_vkn_state_scissor(int ctx_index, int x, int y, int w, int h);
void etr_vkn_state_depth_range(int ctx_index, float n, float f);
void etr_vkn_state_stencil(int ctx_index, int which, int face, uint32_t v);   // which: 0 compare (value) mask, 1 write mask, 2 reference
void etr_vkn_state_depth_bias(int ctx_index, float factor, float units, float clamp);
void etr_vkn_state_line_width(int ctx_index, float w);
void etr_vkn_state_flush(int ctx_index, VkCommandBuffer cb);
// [3.8 26.11] The sort (hle_etr_vkn_sort.c, its replay in hle_etr_vkn_draw.c): the dynamic state a flush would leave in the command buffer
// now (all of it, as Vulkan values); its recording (prev NULL = everything, else only what differs); binding a pipeline through the context's
// bound-pipeline cache (1 = bound); the replay's first packet against what cb holds, and what the replay leaves for the next flush.
typedef struct etr_vkn_dynv { VkViewport vp; VkRect2D sc; uint32_t cmp[2], wr[2], ref[2]; float bias[3], lw; } etr_vkn_dynv;   // bias: constant, clamp, slope
void etr_vkn_state_dyn_values(int ctx_index, etr_vkn_dynv *out);
void etr_vkn_state_dyn_emit(VkCommandBuffer cb, const etr_vkn_dynv *v, const etr_vkn_dynv *prev);
int etr_vkn_state_bind_pipe(int ctx_index, VkCommandBuffer cb, VkPipeline p);
int etr_vkn_state_would_record(int ctx_index, VkCommandBuffer cb, VkPipeline p);   // [5.16 30.11] 1 = bind_pipe(p) or the flush would record now
// the first packet of a replay: records only what cb does not hold already (the context's current values that are not dirty); after
// the replay: what it left in cb (the next flush records only the groups that differ from the context's values)
void etr_vkn_state_dyn_first(int ctx_index, VkCommandBuffer cb, const etr_vkn_dynv *v);
void etr_vkn_state_dyn_left(int ctx_index, VkCommandBuffer cb, const etr_vkn_dynv *left);
// [2.3 26.11] what the draws read: the context's graphics program (the last of BindProgram / W_VtxLayout; NULL = none) and its current
// viewport / scissor (NVN values); the return value has bit 0 set once a viewport, bit 1 once a scissor was set in the context.
const void *etr_vkn_state_program(int ctx_index);
int etr_vkn_state_dyn_get(int ctx_index, float vp[4], int32_t sc[4]);
// The current targets of a context as the engine's cache holds them (W_SetRT wrote it): for the pass layer. 0 = ok.
typedef struct etr_vkn_state_rt {
    int n; const void *color[8], *cview[8], *depth, *dview;   // NVNtexture / NVNtextureView (guest objects)
    int width, height, level, layer; const void *desc;        // ctx+0x2d8 / 0x2dc, the engine's target description (ctx+0x988)
} etr_vkn_state_rt;
int etr_vkn_state_targets(const void *ctx, etr_vkn_state_rt *out);

// ---- host-test doors ----
enum { ETR_STH_GLSTATE, ETR_STH_SETRT, ETR_STH_POLYOFS, ETR_STH_VIEWPORT, ETR_STH_VIEWPORT2, ETR_STH_VTXLAYOUT, ETR_STH_N };
void *etr_vkn_state_hook(int k);                   // the hook of wrapper k (what the patched site reaches through its stub)
void etr_vkn_state_set_original(int k, void *fn);  // the original (the trampoline on aarch64)
enum { ETR_STF_VIEW_SIZE, ETR_STF_VIEW_PARMS, ETR_STF_VIEW_UBO, ETR_STF_DRAW_A, ETR_STF_FATAL, ETR_STF_N };
void etr_vkn_state_set_engine_fn(int k, void *fn); // engine functions the C wrappers call (not aarch64: the test's)
// The C wrappers on a cache buffer (shadow: no engine call, CPU NVN objects on the buffer, `self` = the real context address for the
// pointers the cache stores). Return value of SetRT: 0, 1 = early exit, -1 = sparse targets (the engine stops there).
void etr_vkn_state_c_glstate(uint8_t *c, uint64_t word, uint64_t diff);
void etr_vkn_state_c_polyofs(uint8_t *c, uint32_t solid, float factor, float units);
int etr_vkn_state_c_setrt(uint8_t *c, uint64_t self, const uint8_t *rt, int level, int layer);
void etr_vkn_state_c_viewport(uint8_t *c, int x, int y, int w, int h, int band);
void etr_vkn_state_c_viewport2(uint8_t *c, int w, int h);
void etr_vkn_state_c_vtxlayout(uint8_t *c, const uint8_t *P, const uint8_t *prog, uint64_t word);
// The cache compare of PIPECHECK=2: bytes of [0x110, 0x6c0) and [0x980, 0x998) where a and b differ, NVN state objects (0x158..0x17c)
// left out; the first differing offset in *first. viewport = only 0x2b8..0x2d7.
int etr_vkn_state_cache_diff(const uint8_t *a, const uint8_t *b, int viewport, uint32_t *first);
typedef struct etr_vkn_state_stats {
    uint64_t hooks[ETR_STH_N], shadow_cmp[ETR_STH_N], shadow_bad[ETR_STH_N];
    uint64_t draws, binds, passes, raw_changes, keys, prog_other;
    uint64_t pc_compared, pc_untagged, pc_lost, pc_bad, pc_field[16], old_binds, old_only[4];
} etr_vkn_state_stats;
void etr_vkn_state_stats_get(etr_vkn_state_stats *s);
void etr_vkn_state_test_native(int on);   // the C twins and the native draw path without DM_VK_NATIVE=1 (refused at boot until stage 2)
uint64_t etr_vkn_state_ctx_no_pipe(int ctx_index);
// [3.6 26.11] the pipeline key of the context's last etr_vkn_state_draw (the pre-pass census / the sort read the depth state from its word)
struct vkn_pso_key;
const struct vkn_pso_key *etr_vkn_state_key(int ctx_index);
void etr_vkn_state_test_dyn(void *ref, void *cmp, void *wr, void *bias, void *lw);   // the dynamic-state entries (vkGetDeviceProcAddr on a device)
#endif
