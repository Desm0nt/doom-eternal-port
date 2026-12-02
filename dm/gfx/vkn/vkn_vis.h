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
// available (no device / no fragment stores / no conditional rendering - [2.2 27.11] not needed when the counter is configured on).
int vkn_vis_v_ready(void);
VkBuffer vkn_vis_pred_buffer(void);
VkBuffer vkn_vis_flag_buffer(void);   // [5.4г 1.12] the flag buffer (flag[VKN_VIS_RING]; VK_NULL_HANDLE = not made)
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
// [5.20 V0 1.12] kind | VKN_VIS_W_ID: the same writer with one more output, colour location 0 = stamp << 18 | gl_PrimitiveID & 0x3ffff (the
// R32UI id target of DM_VK_NATIVE_VISBUF=3, vkn_vis_flag_id.frag); VK_NULL_HANDLE without the device's geometryShader
enum { VKN_VIS_W_ID = 4 };
int vkn_vis_v_kind_ok(int kind);                                     // 1 = this kind can be made on the device
VkShaderModule vkn_vis_v_module_kind(uint32_t set_index, int kind);  // cached per (set, kind, stamp mode); VK_NULL_HANDLE = not available
// [5.13 30.11] Where the writer takes its bracket's stamp (roadmap 5.13, DM_VK_NATIVE_VIS_WPC; set before the first writer module is made):
// 0 the stamp ring entry (binding 1 at the bracket's dynamic offset: the set is bound again for every bracket); 1 PUSH CONSTANTS bytes
// 16..19 of the draw's layout (its VS | FS range 0..31; a writer program has no fragment stage, so the FS half is free) - the set (the
// same layout) is bound with dynamic offset 0 and may stay bound across brackets (vkn_vis_flag_pc.frag); 2 verify: pushed AND bound per
// bracket; the flag is written with the pushed stamp, a fragment whose pushed stamp differs from the ring's is counted into the words
// after the ring (vkn_vis_v_pc_check: mismatched fragments, the last pair pushed / ring). The same flag for the same draws at 1 and 0.
enum { VKN_VIS_FLAG_EXTRA = 16 };   // words of the flag buffer after the ring ([0] mismatches, [1] / [2] the last pushed / ring stamps)
void vkn_vis_v_pc_config(int mode);
int vkn_vis_v_pc_mode(void);
int vkn_vis_v_pc_check(uint32_t *bad, uint32_t *push, uint32_t *ring);   // 0 = read (host-visible; the GPU's writes once a fence passed)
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

// ---- [2.2 27.11] visibility into the indirect counter (roadmap 2.2, DM_VK_NATIVE_VIS_FOLD; vkn_vis_cnt.comp) ----
// A shading draw under a "в" condition is recorded as an INDIRECT draw from a record of this recording's counter region (one region per
// (context, ring slot), host-visible, grown at the slot's next begin like the query pools): the CPU writes the record (20 bytes, the
// command the draw would be) and its entry {condition word, source} at record time; ONE compute dispatch at the very begin of the
// recording (outside any pass, before anything else of it) - the "apply" - sets instanceCount = 0 in the record of every entry whose
// pred[slot] says hidden (the "в" fold of the pre-pass ran in an earlier context: its trailing barrier covers every later command), so
// a hidden draw costs no vertex, no primitive, no fragment and no conditional-rendering block. The apply is an INDIRECT dispatch: its
// size is written at the recording's end, before vkEndCommandBuffer - the CPU wrote every record and entry by then, and the GPU reads
// them only after the submit (host writes before vkQueueSubmit are visible to it). A source (indirect draws: the engine's own record,
// e.g. the one 3.15б's cull kernel wrote in the pre-pass context) is copied by device address first; then instanceCount of the copy.
// Arming: the dispatch is recorded only when the context took records lately (VKN_VIS_C_KEEP recordings); a recording that is not armed
// gets "no records" (the caller draws as before) and arms the next one. Conditional rendering is NOT needed (Mali / PowerVR).
// Modes (vkn_vis_c_config): 1 apply; 2 verify - the condition stays the caller's (conditional rendering / the merged VS), the apply only
// copies and writes what it WOULD set into a shadow word; at the recording's end a check dispatch compares it with pred[slot] then and
// the copy with its source then (both must be equal: the counter = the flag; the source did not change after the copy).
// Records are words: cmd[5] (indexed: count, instances, firstIndex, vertexOffset, firstInstance; non-indexed draws use cmd[0..3]).
enum { VKN_VIS_C_OFF = 0, VKN_VIS_C_ON = 1, VKN_VIS_C_VERIFY = 2, VKN_VIS_C_MIN = 1024, VKN_VIS_C_MAX = 16384, VKN_VIS_C_KEEP = 8 };
// mode 0 / 1 / 2 (before vkn_vis_v_ready: with mode != 0 scheme "в" may be made without conditional rendering); bda: the device enabled
// bufferDeviceAddress (sources by address; 0 = draws with a source are refused: the caller draws as before).
void vkn_vis_c_config(int mode, int bda);
int vkn_vis_c_mode(void);           // in effect (0 = off or not made)
int vkn_vis_c_bda(void);            // sources accepted
// Right after vkn_vis_rec_begin (nothing else recorded yet): when armed, the apply dispatch + its barriers are recorded. 1 = recorded
// (the caller's compute bindings are gone), 0 = not armed / off.
int vkn_vis_c_begin(vkn_vis_rec *v);
int vkn_vis_c_armed(const vkn_vis_rec *v);
// n consecutive records (stride 20) of this recording, their entries zeroed (= no condition, no source): *first = the index of the
// first, *buf / *off the first record's place (for vkCmdDraw*Indirect), *cmd the CPU words to write. 0 = ok; -1 = not armed / no room
// (counted; the next begin arms / grows).
int vkn_vis_c_take(vkn_vis_rec *v, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first);
// Entry of record rec: its condition word ((pred slot + 1) | inverted << 31) and its source (a device address, 0 = the CPU's words).
void vkn_vis_c_cond(vkn_vis_rec *v, uint32_t rec, uint32_t cw, uint64_t src);
// [5.4 30.11] roadmap 5.4 (hle_etr_vkn_pre2.c): a 32-bit tag in entry word 3 of record rec (the apply ignores it); the region words of a
// ring slot (read at the slot's next recording begin, before vkn_vis_c_begin: the GPU finished it - the verdict is record word 1, the
// shadow in mode 2); on = a host barrier after the recording's draws so the CPU sees the apply's writes (mode 1).
void vkn_vis_c_tag(vkn_vis_rec *v, uint32_t rec, uint32_t tag);
uint32_t *vkn_vis_c_words(const vkn_vis_rec *v, uint32_t slot, uint32_t *cap);   // (the reader may zero word 3: read once)
void vkn_vis_c_host(int on);
uint64_t vkn_vis_c_addr(VkBuffer b);   // the device address of a buffer made with SHADER_DEVICE_ADDRESS (0 = none / no bda)
// The apply in C (the shader's rule; host tests play the GPU with it). words = the region (vkn_vis_test_cbuf), pred = the predicates,
// src(addr) = the source's 5 words (NULL: sources not followed), step 1 = the apply, 3 = the verify check; st += the counters.
typedef struct vkn_vis_cst { uint32_t vis, hidden, checked, mismatch, stale, copied; uint64_t vis_idx, hid_idx; } vkn_vis_cst;   // [5.1] + the index counts (record word 0)
void vkn_vis_c_model(uint32_t *words, const uint32_t *pred, int mode, int step, const uint32_t *(*src)(uint64_t addr), vkn_vis_cst *st);
int vkn_vis_c_gpu(vkn_vis_cst *out);   // the GPU's counters since start (host-visible; 0 = read)
// host tests: the CPU words of the region of (rec, ring slot) and its capacity (records); NULL = none made.
uint32_t *vkn_vis_test_cbuf(const vkn_vis_rec *v, uint32_t slot, uint32_t *cap);
enum { VKN_VIS_C_HDR = 8 };   // region words: [0..2] dispatch size, [3] records, [4] capacity; entries at HDR (4 words), records, shadows (1)
// [5.15з 2.12] word 6: the reader's mark - the recording's end sets it 0, a reader that took the verdicts may set it to VKN_VIS_C_READ_MARK
// (read once without a store into every entry; an unarmed recording leaves the region and the mark as they are)
enum { VKN_VIS_C_READ = 6, VKN_VIS_C_READ_MARK = 0x52454144u };
// ---- [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT: the visible records of a series compacted on the GPU (vkn_vis_cnt.comp step 1) ----
// The region grows by 7 words a record: run words (HDR + 10 cap + i), compacted commands (HDR + 11 cap + 5 i), counts (HDR + 16 cap + i).
// A series of n consecutive records is cut at the 64-record groups of the apply into pieces; each record of a piece gets its run word
// (place | length << 8); the apply writes the piece's records with instanceCount != 0 in their order and their number, and the piece is
// drawn by vkCmdDrawIndexedIndirectCount(max = its length): the command processor never sees the hidden ones.
// mode 0 off; 1 compact; 2 verify (the run words and the compaction are made, the caller draws the n records as before; the CPU checks
// the counts and commands of every piece at the slot's next begin - VKN_VIS_C_CNT_BAD). ext: VK_KHR_draw_indirect_count enabled on the
// device (else 0 in effect). Before the first vkn_vis_c_begin.
void vkn_vis_c_cnt_config(int mode, int ext);
int vkn_vis_c_cnt_mode(void);   // in effect (0 until the counter is made / without the entry point)
// Draw the n records at (buf, off) of this recording (stride 20) through the compaction: 0 = drawn (mode 1: one vkCmdDrawIndexedIndirectCount
// a piece), -1 = the caller draws them (not this recording's region, off, or mode 2 - which still marks the pieces for the check)
int vkn_vis_c_draw_run(vkn_vis_rec *v, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n);
// The compaction in C (after vkn_vis_c_model step 1; a region of 17 words a record). The check the CPU makes at a slot's begin: pieces /
// their records / visible ones / bad pieces (count or commands differ) added to *st (st[0..3]).
void vkn_vis_c_cnt_model(uint32_t *words);
void vkn_vis_c_cnt_check(const uint32_t *words, uint64_t st[4]);
enum { VKN_VIS_C_CNT_WORDS = 17 };
// [5.15е 1.12] mode 1 checks one recording in VKN_VIS_C_CHK_EVERY per context (the check reads the whole region: ~1.5 ms a frame on the
// phone when every recording was checked); mode 2 checks every one.
enum { VKN_VIS_C_CHK_EVERY = 64 };
// [5.15е 1.12] 1: the counter's regions (made from now on) in a HOST_CACHED|HOST_COHERENT type when the device has one (the CPU reads them
// back every recording); 0: the old type (the first coherent one - write-combined on Turnip). Before the first vkn_vis_c_begin.
void vkn_vis_c_cached_config(int on);

typedef struct vkn_vis_stats {
    uint64_t q_begun, q_noroom, q_grown, resets, copies, copy_runs, fills, ts, ts_noroom, ts_dispatches, folds, fold_entries, list_full;
    uint64_t flushes, flush_barriers, cond_begins, cond_kept, cond_noext, pass_end_q, pass_end_cond, pend_full;
    uint64_t c_armed, c_disp, c_checks, c_recs, c_noarm, c_full, c_grown, c_disarm, c_made_fail;   // [2.2 27.11] the counter
    uint64_t n_runs, n_pieces, n_recs, n_other, n_chk_pieces, n_chk_recs, n_chk_vis, n_chk_bad;   // [5.4б 30.11] DM_VK_NATIVE_RUNS_CNT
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
