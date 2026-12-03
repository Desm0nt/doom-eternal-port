// [ETERNAL route B] vkn_mtf: the frame of recording from several engine contexts (docs/NATIVE_PLAN_2026-11-25.md 2.2, 3.2, 3.10,
// package 2.1). Shared core (dm/gfx/vkn rules, vkn.h): no game addresses, no NVN; the port (dm/host/hle_etr_vkn_frame.c) maps the engine's
// queue calls onto these.
//
// Model (the engine's, ETR-MAP-3 3.1): every context records into its own primary command buffer (vkn_mt's pool and ring of
// VKN_MT_RING buffers, the engine's ring slot); the engine ends and "submits" the contexts in its array order, fences slot / frame
// syncs after them and flushes the queue once a frame. Here:
//   - a queued buffer gets an ITEM SERIAL (monotonic, one per queued buffer); a sync the engine fences is "the newest item serial
//     queued so far" (vkn_mtf_queued); item s is done when a submit carrying an item >= s signalled its fence (one queue: a fence
//     covers everything submitted before it);
//   - submit 1 (DM_VK_NATIVE_SUBMIT default): queued buffers wait in the frame list; vkn_mtf_flush (the engine's QueueFlush) submits the
//     whole list with ONE vkQueueSubmit and one fence, in the order the engine queued (= its array order); submit 0: every queued buffer
//     is submitted at once with a fence of its own (13 submits, as the game does);
//   - a wait on a serial that is queued but not submitted yet flushes first (counted "early flush": the engine fenced and waits within
//     one frame), so no wait can hang on our list;
//   - GATES: a recording that holds the engine's GPU-side event wait (CommandBufferWaitEvent: the GPU front end waits until a CPU job
//     signals) is not submitted before the condition holds on the CPU (vkn_mtf_gate during the recording; the flush submits the items
//     before the first gated one and keeps the rest); vkn_mtf_poke (the engine's EventSignal) submits what opened. A gate still closed
//     after cfg.gate_ms when somebody needs it (a wait, a present, the next flush) is forced open (counted, red); [pres 27.11] with
//     cfg.gpu_gate (DM_VK_NATIVE_PRESENT_NOWAIT=1) a gate still closed at the submit is waited for by the GPU instead (a VkEvent the host
//     sets on the signal), so the flush and the present never wait for it on the CPU (Switch: the GPU front end waits for the event);
//   - the PROLOGUE: commands that must run before everything recorded after them (images entering their resting layout, the present
//     image back to rest): recorded under a lock from any thread (vkn_mtf_prologue), put FIRST into the next submit;
//   - present (vkn_mtf_present): the image goes rest -> TRANSFER_SRC in a small submit of its own (after everything queued before), the
//     presenter blits it (dm_vk_present_image, android/vulkan_present.cpp: synchronous, keeps TRANSFER_SRC), the prologue takes it back.
//     [apres 3.12] cfg.apresent: the presenter in two phases - the caller's thread up to the present's vkQueueSubmit, vkQueuePresentKHR and
//     what follows it on vkn_mtf's present thread (see cfg.apresent).
// Thread safety: begin / end / record of a context from the thread that owns it (the engine's job order, vkn_mt's owner check); the
// queue calls (queue, flush, wait, gate, poke, prologue, present) from any thread (one mutex for the queue state, never held across a
// fence wait or the presenter).
#ifndef DM_VKN_MTF_H
#define DM_VKN_MTF_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_MTF_SUBMIT_EACH = 0, VKN_MTF_SUBMIT_ONE = 1 };
enum { VKN_MTF_GATE_EQUAL = 0, VKN_MTF_GATE_GEQUAL_WRAP = 1 };   // the engine's event wait modes (NVN_EVENT_WAIT_MODE_*)
typedef struct vkn_mtf_cfg {
    uint32_t nctx;        // contexts (vkn_mt_init's nctx)
    int submit;           // VKN_MTF_SUBMIT_ONE / _EACH
    uint32_t gate_ms;     // a gate needed by someone is forced open after this (0 = 50)
    int present_rest;     // [2.13] 1 = the presenter takes the image in its resting layout (dm_vk_present_image_rest: its own barriers),
                          // no transition submit of ours and no prologue entry back; 0 = the 2.1 way (falls back to it when the presenter lacks the entry)
    int stamps;           // [ovl 27.11] 1 = the frame timeline's GPU stamps: a timestamp before and after every vkQueueSubmit (two pre-recorded
                          // buffers of a ring around the batch; BOTTOM_OF_PIPE both: "everything before has finished"), read by vkn_mtf_stamps_take
    int gpu_gate;         // [pres 27.11] 1 = a gate still closed when its buffer is submitted is waited for BY THE GPU (Switch: the GPU front end waits
                          // for the event, the CPU goes on): a pre-recorded buffer of vkCmdWaitEvents (HOST -> ALL_COMMANDS, host writes made
                          // visible) on a VkEvent of that buffer goes right before it in the same vkQueueSubmit; the host sets the event when the
                          // condition holds (vkn_mtf_poke = the engine's EventSignal, or any poll: flush, present, waits, done checks), or forced
                          // after gate_ms (counted, red). Nothing waits on the CPU for the gate: the flush submits the whole list, the present
                          // goes at once (queue order + the presenter's ALL_COMMANDS barrier keep it after the tail). 0 = the CPU gate (2.1).
                          // Falls back to the CPU gate without event entry points (counted).
    int apresent;         // [apres 3.12] 1 = the asynchronous present (needs present_rest and the presenter's two phases, dm_vk_present_submit_rest /
                          // dm_vk_present_finish; else as 0): vkn_mtf_present returns once the present's own GPU work is submitted (phase A on the
                          // caller's thread: window checks, acquire, RCAS + copy / blit, vkQueueSubmit); vkQueuePresentKHR, ADPF, the pacing time and
                          // the presented time (phase B) run on vkn_mtf's present thread ("dm-present"), queue depth 1. Rules (as NVN's present on the
                          // Switch): the present's GPU work is queued before anything of the next frame (phase A on the caller); phase B N runs before
                          // the next present starts (its acquire) and before the next frame's first vkQueueSubmit (flush / early flush / begin of a
                          // listed buffer / CPU-gated tail / submit-each: they wait for it, counted; one queue, the queue lock around every submit and
                          // present); a suspend (Р27) waits for phase B like a present in flight, the release makes nothing again; phase B's
                          // failures go to the same failure path as a present's (fail hook, device-lost latch). 0 = one synchronous presenter call.
    uint32_t apresent_ab_s;   // [apres 3.12] > 0 (with apresent): A/B on the fly - asynchronous in even periods of this many seconds of CLOCK_MONOTONIC,
                              // synchronous in odd ones; a log line at every switch
} vkn_mtf_cfg;
// After vkn_mt_init. Vulkan objects are made at the first begin with a device. 0 = ok.
int vkn_mtf_init(const vkn_mtf_cfg *cfg);
int vkn_mtf_on(void);
int vkn_mtf_submit_mode(void);

// ---- recording (the context's owner) ----
// Begins context ctx's buffer of ring slot `slot` (vkn_mt_begin(ctx, slot) is called here). If the GPU has not finished that buffer's
// last submission yet, waits for it first (counted: the engine's ring wait should have covered it); a buffer still in the frame list
// (queued, not submitted) is flushed first. VK_NULL_HANDLE = no device / Vulkan failure (the recording is lost; counted).
VkCommandBuffer vkn_mtf_begin(uint32_t ctx, uint32_t slot);
VkCommandBuffer vkn_mtf_cb(uint32_t ctx);   // the open buffer, VK_NULL_HANDLE = none
// Ends the open buffer (vkEndCommandBuffer). 0 = ok (it may be queued), -1 = nothing open / failed (counted).
int vkn_mtf_end(uint32_t ctx);
// [P3] Splits the open recording of ctx (pre-pass / shading recorded in chunks by several threads): its buffer so far (part A) is ended;
// the ended, not queued buffers of the chunk contexts ins[0..n-1] (begun with ctx's ring slot, ended with vkn_mtf_end) and then the
// buffer of `tail` (begun here and returned) follow part A in the frame list when ctx is queued (each its own item serial; the queue
// returns the last). Until vkn_mtf_end(ctx), vkn_mtf_cb / _gate / _mark / _end of ctx act on the tail. One split a recording
// (VKN_MTF_CHAIN - 1 chunks); VK_NULL_HANDLE = refused (counted): nothing changed, or the tail could not begin (the recording is lost).
enum { VKN_MTF_CHAIN = 8 };
VkCommandBuffer vkn_mtf_split(uint32_t ctx, const uint32_t *ins, uint32_t n, uint32_t tail);
// The engine's GPU-side wait inside the open recording of ctx: the buffer is not submitted before (*word cond value) on the CPU.
void vkn_mtf_gate(uint32_t ctx, const volatile uint32_t *word, int mode, uint32_t value);

// ---- the queue (any thread) ----
// Queues ctx's ended buffer: its item serial (0 = nothing ended to queue; counted). Submit 0: submitted now.
uint64_t vkn_mtf_queue(uint32_t ctx);
uint64_t vkn_mtf_queued(void);              // the newest serial queued (what a fence of the engine's queue covers)
int vkn_mtf_flush(void);                    // submits the frame list (up to the first closed gate); 0 = ok
int vkn_mtf_done(uint64_t serial);          // 1 = finished on the GPU (0 = done from the start)
uint64_t vkn_mtf_completed(void);           // [5.5f.8 2.12] the newest serial with everything up to it finished (polls the fences first)
// 1 = done within timeout_ns (UINT64_MAX = no limit); 0 = not done. [5.5f.1 2.12] "done" = every serial up to it confirmed by its fence, its
// submit failed / dropped (never on the GPU), or the device lost - never a timeout: a wait without a limit is reported once after 5 s (red,
// fence_timeouts, the safe-mode ladder) and waits on until the fence signals or VK_ERROR_DEVICE_LOST.
// Flushes / forces a gate when serial is not submitted yet and timeout_ns > 0.
int vkn_mtf_wait(uint64_t serial, uint64_t timeout_ns);
// [fps 29.11] the calling thread's time spent in vkn_mtf_wait / vkn_mtf_wait_mark (and the ring wait of vkn_mtf_begin, which waits through it), ns
// since the thread started: the native frame's CPU time leaves out these GPU waits of its recording threads (hle_etr_vkn_frame.c)
uint64_t vkn_mtf_thread_wait_ns(void);
void vkn_mtf_poke(void);                    // a gate's word may have changed: submit what opened
// [5.5f.2 2.12] the GPU-waited gates (cfg.gpu_gate): set the ones whose word holds the value, force the ones closed for gate_ms - what any GPU
// poll does. The presenter calls it between the slices of its GPU waits (dm/gfx/vkn/vkn_qwait.h: vkQueueWaitIdle / its present fence), which
// it makes WITHOUT the queue lock: the cycle presenter (queue lock) -> GPU (gate) -> host event (this mutex) -> submitter (holds this mutex,
// waits for the queue lock) cannot close. The caller holds no lock of vkn_mtf's and not the queue lock.
void vkn_mtf_gate_tick(void);
// Records fn(cb, arg) into the prologue (the next submit runs it first). 0 = recorded, -1 = no device / failure.
typedef void (*vkn_mtf_pro_fn)(VkCommandBuffer cb, void *arg);
int vkn_mtf_prologue(vkn_mtf_pro_fn fn, void *arg);
// Presents `img` (resting in `rest`, `aspect` colour): everything queued before is submitted (gates waited for / forced), the image
// goes to TRANSFER_SRC, the presenter shows it, the prologue takes it back to `rest`. crop {x, y, w, h} (NULL / zero size = all).
// Returns the item serial covering the present's own submission (the acquire sync of this image; 0 = failed / no presenter).
uint64_t vkn_mtf_present(VkImage img, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageLayout rest, const int32_t crop[4], int interval);
// [apres 3.12] the mode of the last vkn_mtf_present: 1 = asynchronous (phase B left to the present thread), 0 = one presenter call; and whether
// cfg.apresent can work at all (the presenter has both phases and present_rest is on)
int vkn_mtf_apresent_mode(void);
int vkn_mtf_apresent_able(void);
// [Р27 3.12] Suspend / resume (the pause menu, the app in the background, the exit: the port's dm_gfx_suspend), "as the Switch does": the game
// stops at a frame boundary and the GPU holds no work that waits for the CPU. on = 1: from now on a present waits at its start until on = 0
// (a present already past its start finishes; the suspend waits for it), and a closed event gate is never submitted as a GPU wait (the CPU
// gate instead, its rules unchanged: submitted when its word holds the value / forced by a wait after gate_ms) - nothing new can leave the GPU
// waiting for a host signal while the game's threads stop on the frozen clock; GPU-waited gates already submitted and still closed wait for
// their signal (the game still runs until the caller freezes it) up to gate_wait_ms, then they are set by the host (counted, red); then every
// submit in flight is waited for (bounded: 2 s, then red). on = 0: presents go on, gates go to the GPU again, the items that waited behind
// a gate during the suspend are submitted (nothing is made again). Twice on = 1: the second drains again. From any thread that holds no lock
// of vkn_mtf's (the port: its dm-hold / lifecycle / exit threads). The report (may be NULL): what this call did.
typedef struct vkn_mtf_susp_report {
    uint32_t pres_waited;       // presents in flight at the start (waited for)
    uint32_t gates_closed;      // GPU-waited gates submitted and closed at the start
    uint32_t gates_signal;      // of them: opened by their word (the signal / a poll) while the suspend waited
    uint32_t gates_forced;      // of them: set by the host after gate_wait_ms
    uint32_t subs_drained;      // submits in flight waited for
    int idle;                   // 1 = nothing of ours in flight on the GPU at the end (or no device / the device lost)
    double gate_ms, drain_ms, total_ms;   // the gate wait, the fence drain, the whole call
    uint32_t released;          // on = 0: items submitted at the release (they waited behind a gate)
} vkn_mtf_susp_report;
int vkn_mtf_suspend(int on, uint32_t gate_wait_ms, vkn_mtf_susp_report *rep);
int vkn_mtf_suspended(void);   // 1 = between vkn_mtf_suspend(1) and (0)

// [2.13] Why a vkQueueSubmit happened (vkn_mtf_stats.submits_by / gate_forced_by): the engine's QueueFlush, the event signal that opened a
// gate (the gated tail of the frame), a present (its pump of what was queued / its own transition buffer), a wait on a serial not
// submitted yet, a begin of a buffer still listed, a full list / submit mode 0, the end of the tests.
enum { VKN_MTF_C_FLUSH, VKN_MTF_C_POKE, VKN_MTF_C_PRESENT, VKN_MTF_C_PRESENT_OWN, VKN_MTF_C_WAIT, VKN_MTF_C_BEGIN, VKN_MTF_C_QUEUE, VKN_MTF_C_FINI, VKN_MTF_C_N };
// [2.13] Fence marks: a VkEvent set by the GPU at a point of a recording (vkCmdSetEvent, ALL_COMMANDS: every command before it, in this and
// earlier submissions, has finished), so a sync fenced in the middle of a buffer (NVN CommandBufferFenceSync) is "done" when the GPU passed
// that point, not when the whole vkQueueSubmit carrying it finished. Up to VKN_MTF_MARKS a recording; the events are reset when their buffer is
// begun again (after its last submission finished). Outside a render pass only (the caller ends / defers). vkn_mtf_mark: 0 = recorded,
// *token set; -1 = none (no open buffer, all used, no device). vkn_mtf_mark_done: 1 = the GPU passed it (or the buffer was begun again since).
enum { VKN_MTF_MARKS = 4 };
int vkn_mtf_mark(uint32_t ctx, uint64_t *token);
int vkn_mtf_mark_done(uint64_t token);
// vkn_mtf_wait that is also done once the mark `token` is set (the gate sleeps check it, the fence wait goes in 0.25 ms slices); counted as one wait.
int vkn_mtf_wait_mark(uint64_t serial, uint64_t timeout_ns, uint64_t token);
typedef struct vkn_mtf_stats {
    uint64_t begins, ends, queued, flushes, submits, submit_bufs, early_flushes, ring_waits, ring_wait_ns, waits, wait_ns, wait_timeouts;
    uint64_t gates, gated_flushes, gate_opens_poke, gate_forced, prologues, prologue_cmds, presents, present_fail, begin_fail, submit_fail;
    uint64_t end_fail, queue_none, fence_timeouts, max_list;
    uint64_t submits_by[VKN_MTF_C_N], gate_forced_by[VKN_MTF_C_N];   // [2.13]
    uint64_t marks, marks_full, marks_done, presents_rest;            // [2.13] marks recorded / refused (all used) / found done by vkn_mtf_mark_done; presents from rest
    uint64_t waits_by_mark;                                           // [2.13] waits that ended by the mark before the submit's fence
    // [С4/1 fast28 26.11] submit results: failures by kind, the last failing VkResult, what the device-lost latch dropped
    uint64_t submit_lost, submit_other, lost_submits_dropped, lost_presents_dropped; int32_t last_fail, lost;
    // [ovl 27.11] the present's wait for a gated tail (ns, its pump loop), the presenter's own time (ns), stamps skipped (ring busy) / unreadable
    uint64_t present_gate_ns, present_call_ns, stamps_skipped, stamps_lost;
    // [pres 27.11] GPU-waited gates (cfg.gpu_gate): submitted closed, opened by the host on the signal (poke) / by a poll / forced after gate_ms,
    // closed time after their submit (sum, max since start), CPU-gate fallbacks (no events / buffer), prologue commands recorded while one was
    // closed (they run after that tail: before it at gpu_gate 0), presents that waited for a gate on the CPU (any mode)
    uint64_t gg_gates, gg_open_poke, gg_open_poll, gg_forced, gg_closed_ns, gg_closed_max_ns, gg_fallback, gg_pro_behind, presents_waited;
    uint64_t splits, split_fail, split_dropped, chained, chain_lost;   // [P3] vkn_mtf_split done / refused / dropped by a begin; chain items listed / lost
    // [5.5f.1 2.12] submits counted finished by a device loss (VK_ERROR_DEVICE_LOST anywhere: a latch); [5.5f.2] vkn_mtf_gate_tick calls (the
    // presenter's GPU waits without the queue lock). fence_timeouts above: submits not finished after the cap - still held, never done
    uint64_t fence_lost, gate_ticks;
    // [Р27 3.12] vkn_mtf_suspend: suspends, presents that waited at their start during one, gated buffers kept on the CPU gate because of one
    // (each counted once), GPU-waited gates set by the host at a suspend (their signal did not come within gate_wait_ms), submits drained,
    // suspends that ended with work still on the GPU (the drain cap), items submitted at the release
    uint64_t susp, susp_pres_waits, susp_cpu_gates, susp_gg_forced, susp_drained, susp_not_idle, susp_released;
    // [apres 3.12] the asynchronous present (cfg.apresent): presents by mode [0 one call, 1 async]; the caller's time in the presenter (ns, by mode:
    // the whole call / phase A); its waits at a present's start for the previous phase B (count, ns); phase B on the present thread (ns, max, count);
    // the hand-off (phase A's return -> phase B's start, ns, max); submits of the next frame that waited for the previous phase B (count, ns) and
    // that went while one was still pending (the wait's 100 ms cap or a path without the wait: should be 0); phase B failures; A/B switches
    uint64_t apr_pres[2], apr_call_ns[2], apr_room_waits, apr_room_ns, apr_b, apr_b_ns, apr_b_max_ns, apr_hand_ns, apr_hand_max_ns;
    uint64_t apr_order_waits, apr_order_ns, apr_order_miss, apr_fail, apr_switches;
} vkn_mtf_stats;
// [ovl 27.11] The frame timeline (dm/host/hle_etr_vkn_tline.c): events of the queue. SUBMIT under the queue state's mutex (a = the newest item serial it
// carries, b = buffers | cause << 32, t = CPU ns just before vkQueueSubmit); PRESENT_CALL / PRESENT_DONE around the presenter (a = the present's serial,
// b = its result), not under the mutex. fn must be cheap and must not call vkn_mtf.
enum { VKN_MTF_TL_SUBMIT = 1, VKN_MTF_TL_PRESENT_CALL = 2, VKN_MTF_TL_PRESENT_DONE = 3 };
// [pres 27.11] in SUBMIT's cause (b >> 32) and vkn_mtf_stamp.cause: the submit carries a tail whose event gate the GPU waits for (cfg.gpu_gate)
enum { VKN_MTF_TL_CAUSE_GPU_TAIL = 0x10000 };
typedef void (*vkn_mtf_tl_fn)(int ev, uint64_t a, uint64_t b, uint64_t t_ns);
void vkn_mtf_set_tl(vkn_mtf_tl_fn fn);
// [ovl 27.11] GPU times of finished submits (cfg.stamps): each one once, oldest first. gpu_* are GPU ns (ticks x timestampPeriod, the GPU's own clock).
// [gidle 3.12] gpu_cp_ns: a TOP_OF_PIPE stamp right before the begin stamp: when the GPU's command processor reached this submit (no wait for the
// work before it; Turnip: the always-on counter read by the CP, no WFI), so "the submit reached the GPU late" and "the GPU was still busy with the
// work before it" tell apart (gpu_begin_ns is BOTTOM_OF_PIPE: everything before has finished). 0 = not stamped.
typedef struct vkn_mtf_stamp { uint64_t last, cpu_ns, gpu_begin_ns, gpu_end_ns; uint32_t nbuf, cause; uint64_t gpu_cp_ns; } vkn_mtf_stamp;
int vkn_mtf_stamps_take(vkn_mtf_stamp *out, int cap);
// [С4/1 fast28 26.11] The first failing vkQueueSubmit (or present) calls fn ONCE (under the queue state's mutex: fn must not call vkn_mtf;
// it logs): the VkResult, the contexts whose buffers that submit carried (bit mask; 0 = a submit of no context: prologue / present),
// what (0 submit, 1 present). lost_stop 1: after VK_ERROR_DEVICE_LOST nothing is submitted or presented any more (items count as done,
// the present sleeps a frame) - no endless failing frames, one red line. Names: vkn_mtf_result_name. [5.5f.1 2.12] Whatever lost_stop says,
// VK_ERROR_DEVICE_LOST (a submit, the present, a fence wait) latches the completion model: submits in flight count as finished.
typedef void (*vkn_mtf_fail_fn)(int result, uint32_t ctx_mask, int what);
void vkn_mtf_set_fail_hook(vkn_mtf_fail_fn fn, int lost_stop);
int vkn_mtf_lost(void);
const char *vkn_mtf_result_name(int r);
void vkn_mtf_stats_get(vkn_mtf_stats *s);
// Host tests: the order of the last submits (buffers per submit), and a way back to a fresh state.
uint32_t vkn_mtf_last_submit(VkCommandBuffer *cbs, uint32_t cap);   // buffers of the newest vkQueueSubmit, prologue first
void vkn_mtf_fini(void);                    // waits for everything, destroys the objects (tests)

#ifdef __cplusplus
}
#endif
#endif
