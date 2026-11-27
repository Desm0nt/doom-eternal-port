// [ETERNAL route B] vkn_vis: occlusion queries, timestamps, conditional rendering and the pre-pass flag of our own driver
// (docs/NATIVE_PLAN_2026-11-25.md 4.5 - 4.7, package 2.6). Shared core: no game addresses, no NVN; dm/host/hle_etr_vkn_vis.c holds the
// engine's meaning (which report is a surface, which address the CPU reads, the modes) and passes buffers / offsets in here.
//
// One vkn_vis_rec per recorder (engine context); used only by the thread that records that context (the owner rule of vkn_mt). The
// rules it keeps (each one is a Vulkan rule or a tiler rule, checked by the mock's validator in the host test):
//   - query pools belong to (context, ring slot): a chunk of VKN_VIS_OCC_CHUNK occlusion queries at a time, reset at the recording's
//     begin (outside any pass; the GPU finished the slot's last recording then). A recording that needs more than its slot has gets
//     "no room" (the caller writes a safe value) and the slot grows by one chunk at its next begin;
//   - occlusion queries begin and end INSIDE a render pass only (the port's rule for tilers: a query across a pass boundary is invalid,
//     and Adreno wants them between a flush and a target change - KB field notes). The pass layer calls vkn_vis_pass_end before every
//     vkCmdEndRenderPass: an open query or conditional block ends there;
//   - results go to memory only outside a pass, in vkn_vis_flush: vkCmdCopyQueryPoolResults (64-bit, WAIT: the queries of this command
//     buffer are complete by then), vkCmdFillBuffer for written-by-us values, the timestamp conversion and the "в" fold as compute
//     passes; one leading barrier (every earlier read / write -> the transfers and the compute) and one trailing barrier (-> every later
//     command AND the host: what the CPU reads after the fence needs a host-domain dependency, plan 3.9);
//   - conditional rendering (VK_EXT_conditional_rendering, only when the device enabled it) begins and ends in the same pass / outside
//     state; the predicate buffer is never written while a block reads it (the flush happens outside blocks).
#ifndef DM_VKN_VIS_H
#define DM_VKN_VIS_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_VIS_OCC_CHUNK = 1024, VKN_VIS_OCC_CHUNKS = 16, VKN_VIS_TS_MAX = 64, VKN_VIS_PEND_MAX = 16384, VKN_VIS_LIST_MAX = 8192, VKN_VIS_SLOTS = 16384, VKN_VIS_RING = 32768 };

// ---- device facts and the configuration (vkn_vis_init, once, with a device) ----
typedef struct vkn_vis_caps {
    int cond;                 // VK_EXT_conditional_rendering enabled on the device (entry points found)
    int precise;              // occlusionQueryPrecise (exact sample counts; else "non-zero" only)
    uint32_t ts_bits;         // timestampValidBits of the queue family (0 = no timestamps)
    float ts_period;          // ns per device tick
    int frag_stores;          // fragmentStoresAndAtomics (the "в" writer fragment shader)
    uint32_t ssbo_align, ubo_align;   // minStorageBufferOffsetAlignment / minUniformBufferOffsetAlignment
    int frag_ballot;          // [3.5 26.11] Vulkan 1.1 subgroup ballot in the fragment stage (writer kind VKN_VIS_W_ONE)
} vkn_vis_caps;
// Reads the device (host tests: a mock device). 0 = ok. cond_begin / cond_end: the entry points (NULL = vkGetDeviceProcAddr).
int vkn_vis_init(int want_cond);
const vkn_vis_caps *vkn_vis_caps_get(void);   // NULL before init
// NVN ticks per device tick x 65536 (ns x 0.6144: the old path's 384 / 625, xbg_game.cpp write_report) - what the conversion pass uses.
uint32_t vkn_vis_ts_k(float period_ns);
// The conversion in C (the shader's arithmetic, for the host test): raw device ticks -> NVN ticks.
uint64_t vkn_vis_ts_convert(uint64_t raw, uint32_t k, uint32_t valid_bits);

typedef struct vkn_vis_rec vkn_vis_rec;
vkn_vis_rec *vkn_vis_rec_new(uint32_t ctx);
// A recording of the context began in cb on ring slot `slot` (outside a pass): the slot's query pools are reset (grown first if the
// last recording on it ran out).
void vkn_vis_rec_begin(vkn_vis_rec *v, VkCommandBuffer cb, uint32_t slot);
// Before vkEndCommandBuffer (outside a pass): ends what is open, flushes. The recording is over.
void vkn_vis_rec_end(vkn_vis_rec *v);
// The pass layer, right before vkCmdEndRenderPass of this context: an open query and a conditional block begun in the pass end.
void vkn_vis_pass_end(vkn_vis_rec *v);
VkCommandBuffer vkn_vis_rec_cb(const vkn_vis_rec *v);

// ---- occlusion queries (inside a pass) ----
// Begins a query: its index in this recording (>= 0), -1 = no room / no pool (counted). Never two at once.
int vkn_vis_q_begin(vkn_vis_rec *v);
// Ends the active query: its index, -1 = none was active.
int vkn_vis_q_end(vkn_vis_rec *v);
int vkn_vis_q_active(const vkn_vis_rec *v);

// ---- results (recorded now, written to memory at the next flush, in this order) ----
void vkn_vis_put_occ(vkn_vis_rec *v, int q, VkBuffer dst, uint64_t off);                 // the 64-bit sample count of query q at off (8-aligned)
void vkn_vis_put_words(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint32_t lo, uint32_t hi);   // 8 bytes we know now (lo, hi)
// A timestamp now (any state) for a {value, time} report at off (16 bytes, 8-aligned): the value as given, the time in NVN ticks.
// 0 = queued; -1 = no timestamps / no room (the caller writes {value, 0}).
int vkn_vis_put_ts(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint64_t value);
// [1.2 27.11] the same, returning the timestamp's index in this recording (>= 0; -1 = as above) - the route B check DM_VK_NATIVE_TS=2
int vkn_vis_put_ts_q(vkn_vis_rec *v, VkBuffer dst, uint64_t off, uint64_t value);
// [1.2 27.11] the converted time (NVN ticks) of timestamp q of the slot's LAST recording, read from the host-visible result buffer once
// the GPU finished it (the next begin of the slot: the vkn_mt ring rule). 0 = read (*nvn may be 0: the conversion did not run); -1 = none.
int vkn_vis_ts_result(const vkn_vis_rec *v, uint32_t slot, uint32_t q, uint64_t *nvn);
// [1.2 27.11] timestamps from the CPU (route B DM_VK_NATIVE_TS=1, roadmap 1.2): CLOCK_MONOTONIC in NVN ticks (ns x 384 / 625, the unit of
// the conversion pass, exact without overflow); nothing is recorded, no flush, no conversion pass.
uint64_t vkn_vis_ns_to_nvn(uint64_t ns);
uint64_t vkn_vis_cpu_ticks(void);
int vkn_vis_pending_at(const vkn_vis_rec *v, VkBuffer dst, uint64_t off);   // an unflushed result targets [off, off+8)
uint32_t vkn_vis_pending(const vkn_vis_rec *v);
// Outside a pass: writes every pending result (copies, fills, conversion, fold), barriers around. Nothing to do: nothing recorded.
// 1 = compute was recorded (the caller's compute bindings of this command buffer are gone).
int vkn_vis_flush(vkn_vis_rec *v);

// ---- conditional rendering ----
// Begins a block on (buf, off): draws inside run when the 32-bit word there is non-zero (inverted: when it is zero). An open block with
// the same arguments stays (consecutive draws under one engine condition share it); another one is ended first. 0 = begun / kept;
// -1 = no extension (nothing recorded: the caller draws).
int vkn_vis_cond_begin(vkn_vis_rec *v, VkBuffer buf, uint64_t off, int inverted, int in_pass);
void vkn_vis_cond_end(vkn_vis_rec *v);
int vkn_vis_cond_open(const vkn_vis_rec *v);

// ---- scheme "в" (plan 4.5): the pre-pass flag, the fold, the comparison with "а" ----
// The global buffers (made at the first use): flag[VKN_VIS_RING] (written by the writer fragment shader of a bracket: flag[stamp &
// (RING - 1)] = stamp), the stamp ring (one uniform entry per bracket, at the uniform-buffer alignment), pred[VKN_VIS_SLOTS] (the
// predicate the shading draws read; conditional-rendering usage; 1 until folded), the comparison counters. 0 = ok (all made), -1 = not
// available (no device / no fragment stores / no conditional rendering).
int vkn_vis_v_ready(void);
VkBuffer vkn_vis_pred_buffer(void);
// A stamp for a new pre-pass bracket (never 0; its ring entry written now) and the dynamic offset of that entry (binding 1).
uint32_t vkn_vis_v_stamp(uint32_t *ubo_dyn);
// The writer: its set layout (binding 0 STORAGE_BUFFER flag, binding 1 UNIFORM_BUFFER_DYNAMIC stamp; fragment stage), the one set, and
// a module with its set number patched to set_index (cached per index). VK_NULL_HANDLE = not available.
VkDescriptorSetLayout vkn_vis_v_dsl(void);
VkDescriptorSet vkn_vis_v_set(void);
VkShaderModule vkn_vis_v_module(uint32_t set_index);
// [3.5 26.11] Writer kinds (DM_VK_NATIVE_VIS_W, the A/B classes of DM_VK_NATIVE_VIS_AB): the same set layout, set and stamp; the module
// differs. STORE = every fragment stores (vkn_vis_flag.frag, 2.6); CHECK = a fragment stores only when the flag does not hold the stamp
// yet (vkn_vis_flag_chk.frag: reads first, a stale read only stores again); ONE = the lowest non-helper lane of each subgroup stores
// (vkn_vis_flag_one.frag, SPIR-V 1.3: needs caps.frag_ballot). All three set the flag iff a sample of the bracket passed the early tests.
enum { VKN_VIS_W_STORE = 0, VKN_VIS_W_CHECK = 1, VKN_VIS_W_ONE = 2, VKN_VIS_W_KINDS = 3 };
int vkn_vis_v_kind_ok(int kind);                                     // 1 = this kind can be made on the device
VkShaderModule vkn_vis_v_module_kind(uint32_t set_index, int kind);  // cached per (set, kind); VK_NULL_HANDLE = not available
// The bracket of a slot ended: list it for the fold of this recording. known = every draw of the bracket had the writer. q >= 0: the
// occlusion query of the same draws (DM_VK_NATIVE_VIS=2: copied next to the entry and compared). 0 = listed, -1 = list full (the slot
// keeps its predicate; counted).
int vkn_vis_v_list(vkn_vis_rec *v, uint32_t slot, uint32_t stamp, int known, int q);
// [3.5b 26.11] Entries listed in this recording (the last one = listed - 1), and marking an unfolded entry superseded (a later bracket of
// the same slot decides pred[slot]: the fold's threads have no order, the Switch's last report wins). 0 = marked.
uint32_t vkn_vis_v_listed(const vkn_vis_rec *v);
int vkn_vis_v_supersede(vkn_vis_rec *v, uint32_t entry);
// The comparison counters (DM_VK_NATIVE_VIS=2), host-visible, accumulated since start: both visible, both hidden, flag-only visible,
// VIOLATIONS (query > 0 and the flag hidden), unknown, the first 8 violating slots.
typedef struct vkn_vis_cmp { uint32_t both_vis, both_hidden, flag_only, violations, unknown, first_bad[8]; } vkn_vis_cmp;
int vkn_vis_v_cmp(vkn_vis_cmp *out);   // 0 = read
void vkn_vis_v_set_compare(int on);
// The fold of a list in C (the shader's rule, for the host test): pred[slot] for each entry, the comparison counters.
// cnt / measured NULL = nothing compared; measured[i] bit 0 = entry i had a query (compared), bit 1 = superseded (pred not written).
void vkn_vis_fold_model(const uint32_t *slot, const uint32_t *stamp, const uint32_t *known, const uint32_t *cnt, const uint32_t *measured, uint32_t n,
                        const uint32_t *flag, uint32_t ring_mask, uint32_t *pred, vkn_vis_cmp *st);

typedef struct vkn_vis_stats {
    uint64_t q_begun, q_noroom, q_grown, resets, copies, copy_runs, fills, ts, ts_noroom, ts_dispatches, folds, fold_entries, list_full;
    uint64_t flushes, flush_barriers, cond_begins, cond_kept, cond_noext, pass_end_q, pass_end_cond, pend_full;
} vkn_vis_stats;
void vkn_vis_stats_get(vkn_vis_stats *s);
void vkn_vis_reset_all(void);   // host tests: forget the global objects (the mock device is new)
// host tests: the CPU mapping of a global buffer ("raw", "out", "list", "cnt", "flag", "pred", "stats", "stamp"; NULL = not made) - the
// test plays the GPU's two compute shaders and the writer with the C models above. Region of a recorder: ctx * VKN_MT_RING + slot.
void *vkn_vis_test_buf(const char *name);

#ifdef __cplusplus
}
#endif
#endif
