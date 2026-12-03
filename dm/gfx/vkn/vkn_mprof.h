// [ETERNAL route B 2.8 / 2.10] vkn_mprof: measurement of the multi-context recording (docs/NATIVE_PLAN_2026-11-25.md stage 2 rows 2.8 and
// 2.10, section 7a step 3; method: docs/port-guide chapter 1, 4.4). Shared core (dm/gfx/vkn rules): no game addresses, no NVN; the port
// (dm/host/hle_etr_vkn_prof.c) reads the switches, names the contexts and the shaders and calls in here. DOS2's vkn_prof.c (one recording
// thread, vkn_frame's ring) does not fit 13 contexts recorded at once; its methods are kept: BOTTOM_OF_PIPE timestamps around passes in a
// region of one query pool per command buffer, the region reset at the top of the recording that writes it and read only when that buffer's
// GPU work is known done (here: at the next begin of the same ring slot - vkn_mtf_begin waited for it), passes named by their targets and
// summed by kind, draw parts timed on 1 of N draws with the timer's own cost subtracted.
//
// Levels (DM_VK_NATIVE_PROF, read once at install):
//   0  (default; owner rule "diagnostic reports stay off") no timestamps; the always-on frame counters only: the 10 s line "[vkn] PERF v=1"
//      with fps, passes / draws / dispatches a frame and the CPU time of each context's recording (begin -> end, two clock reads a recording);
//   1  + every recording: a timestamp at its top and bottom (26 a frame): GPU time of every context and of the frame (first top .. last
//      bottom of the frame), the old path's canary (xbg_gpubench_canary.comp, the same SPIR-V, once per 10 s window: canary_us, rel, and
//      gpu_ms_norm = gpu_ms x 238 / canary_us at 4096 steps - the Mi 14 Ultra's top clock, plan of 05.11); one DETAILED frame every 10 s:
//      timestamps around every render pass and every compute group (a run of dispatches between passes), each named by the fragment
//      shader key of the pass's first draw (compute: the program key of the group's first dispatch) and its targets, with MB loaded / stored
//      by the pass (its load / store ops x attachment bytes), draws and dispatches; printed as "gpu by pass" (the 20 kinds with the most ms);
//   2  as 1, a detailed frame every 2 s and the whole list of kinds;
//   3  as 2 + the draw parts (CPU, 1 of 64 draws, per context and per thread: the probes below, called by the draw path of package 2.3) and
//      the 10 s summary "top 20 by ms" over every detailed frame since start (plan 7a step 3: the list 3.13 works from).
// GPU times are BOTTOM_OF_PIPE stamps: on Turnip a stamp serialises the passes around it (port-guide 4.4), so the detailed frame is slower
// than its neighbours; compare the sum of its passes with gpu_ms of the window, not with the old path's fps.
//
// Threads: the recording hooks (rec_begin .. rec_close, pass_*, draw*, dispatch) run on the thread that records the context (the engine's
// job order; one recording per context at a time); harvesting merges into shared tables under one mutex (13 times a frame at level >= 1);
// vkn_mprof_frame_end on the present thread; vkn_mprof_census on the census thread (prints).
#ifndef DM_VKN_MPROF_H
#define DM_VKN_MPROF_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_MP_CTX = 28, VKN_MP_COLORS = 8, VKN_MP_TAGS = 8 };   // [fps 29.11] 24: the 13 contexts + the P3 chunk recorders (ETR 21); [jobs2 3.12] 28 (ETR 25: 6 a pass)
#define VKN_MP_KEY_NOFS 0xffffffffffffffffull   // [хвосты 26.11] pass_key: the pass's first draw has no fragment stage (depth only)
typedef struct vkn_mprof_cfg {
    int level;                          // 0..3
    uint32_t nctx;                      // contexts (<= VKN_MP_CTX)
    const char *const *ctx_names;       // nctx names (NULL: "ctx<i>")
    uint64_t (*pass_key)(uint32_t ctx); // the fragment shader key of the pass being begun on ctx (its first draw's program; 0 = unknown,
                                        // VKN_MP_KEY_NOFS = the program has no fragment stage: printed "none")
    uint32_t canary_steps;              // 0 = 4096 (the old path's DM_GFX_GPUBENCH_CANARY default)
    double canary_ref_us;               // 0 = 238 (the canary at 4096 steps on the Mi 14 Ultra at its top clock)
    uint32_t detail_s;                  // seconds between detailed frames (0 = 10 at level 1, 2 at levels 2 / 3)
    int stamps0;                        // [3.14 26.11] level 0 too: the top / bottom stamps of every recording (26 a frame; the frame's GPU time for
                                        // ADPF and the PERF line's gpu_ms; no canary, no detailed frame). 0 = level 0 without timestamps (as before)
    const uint8_t *ctx_parent;          // [fps 29.11] nctx entries (NULL: each its own): the context a recording's GPU / CPU time and its pass kinds
                                        // are booked to (a P3 chunk recorder -> the engine context it records a piece of). The port begins a
                                        // chunk recording (vkn_mprof_rec_begin / _close with the chunk's context) only at level >= 1: at level 0
                                        // the parent's [top, bottom] already covers its chunks (vkn_mprof_rec_switch), no stamp more
} vkn_mprof_cfg;
int vkn_mprof_init(const vkn_mprof_cfg *cfg);   // install time; one log line. 0 = ok
int vkn_mprof_level(void);
extern int vkn_mprof_on;                // initialised (the counters run: one predictable branch per hook otherwise)

// ---- the recorder (the context's thread) ----
// After vkn_mtf_begin(ctx, slot) returned cb: frame = the presents so far (the frame this recording belongs to).
void vkn_mprof_rec_begin_(uint32_t ctx, uint32_t slot, VkCommandBuffer cb, uint64_t frame);
// After vkn_rp_rec_close (no pass open), before vkEndCommandBuffer.
void vkn_mprof_rec_close_(uint32_t ctx, VkCommandBuffer cb);
// Right before vkCmdBeginRenderPass of a pass of ctx: its attachments (NULL img = unbound; [VKN_MP_COLORS] = depth), formats, size,
// samples, which load (loadOp LOAD) and which clear (loadOp CLEAR); every attachment is stored but those of nostore_mask ([5.3а] STORE_OP_NONE).
typedef struct vkn_mprof_pass {
    uint32_t ncolor, w, h, samples, load_mask, clear_mask;   // masks: bit i = colour i, bit 8 = depth, bit 9 = stencil
    uint32_t aw, ah;   // [4.1 29.11] the render area's size (0 = the whole target): a tile GPU loads / stores only it (vkn_mprof_pass_mb)
    uint32_t nostore_mask;   // [5.3а 30.11] attachments begun VK_ATTACHMENT_STORE_OP_NONE (bit i colour i, bit 8 depth / stencil): not written back
    VkFormat color[VKN_MP_COLORS], depth;
    vkn_img *img[VKN_MP_COLORS + 1];
} vkn_mprof_pass;
void vkn_mprof_pass_begin_(uint32_t ctx, VkCommandBuffer cb, const vkn_mprof_pass *p);
void vkn_mprof_pass_end_(uint32_t ctx, VkCommandBuffer cb);   // right after vkCmdEndRenderPass
// Right before vkCmdDispatch(Indirect) on ctx (outside any pass): the compute program's key.
void vkn_mprof_dispatch_(uint32_t ctx, VkCommandBuffer cb, uint64_t key);
static inline void vkn_mprof_rec_begin(uint32_t ctx, uint32_t slot, VkCommandBuffer cb, uint64_t frame) { if (vkn_mprof_on) vkn_mprof_rec_begin_(ctx, slot, cb, frame); }
// [3.5 26.11] A/B inside one run: the port alternates frames between classes (1..VKN_MP_TAGS-1; 0 = none) and tags each recording after
// vkn_mprof_rec_begin; at level >= 1 the 10 s line "gpu by class/10s" gives, per class, the GPU busy time of the frames whose recordings
// were all of that class and every context's GPU time a recording (same run, same temperature). Names: once, any thread.
void vkn_mprof_rec_tag_(uint32_t ctx, uint32_t tag);
static inline void vkn_mprof_rec_tag(uint32_t ctx, uint32_t tag) { if (vkn_mprof_on) vkn_mprof_rec_tag_(ctx, tag); }
void vkn_mprof_tag_names(const char *const names[VKN_MP_TAGS]);
static inline void vkn_mprof_rec_close(uint32_t ctx, VkCommandBuffer cb) { if (vkn_mprof_on) vkn_mprof_rec_close_(ctx, cb); }
// [5.20 V0 1.12] 1 = the open recording of ctx is the profiler's detailed one (its passes are stamped: another census keeps out of it)
int vkn_mprof_rec_detailed(uint32_t ctx);
// [fps 29.11] The open recording of ctx goes on in buffer cb (the P3 split: part A ended, the chunks and then the tail cb follow it in the frame
// list): its bottom stamp, the canary and later detailed segments go into cb, so the recording's [top, bottom] covers part A, the chunks and the
// tail. Without it vkn_mprof_rec_close saw another buffer and dropped the recording (the split contexts never reached the GPU time).
// At level >= 1 (the chunks are stamped on their own then) two stamps more: the end of part A and the start of the tail, so the recording is
// booked as A + tail and the chunks between them are not counted twice ("by context" sums to the frame's busy time).
void vkn_mprof_rec_switch_(uint32_t ctx, VkCommandBuffer cb);
// [fps 29.11] Right before part A is ended (vkn_mtf_split ends it): an open compute group closes there; at level >= 1 the end-of-A stamp
// (vkn_mprof_rec_switch then stamps the tail's start into the new buffer; a refused split leaves A open and the stamp unused).
void vkn_mprof_rec_part_end_(uint32_t ctx);
static inline void vkn_mprof_rec_part_end(uint32_t ctx) { if (vkn_mprof_on) vkn_mprof_rec_part_end_(ctx); }
static inline void vkn_mprof_rec_switch(uint32_t ctx, VkCommandBuffer cb) { if (vkn_mprof_on) vkn_mprof_rec_switch_(ctx, cb); }
static inline void vkn_mprof_pass_begin(uint32_t ctx, VkCommandBuffer cb, const vkn_mprof_pass *p) { if (vkn_mprof_on) vkn_mprof_pass_begin_(ctx, cb, p); }
static inline void vkn_mprof_pass_end(uint32_t ctx, VkCommandBuffer cb) { if (vkn_mprof_on) vkn_mprof_pass_end_(ctx, cb); }
static inline void vkn_mprof_dispatch(uint32_t ctx, VkCommandBuffer cb, uint64_t key) { if (vkn_mprof_on) vkn_mprof_dispatch_(ctx, cb, key); }
// A draw inside the open pass of ctx (vkn_rp_inside): counted on the context (plain field: one writer) and on the open pass.
// [0.6 27.11] rd: this recording is a detailed one at level 3 (the draw path measures what its draws read: vkn_mprof_read_on); rpend: a
// draw's reads wait for its pass (noted before the lazy pass begin, booked at the draw's vkn_mprof_draw inside the pass)
typedef struct vkn_mprof_hot { uint32_t draws, on; uint32_t dleft, don; uint64_t dlast; uint32_t rd, rpend; uint8_t pad[32]; } vkn_mprof_hot;
extern vkn_mprof_hot vkn_mprof_h[VKN_MP_CTX];
void vkn_mprof_read_commit_(uint32_t ctx);
static inline void vkn_mprof_draw(uint32_t ctx) {
    if (vkn_mprof_on && ctx < VKN_MP_CTX) { vkn_mprof_h[ctx].draws++; if (__builtin_expect(vkn_mprof_h[ctx].rpend != 0, 0)) vkn_mprof_read_commit_(ctx); }
}
// ---- [0.6 27.11] what the draws of a pass read (DM_VK_NATIVE_PROF=3, detailed frames only; printed as "read by pass") ----
// The draw path asks vkn_mprof_read_on(ctx) (one load and a branch otherwise) and then notes the draw: index bytes (count x index size; 0
// for an indirect draw: the GPU's count), vertex bytes (the index range x stride of each vertex stream, cut to the bound range), the images it
// samples (counted once a pass: distinct textures and their memory, vkn_img.need). tools/rprof_fit.py fits ms of a pass kind against them.
static inline int vkn_mprof_read_on(uint32_t ctx) { return ctx < VKN_MP_CTX && __builtin_expect(vkn_mprof_h[ctx].rd != 0, 0); }
void vkn_mprof_read_note(uint32_t ctx, uint64_t index_bytes, uint64_t vertex_bytes, int indirect, vkn_img *const *imgs, uint32_t nimg);

// ---- CPU draw parts (level 3; package 2.3's draw path calls these: begin at its entry, mark after each part, end at its exit) ----
// Unsampled draw: begin = one decrement and a branch, mark / end = one branch. A sampled draw that never reaches end is closed by the next
// begin (counted "unended"). Parts follow plan 3.3, the steps of one draw.
enum { VKN_MP_D_STATE,    // pipeline key from the engine's cache, the shared table, vkCmdBindPipeline, dynamic state (etr_vkn_state_draw)
       VKN_MP_D_SETS,     // set 0: pool buffers + dynamic offsets (find / build / vkCmdBindDescriptorSets)
       VKN_MP_D_HEAP,     // set 1: the texture / sampler heap (once a command buffer)
       VKN_MP_D_UBO16,    // the 16 bytes of UpdateUniformBuffer (ring copy / push constant)
       VKN_MP_D_VBIB,     // vertex / index buffers: pool buffer + offset, the binds
       VKN_MP_D_VIS,      // visibility (package 2.6: etr_vkn_vis_draw_begin / _end)
       VKN_MP_D_PASS,     // etr_vkn_rec_inside_pass (a lazy begin: its vkCmdBeginRenderPass)
       VKN_MP_D_CMD,      // vkCmdDraw* (driver)
       VKN_MP_D_TAIL,     // the rest up to vkn_mprof_draw_end
       VKN_MP_DPARTS };
void vkn_mprof_draw_slow(uint32_t ctx);
void vkn_mprof_mark_slow(uint32_t ctx, int part);
void vkn_mprof_end_slow(uint32_t ctx);
static inline void vkn_mprof_draw_begin(uint32_t ctx) {
    if (ctx < VKN_MP_CTX && __builtin_expect((--vkn_mprof_h[ctx].dleft == 0) | (vkn_mprof_h[ctx].don != 0), 0)) vkn_mprof_draw_slow(ctx);
}
static inline void vkn_mprof_mark(uint32_t ctx, int part) { if (ctx < VKN_MP_CTX && __builtin_expect(vkn_mprof_h[ctx].don != 0, 0)) vkn_mprof_mark_slow(ctx, part); }
static inline void vkn_mprof_draw_end(uint32_t ctx) { if (ctx < VKN_MP_CTX && __builtin_expect(vkn_mprof_h[ctx].don != 0, 0)) vkn_mprof_end_slow(ctx); }
// [хвосты 26.11] A part of the COMING draw done in an entry before it (UpdateUniformBuffer -> VKN_MP_D_UBO16): t0 = vkn_mprof_pre_begin(ctx)
// (non-zero only when the next vkn_mprof_draw_begin of ctx will sample), then vkn_mprof_pre_end(ctx, part, t0) adds the time to that part.
uint64_t vkn_mprof_pre_slow(uint32_t ctx);
void vkn_mprof_pre_end_slow(uint32_t ctx, int part, uint64_t t0);
static inline uint64_t vkn_mprof_pre_begin(uint32_t ctx) { return ctx < VKN_MP_CTX && __builtin_expect(vkn_mprof_h[ctx].dleft == 1, 0) ? vkn_mprof_pre_slow(ctx) : 0; }
static inline void vkn_mprof_pre_end(uint32_t ctx, int part, uint64_t t0) { if (__builtin_expect(t0 != 0, 0)) vkn_mprof_pre_end_slow(ctx, part, t0); }

// ---- frames and lines ----
void vkn_mprof_frame_end(uint64_t frame);   // the present of frame `frame` (1-based count of presents)
void vkn_mprof_census(void);                // the 10 s lines (census thread)

// ---- the target dump (DM_VK_NATIVE_DUMP, plan 2.8): the colour attachments of the passes of one presented frame, mip 0 / layer 0, as the
// old path's debug dump (xbg_game.cpp debug_dump_frame) writes them: <dir>/<serial>_n0_v<VkFormat>_<w>x<h>x1[_present].raw + index.txt
// (tools/dump2png.py reads both; tools/etr_dump_compare.py compares a dump of each path). Frame rule, the same on both paths: present #N
// (1-based count of presents since boot; the old path uses its own counter at DM_VK_NATIVE=0). The images' tag is the HLE texture serial. ----
// frames: up to 4 present numbers (ascending, 0 = unused); dir: where dump-vkn-<N>/ goes (NULL = no dump).
void vkn_mprof_dump_arm(const uint64_t frames[4], const char *dir);
// The present of frame `frame` with image `presented` (after its submit): collects / records / writes as the frame rule says.
void vkn_mprof_dump_present(uint64_t frame, const vkn_img *presented);
int vkn_mprof_dump_pending(void);           // host tests: a dump recorded, files not written yet

// ---- pure helpers (host tests) ----
uint32_t vkn_mprof_fmt_bytes(VkFormat f);   // bytes a texel of an attachment format (0 = unknown / compressed)
const char *vkn_mprof_fmt_name(VkFormat f, char buf[16]);
// MB a pass loads / stores (its attachments at w x h x samples; LOAD = loaded, every attachment stored)
void vkn_mprof_pass_mb(const vkn_mprof_pass *p, double *load_mb, double *store_mb);
typedef struct vkn_mprof_stats {
    uint64_t recs, passes, draws, dispatches, ts_recs, ts_unready, ts_bad, ts_lost, detail_frames, detail_segs, detail_over, canaries, canary_fail;
    uint64_t frames_gpu, dumps_written, dump_images, switches;   // [fps 29.11] switches: vkn_mprof_rec_switch calls
    uint64_t dsamples, dpart_n[VKN_MP_DPARTS];   // [хвосты 26.11] sampled draws, timed steps per part (all contexts, since start)
    double last_canary_us, best_canary_us, last_gpu_ms;
} vkn_mprof_stats;
void vkn_mprof_stats_get(vkn_mprof_stats *s);
// [pace 26.11] the GPU time (ms) of the newest completed frame and how many frames completed so far (frames_gpu): the on-screen counter's
// GPU column (host/hle_etr_vkn_pace.c), ADPF, the [drs] mode. 0 = the profiler is off / nothing yet.
// [fps 29.11] The time is the UNION of the frame's recordings [top, bottom] (GPU busy without the gaps between them; the PERF line's
// gpu_union_ms; gpu_ms there stays the sum). It was the sum of the recordings that reached vkn_mprof_rec_close with their own buffer,
// which left out every P3-split recording (7.4 ms against 27.8 of the queue stamps, work/ab/s34-1-new.log).
uint64_t vkn_mprof_gpu_last(double *ms);
// [fps 29.11] the union (ticks) of n intervals iv[2i] .. iv[2i + 1] (GPU ticks wrapping at mask, base = the earliest start): overlaps once,
// gaps left out (host tests)
uint64_t vkn_mprof_union_ticks(const uint64_t *iv, uint32_t n, uint64_t base, uint64_t mask);

#ifdef __cplusplus
}
#endif
#endif
