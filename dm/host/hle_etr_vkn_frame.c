// [ETERNAL route B] Package 2.1 (docs/NATIVE_PLAN_2026-11-25.md 2.2, 3.2, 3.10; docs/native/ETR-MAP-3.md 3): the frame and the submit of
// our own driver, DM_VK_NATIVE=1 only. main = main.raw of update v983040. The game side of dm/gfx/vkn/vkn_mtf.c (frame list, serials,
// gates, prologue, present) and the owner of the recorder interface (hle_etr_vkn_rec.h).
//
// The engine's frame (ETR-MAP-3 3.1) and what each NVN entry does here (native entries: hle_etr_vkn.c puts them in place of the HLE
// function under the big-stack / trace wrappers, so they run on the host stack like any NVN entry):
//   nvnCommandBufferBeginRecording   W_BeginRec 0x3289658 / the frame start 0x33015e0 for the 13 contexts: the HLE function still runs
//                                     (its command-memory bookkeeping stays consistent, the HLE entries we do not serve yet record into
//                                     it harmlessly - nothing translates them), then vkn_mtf_begin(context, ring slot) -> the recorder.
//                                     The context comes from the buffer's address: the NVNcommandBuffer lives inside the context
//                                     (ctx+0x738 slot 0, ctx+0x868 slot 1), the 13 context pointers are the globals main+0x788ab20 + 8*i.
//   nvnCommandBufferEndRecording     W_EndSubmit 0x328cd04: vkn_rpass closes, vkEndCommandBuffer; the HLE's handle is returned (and
//                                     remembered: the submit names the buffer by it).
//   nvnQueueSubmitCommands           W_EndSubmit, one handle a call, 13 in array order: vkn_mtf_queue (DM_VK_NATIVE_SUBMIT=1: into the
//                                     frame list; 0: vkQueueSubmit now). A handle of no context (a buffer outside the 13) goes to the
//                                     HLE's submit (the old path executes it; counted).
//   nvnQueueFenceSync                slot syncs after every submit, the frame sync after the 13 (0x32982c0): the sync = the newest
//                                     serial queued (sync_t.fenced = 2 marks ours, .fence = the serial).
//   nvnCommandBufferFenceSync        (the query rings 0x3302870.., 0x32d6a30): the sync = the serial of this recording's buffer, set
//                                     when it is queued (pending until then).
//   nvnQueueFlush                    0x32982dc: vkn_mtf_flush - the ONE vkQueueSubmit of the frame list.
//   nvnSyncWait                      W_RingWait 0x328891c (slot), 0x3299054 (the frame two back), 0x33029d0 (queries), ...: ours -> the
//                                     serial's fence (a serial not yet submitted is flushed first: no wait can hang on the list);
//                                     never fenced -> signalled (the HLE's DOOM rule); fenced by the HLE -> the HLE function.
//   nvnQueueWaitSync                 the acquire sync on the GPU: our syncs are earlier submits of the one queue: nothing to wait for.
//   nvnCommandBufferWaitEvent        0x3297c34 (END_FRAME, before the 13 submits; the CPU job 0x33a7490 signals after them): a GATE
//                                     of the recording (vkn_mtf_gate): it is not submitted before the event holds the value.
//   nvnEventSignal                   (alongside wrapper: the HLE function first) vkn_mtf_poke: a gated buffer whose event opened goes.
//   nvnWindowAcquireTexture          the next window texture (round robin, as the HLE); its sync = the serial of its last present.
//                                     [pace 26.11] blocks (sleeps) until the texture's display slot + one period, as the HLE's
//                                     (hle_etr_vkn_pace.c, DM_VK_NATIVE_PACE): without it fast28 ran the engine at 75-120 frames a second.
//   nvnQueuePresentTexture           0x32937f0: our image of the window texture (hle_etr_vkn_tex.c) is presented (vkn_mtf_present ->
//                                     dm_vk_present_image, android/vulkan_present.cpp, the old path's presenter: pacing, swapchain);
//                                     an image no pass wrote is zero-filled first (black). The HLE's frame counter moves on
//                                     (dm_nvn_frame_mark: its host command segments are reclaimed by frame).
// [2.6 26.11] ReportValue / ReportCounter / ResetCounter / SetRenderEnable(Conditional) are package 2.6's (hle_etr_vkn_vis.c): the
// begin / end of every recording calls it (query pools reset, results written before vkEndCommandBuffer).
//
// [2.13 26.11] Fence marks (С4/1: the StreamUpload job 0x33a717c waited 190 ms a second at main+0x33a7318). The engine fences the staging slot
// of its stream uploads with a CommandBufferFenceSync at the START of the frame (0x329b06c, context MAIN: "the GPU has finished the previous
// frame", the slot's copies were in its END_FRAME); 2.1 made such a sync done only when the whole vkQueueSubmit carrying MAIN finished - the
// first 12 contexts of the frame - so the job waited a whole frame of GPU work longer than on Switch. Now a CommandBufferFenceSync of our
// recording sets a VkEvent at its place (vkn_mtf_mark; outside a render pass: a sync fenced inside one is marked at the end of the buffer,
// after the pass closes) and nvnSyncWait polls it (the submit fence stays the upper bound). The present (DM_VK_NATIVE_PRESENT_REST): the
// presenter takes the window image in its resting layout (dm_vk_present_image_rest, android/vulkan_present.cpp), so the present has no
// vkQueueSubmit of ours (С4/1: 3 a frame = the head at QueueFlush + the gated END_FRAME at the event signal + this one).
// Switches (read once at install):
//   DM_VK_NATIVE_SUBMIT   1 (default) one vkQueueSubmit of the frame list at the engine's QueueFlush; 0 = one per buffer, as the game
//   DM_VK_NATIVE_GATE_MS  50: a closed event gate somebody needs (a wait, the present, the next flush) is forced open after this (red)
//   DM_VK_NATIVE_FENCEMARK [2.13] 1 (default): CommandBufferFenceSync signals where it is recorded (a VkEvent); 0 = at the end of its submit (2.1)
//   DM_VK_NATIVE_PRESENT_REST [2.13] 1 (default): present from the resting layout, no submit of ours; 0 = the transition submit + prologue (2.1)
//   DM_VK_NATIVE_PRESENT_NOWAIT [pres 27.11] 1 (default): END_FRAME's event wait is waited for by the GPU (vkn_mtf cfg.gpu_gate: the gated tail
//                         goes with the QueueFlush's vkQueueSubmit behind a vkCmdWaitEvents on a VkEvent the host sets in EventSignal), so the
//                         present never waits on the game thread for the signal (Switch: the GPU front end waits, the CPU goes on). Same GPU
//                         order, same images; prologue entries recorded between the flush and the signal now run after the tail (census
//                         "behind a closed gate"; the StreamUpload job's own fills already did: they are made when it returns). 0 = the CPU gate
//                         (the present loops in 0.2 ms sleeps until the signal, the tail is a second vkQueueSubmit at the signal).
//   DM_VK_NATIVE_GPUIDLE [gidle 3.12] 0 (default; a diagnostic, switches the timeline on): "[vkn] timeline/10s gpu idle [gidle]" - the GPU between the
//                         end of a frame and the begin of the next one cut into the present's arrival / its own work (RCAS + blit) / the next head late by
//                         the CPU / in time but reached by the command processor later / drains, plus kgsl's whole-GPU busy share (hle_etr_vkn_tline.c;
//                         the presenter's stamps: android/vulkan_present.cpp; the CP stamps: vkn_mtf's stamp pairs)
//   DM_VK_NATIVE_HOLD [Р27 3.12] 1 (default): the pause menu / the background / the exit (gfx/nvn/nvn_host.c dm_gfx_suspend -> etr_vkn_gfx_suspend
//                         below -> vkn_mtf_suspend) stop route B's frame "as the Switch does": presents wait at their start until the release (the
//                         frame boundary; the HLE's gfx_enter never saw route B's entries), no closed gate goes to the GPU as a GPU wait while
//                         held, END_FRAME's GPU-waited gate already submitted waits for its signal (the game still runs: the clock freezes after
//                         this) up to DM_VK_NATIVE_HOLD_GATE_MS (200), then the host sets it (red), and every submit in flight finishes - before
//                         the clock stops. Before (3.12, three crashes): a pause between the QueueFlush and the job's EventSignal left the GPU in
//                         vkCmdWaitEvents for the whole pause; the kernel driver's 2 s hang timeout reset it: VK_ERROR_DEVICE_LOST. The translator's
//                         drain (x_drain / mtl_drain: a no-op on route B, a red line) is not called. 0 = as before.
//   DM_VK_NATIVE_APRESENT [apres 3.12] 1 (default): the asynchronous present (vkn_mtf cfg.apresent): nvnQueuePresentTexture returns once the present's
//                         own GPU work is submitted (window checks, acquire, RCAS + copy / blit, vkQueueSubmit on this thread); vkQueuePresentKHR (~0.9 ms
//                         in the driver / the compositor's queue on the phone, gidle 3.12), the ADPF report and the pacing time go to vkn_mtf's present
//                         thread, so the next frame's MAIN begins ~1 ms earlier. Order as on the Switch: the present's work is queued before the next
//                         frame's, its vkQueuePresentKHR before the next frame's first submit and before the next acquire; Р27 waits for it. Needs
//                         DM_VK_NATIVE_PRESENT_REST=1 and the presenter's two phases (else as 0, said at install). 0 = one presenter call (as before).
//   DM_VK_NATIVE_APRESENT_AB [apres 3.12] <s> (default 0): A/B on the fly with APRESENT=1 - asynchronous in even periods of s seconds, synchronous in odd
//                         ones (a line at every switch; "[vkn] apresent/10s" splits its numbers by mode) - for the owner's free play in combat.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mt.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_mprof.h"   // [2.8] the profiler's recording hooks
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_prof.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_tex.h"
#include "hle_etr_vkn_rec_ops.h"   // [2.3] etr_vkn_ops_end_of_frame (package 2.5)
#include "hle_etr_vkn_pace.h"      // [pace 26.11] the window's pacing (acquire / present) and the present's statistics
#include "hle_etr_vkn_tick.h"      // [owner 26.11: no frame cap] the game speed census (the engine's adaptive tick)
#include "hle_etr_vkn_tline.h"     // [ovl 27.11] the frame timeline (DM_VK_NATIVE_TIMELINE)
#include "hle_etr_vkn_ctx.h"       // [P3] recorder indices (chunk recorders after the 13)
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = 13, CTX_GLOBALS = 0x788ab20, CB_SLOT0 = 0x738, CB_SLOT1 = 0x868, SYNC_OURS = 2, FS_MAX = 16 };
static const uint64_t SERIAL_PENDING = 0x7fffffffffffffffull;
// the frame boundary of the present service (gfx/nvn/nvn_present.c since 7.3б: frame counter, per-frame dumps, host command segments reclaimed by frame); weak: tests
extern void dm_nvn_frame_mark(void) __attribute__((weak));
// [2.6] package 2.6 (hle_etr_vkn_vis.c, hle_etr_vkn_vis.h); weak: host tests without it
void etr_vkn_vis_rec_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot) __attribute__((weak));
void etr_vkn_vis_rec_split_begin(etr_vkn_rec *r, VkCommandBuffer cb, uint32_t slot, uint32_t tail) __attribute__((weak));
void etr_vkn_shc_event(int ctx, int ev) __attribute__((weak));            // [4.6 27.11] hle_etr_vkn_shcache.c: held shadow draws go in before the close
void etr_vkn_shc_rec_begin(int ctx, uint32_t slot) __attribute__((weak));
void etr_vkn_vis_rec_end(etr_vkn_rec *r) __attribute__((weak));
void etr_vkn_fsprog_rec_begin(int ctx, VkCommandBuffer cb, uint32_t slot, uint64_t frame) __attribute__((weak));   // [5.20 V0 1.12] hle_etr_vkn_fsprog.c
void etr_vkn_fsprog_rec_end(int ctx) __attribute__((weak));
void etr_vkn_fsprog_chunk_begin(int ctx, VkCommandBuffer cb, uint32_t slot, int parent) __attribute__((weak));   // [5.20 V0b 2.12] the chunks and the tail too
void etr_vkn_fsprog_rec_switch(int ctx, VkCommandBuffer cb) __attribute__((weak));
void etr_vkn_fsprog_pass_end(int ctx) __attribute__((weak));

struct etr_vkn_rec {
    int ctx; uint32_t slot; int rec;    // rec: recording natively (between our begin and end)
    VkCommandBuffer cb; vkn_rp_rec *rp;
    NVNcommandHandle handle;            // the HLE handle of the last ended recording (the submit names it)
    sync_t *fs[FS_MAX]; uint32_t nfs;   // CommandBufferFenceSync of this recording: fenced with its serial at the queue
    sync_t *pm[FS_MAX]; uint32_t npm;   // [2.13] the ones fenced inside a render pass: marked at the end of the buffer
    uint64_t serial;                    // [С4/1 26.11] this recording's number (etr_vkn_rec_serial): the ring of 2 gives cb back every other one
    uint8_t vis_pend;                   // [5.15з 2.12] a chunk recorder whose visibility begin waits for its own thread (etr_vkn_rec_chunk_start)
};
static _Atomic uint64_t g_rec_serial;   // [С4/1] numbers of the recordings of all contexts (the first is 1)
static int g_recid = 1;                 // [С4/1] DM_VK_NATIVE_RECID: 1 = the caches of "what is bound in this recording" key on the serial too
static etr_vkn_rec g_rec[ETR_CTX_REC];   // [P3] the 13 + the chunk recorders (hle_etr_vkn_parrec.c)
static int g_on, g_submit = 1, g_gate_ms = 50, g_fmark = 1, g_prest = 1;   // [2.13] g_fmark: DM_VK_NATIVE_FENCEMARK, g_prest: DM_VK_NATIVE_PRESENT_REST
static int g_nowait = 1;   // [pres 27.11] DM_VK_NATIVE_PRESENT_NOWAIT
static int g_hold = 1, g_hold_gate_ms = 200;   // [Р27 3.12] DM_VK_NATIVE_HOLD, DM_VK_NATIVE_HOLD_GATE_MS
static int g_apres = 1, g_apres_ab;            // [apres 3.12] DM_VK_NATIVE_APRESENT, DM_VK_NATIVE_APRESENT_AB
// [apres 3.12] the census of "[vkn] apresent/10s", by the present's mode (0 one call, 1 async): the next frame's MAIN begin after the present's return
// (us: n, sum, sum of squares, min), the interval between two presents of the same mode (us: n, sum). The game thread writes, the census reads.
static _Atomic uint64_t g_apr_ret, g_apr_prev;   // the last present's return (ns, 0 = taken by a MAIN begin) | its mode << 63; the one before (ns)
static _Atomic uint64_t c_apr_hd_n[2], c_apr_hd_us[2], c_apr_hd_sq[2], c_apr_hd_min[2], c_apr_iv_n[2], c_apr_iv_us[2];
static void apr_note_ret(void) {   // n_present, right after vkn_mtf_present
    const uint64_t t = vkn_now_ns(), m = (uint64_t)(vkn_mtf_apresent_mode() != 0), pv = atomic_exchange_explicit(&g_apr_prev, t | m << 63, RLX);
    if (pv && (pv >> 63) == m) { const uint64_t p0 = pv & ~(1ull << 63); if (t > p0 && t - p0 < 1000000000ull) { atomic_fetch_add_explicit(&c_apr_iv_n[m], 1, RLX); atomic_fetch_add_explicit(&c_apr_iv_us[m], (t - p0) / 1000, RLX); } }
    atomic_store_explicit(&g_apr_ret, t | m << 63, RLX);
}
static void apr_note_head(void) {   // n_begin of MAIN: the frame's head
    const uint64_t r = atomic_exchange_explicit(&g_apr_ret, 0, RLX); if (!r) return;
    const uint64_t m = r >> 63, t0 = r & ~(1ull << 63), t = vkn_now_ns();
    if (t <= t0 || t - t0 >= 1000000000ull) return;
    const uint64_t us = (t - t0) / 1000;
    atomic_fetch_add_explicit(&c_apr_hd_n[m], 1, RLX); atomic_fetch_add_explicit(&c_apr_hd_us[m], us, RLX); atomic_fetch_add_explicit(&c_apr_hd_sq[m], us * us, RLX);
    uint64_t mn = atomic_load_explicit(&c_apr_hd_min[m], RLX);
    while ((!mn || us + 1 < mn) && !atomic_compare_exchange_weak_explicit(&c_apr_hd_min[m], &mn, us + 1, RLX, RLX)) {}
}
// [5.15з 2.12] DM_VK_NATIVE_PARREC_VISBEGIN=1 (default): a chunk recorder's visibility begin (the counter's feedback of the slot's last
// recording - hle_etr_vkn_pre2.c, ~1400 records a shading chunk - the HiZ flags, the counter's arm dispatch) runs on the chunk's own thread
// at its start (etr_vkn_rec_chunk_start, hle_etr_vkn_parrec.c run_chunk), the chunks at once, instead of one after the other on the
// engine's thread before any chunk may start (fast63: ~0.25 ms a shading chunk, x3 before the go). Nothing is recorded into a chunk's
// buffer between its begin and its start (the forks copy state only), so the buffer's commands are the same. =0: at the begin (as before).
static int g_chunk_vis = 1;
static const uint8_t *g_base; static uint64_t g_size;
static uint64_t g_cbaddr[ETR_CTX_REC][2]; static _Atomic int g_found;
static _Atomic int g_nrec = CTX_N;   // [P3] contexts ctx_of looks at: 13, or all once a shadow is registered
static pthread_mutex_t g_scan_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_pres_serial[4];
static _Atomic uint64_t c_begin_other, c_submit_other, c_fs_other, c_wait_hle, c_wait_never, c_present_noimg, c_presents, c_acquires, c_begin_fail, c_fs_full, c_gate_other;
static _Atomic uint64_t g_frames;
uint64_t etr_vkn_frame_presents(void);   // [3.5 26.11] presents so far (hle_etr_vkn_vis.c: the frame class of DM_VK_NATIVE_VIS_AB)
uint64_t etr_vkn_frame_presents(void) { return atomic_load_explicit(&g_frames, memory_order_relaxed); }
static _Atomic uint64_t c_mark_now, c_mark_late, c_mark_none, c_mark_early, c_mark_polls, c_mark_lost;   // [2.13]

// ---- [fps 29.11] the frame's CPU time (the on-screen counter's C, the [drs] mode; KB FE-FPS3): from MAIN's begin (the frame start
// 0x33015e0) to the frame's last nvnQueueFlush (the one vkQueueSubmit of the 13 contexts: the last of the frame's work handed to the GPU;
// the gated END_FRAME tail is already in that submit), minus the GPU waits inside that window of the threads that record the frame: the ring
// waits of vkn_mtf_begin and the engine's nvnSyncWait that block (vkn_mtf_thread_wait_ns: the waits' own clock reads, no new ones). A thread
// counts as a frame thread when it began / ended a context or a chunk or flushed in this frame or the previous one (thread #2 of the
// timeline, a SyncWait thread that records nothing, is not on the frame's path). Present, acquire and pacing come after the flush.
// Cost: one clock read at MAIN's begin and one a flush, a thread-local store at the other entries. Finalised at the next MAIN begin; read
// by the present (hle_etr_vkn_pace.c -> hle_nvn.c dm_frame_cpu_feed). The 10 s line "[vkn] cpu/10s" gives the window and the waits taken out.
static __thread uint64_t t_cpu_ep;   // the frame (g_cpu_ep) this thread last did frame work in
static _Atomic uint64_t g_cpu_ep, g_cpu_t0, g_cpu_flush, g_cpu_wait, g_cpu_wflush, g_cpu_last, g_cpu_n;
static _Atomic uint64_t c_cpu_win, c_cpu_waits, c_cpu_frames, c_cpu_nofl;
static inline void cpu_mark(void) { t_cpu_ep = atomic_load_explicit(&g_cpu_ep, RLX); }
static inline void cpu_wait_add(uint64_t w0) {   // a wait of this thread since w0 (vkn_mtf_thread_wait_ns) inside the frame
    const uint64_t d = vkn_mtf_thread_wait_ns() - w0;
    if (d && t_cpu_ep + 1 >= atomic_load_explicit(&g_cpu_ep, RLX)) atomic_fetch_add_explicit(&g_cpu_wait, d, RLX);
}
static void cpu_frame_start(void) {   // MAIN's begin
    const uint64_t t = vkn_now_ns(), t0 = atomic_exchange_explicit(&g_cpu_t0, t, RLX), fl = atomic_load_explicit(&g_cpu_flush, RLX);
    const uint64_t w = atomic_load_explicit(&g_cpu_wflush, RLX);
    atomic_store_explicit(&g_cpu_wait, 0, RLX); atomic_store_explicit(&g_cpu_wflush, 0, RLX);
    atomic_fetch_add_explicit(&g_cpu_ep, 1, RLX); cpu_mark();
    if (!t0) return;
    if (fl <= t0 || fl > t) { atomic_fetch_add_explicit(&c_cpu_nofl, 1, RLX); return; }   // no flush in the frame
    const uint64_t win = fl - t0, ww = w < win ? w : win;
    atomic_store_explicit(&g_cpu_last, win - ww, RLX); atomic_fetch_add_explicit(&g_cpu_n, 1, memory_order_release);
    atomic_fetch_add_explicit(&c_cpu_win, win, RLX); atomic_fetch_add_explicit(&c_cpu_waits, ww, RLX); atomic_fetch_add_explicit(&c_cpu_frames, 1, RLX);
}
// [5.11 30.11] the frame being recorded: MAIN's begin (ns, CLOCK_MONOTONIC; 0 = no frame yet) and its number (hle_etr_vkn_parrec.c's
// phase timeline "parrec/10s phases": when the chunk phases run, from the frame start)
uint64_t etr_vkn_frame_cpu_t0(uint64_t *ep);
uint64_t etr_vkn_frame_cpu_t0(uint64_t *ep) { if (ep) *ep = atomic_load_explicit(&g_cpu_ep, RLX); return atomic_load_explicit(&g_cpu_t0, RLX); }
uint64_t etr_vkn_frame_cpu_last(double *ms) {   // hle_etr_vkn_rec.h
    const uint64_t n = atomic_load_explicit(&g_cpu_n, memory_order_acquire);
    *ms = n ? (double)atomic_load_explicit(&g_cpu_last, RLX) / 1e6 : -1.0;
    return n;
}

// ---- [2.13] the fence marks of syncs: sync -> token (open addressing, the engine has a few dozen syncs a frame); a QueueFenceSync or a mark-less
// CommandBufferFenceSync of the same sync clears its entry ----
enum { SM_BITS = 10, SM_N = 1 << SM_BITS };
static struct { _Atomic uintptr_t s; _Atomic uint64_t t; } g_sm[SM_N];
static uint32_t sm_h(uintptr_t p) { return (uint32_t)(((uint64_t)p >> 4) * 0x9e3779b97f4a7c15ull >> (64 - SM_BITS)); }
static void sm_put(const void *sy, uint64_t tok) {   // tok 0 = clear
    const uintptr_t k = (uintptr_t)sy;
    for (uint32_t i = sm_h(k), n = 0; n < SM_N; n++, i = (i + 1) & (SM_N - 1)) {
        uintptr_t v = atomic_load_explicit(&g_sm[i].s, memory_order_acquire);
        if (v == k) { atomic_store_explicit(&g_sm[i].t, tok, memory_order_release); return; }
        if (!v) {
            if (!tok) return;
            if (atomic_compare_exchange_strong(&g_sm[i].s, &v, k) || v == k) { atomic_store_explicit(&g_sm[i].t, tok, memory_order_release); return; }
        }
    }
    if (tok) atomic_fetch_add_explicit(&c_mark_lost, 1, RLX);
}
static uint64_t sm_get(const void *sy) {
    const uintptr_t k = (uintptr_t)sy;
    for (uint32_t i = sm_h(k), n = 0; n < SM_N; n++, i = (i + 1) & (SM_N - 1)) {
        const uintptr_t v = atomic_load_explicit(&g_sm[i].s, memory_order_acquire);
        if (!v) return 0;
        if (v == k) return atomic_load_explicit(&g_sm[i].t, memory_order_acquire);
    }
    return 0;
}
static void mark_sync(etr_vkn_rec *r, sync_t *o, int late) {   // a VkEvent at this point of r's buffer (outside a pass) for sync o
    uint64_t tok = 0;
    if (vkn_mtf_mark((uint32_t)r->ctx, &tok) == 0) { sm_put(o, tok + 1); atomic_fetch_add_explicit(late ? &c_mark_late : &c_mark_now, 1, RLX); }   // (+1: a token may be 0)
    else { sm_put(o, 0); atomic_fetch_add_explicit(&c_mark_none, 1, RLX); }
}

int etr_vkn_frame_submit_level(void) { return g_submit; }

// ---- the recorder of a command buffer ----
static void ctx_scan(void) {
    if (atomic_load_explicit(&g_found, memory_order_acquire) == CTX_N || !g_base) return;
    pthread_mutex_lock(&g_scan_mu);
    int n = 0;
    for (int i = 0; i < CTX_N; i++) {
        if (!g_cbaddr[i][0]) {
            const uint64_t p = __atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE);
            if (p) { __atomic_store_n(&g_cbaddr[i][1], p + CB_SLOT1, __ATOMIC_RELAXED); __atomic_store_n(&g_cbaddr[i][0], p + CB_SLOT0, __ATOMIC_RELEASE); }
        }
        n += g_cbaddr[i][0] != 0;
    }
    atomic_store_explicit(&g_found, n, memory_order_release);
    pthread_mutex_unlock(&g_scan_mu);
}
// [5.15з 2.12] the answer by the address's hash: (context << 1 | slot) + 1 of the last address found in that slot (0 = none), checked against
// g_cbaddr (an address once known stays: g_cbaddr entries are set once, never moved) - one byte and one word instead of the walk over all
// 21 recorders (2 acquire loads each; the chunks, where the draws are, sit at the end): ~21 k walks a frame (Fable review 7, 0.78 %).
// A stale or raced hint only falls back to the walk. DM_VK_NATIVE_RECCUR=0: the walk always.
enum { CBH_BITS = 8 };
static _Atomic uint8_t g_cbh[1u << CBH_BITS];
static int g_cbh_on = 1;
static inline uint32_t cbh_of(uint64_t a) { return (uint32_t)((a >> 4 ^ a >> 12 ^ a >> 20) & ((1u << CBH_BITS) - 1)); }
// context << 1 | slot, -1 = not a context buffer
static int ctx_of(const void *cb, int may_scan) {
    const uint64_t a = (uint64_t)(uintptr_t)cb;
    if (g_cbh_on && a) {
        const uint32_t v = atomic_load_explicit(&g_cbh[cbh_of(a)], memory_order_relaxed);
        if (v && __atomic_load_n(&g_cbaddr[(v - 1) >> 1][(v - 1) & 1], __ATOMIC_ACQUIRE) == a) return (int)v - 1;
    }
    const int nr = atomic_load_explicit(&g_nrec, memory_order_acquire);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nr; i++) {
            const uint64_t s0 = __atomic_load_n(&g_cbaddr[i][0], __ATOMIC_ACQUIRE);
            int v = -1;
            if (a == s0 && s0) v = i << 1;
            else if (s0 && a == __atomic_load_n(&g_cbaddr[i][1], __ATOMIC_RELAXED)) v = i << 1 | 1;
            if (v < 0) continue;
            if (g_cbh_on) atomic_store_explicit(&g_cbh[cbh_of(a)], (uint8_t)(v + 1), memory_order_relaxed);
            return v;
        }
        if (!may_scan || pass) break;
        ctx_scan();
    }
    return -1;
}
etr_vkn_rec *etr_vkn_rec_cur(void *nvn_cmdbuf) {
    if (!g_on) return NULL;
    const int v = ctx_of(nvn_cmdbuf, 0);
    if (v < 0) return NULL;
    etr_vkn_rec *r = &g_rec[v >> 1];
    if (!(r->rec && r->slot == (uint32_t)(v & 1))) return NULL;
    etr_tl_rec(r->ctx);   // [ovl 27.11] (one branch when the timeline is off)
    return r;
}
etr_vkn_rec *etr_vkn_rec_of(int i) { return g_on && i >= 0 && i < ETR_CTX_REC ? &g_rec[i] : NULL; }
// ---- [P3] chunk recorders (hle_etr_vkn_parrec.c) ----
void etr_vkn_frame_shadow(int i, uint64_t cb0, uint64_t cb1) {   // the NVN command buffers of chunk recorder i's shadow context (its two ring slots)
    if (i < ETR_CTX_CHUNK0 || i >= ETR_CTX_REC) return;
    __atomic_store_n(&g_cbaddr[i][1], cb1, __ATOMIC_RELAXED); __atomic_store_n(&g_cbaddr[i][0], cb0, __ATOMIC_RELEASE);
    atomic_store_explicit(&g_nrec, ETR_CTX_REC, memory_order_release);
}
// Recorder i records on its parent's ring slot (the parent's state is forked into it by the caller); NULL = refused / no buffer.
etr_vkn_rec *etr_vkn_rec_chunk_begin(etr_vkn_rec *p, int i) {
    if (!g_on || !p || !p->rec || i < ETR_CTX_CHUNK0 || i >= ETR_CTX_REC) return NULL;
    etr_vkn_rec *r = &g_rec[i];
    if (r->rec) return NULL;
    cpu_mark(); const uint64_t w0 = vkn_mtf_thread_wait_ns();   // [fps 29.11]
    const VkCommandBuffer cb = vkn_mtf_begin((uint32_t)i, p->slot);
    cpu_wait_add(w0);
    r->slot = p->slot; r->nfs = 0; r->npm = 0;
    if (!cb) { atomic_fetch_add_explicit(&c_begin_fail, 1, RLX); return NULL; }
    r->serial = atomic_fetch_add_explicit(&g_rec_serial, 1, RLX) + 1;
    r->cb = cb; vkn_rp_rec_begin(r->rp, cb, p->slot); r->rec = 1;
    if (vkn_mprof_level() >= 1) vkn_mprof_rec_begin((uint32_t)i, p->slot, cb, atomic_load_explicit(&g_frames, RLX));   // [fps 29.11] (level 0: the parent covers it)
    vkn_rp_rec_inherit(r->rp, p->rp);   // [P3 fast36] the engine may skip SetRenderTargets in the chunk (its cache in the copied context)
    if (etr_vkn_fsprog_chunk_begin) etr_vkn_fsprog_chunk_begin(i, cb, p->slot, p->ctx);   // [5.20 V0b 2.12] armed with its parent (no pass open yet)
    r->vis_pend = 0;
    if (g_chunk_vis) r->vis_pend = 1;   // [5.15з] (at its start, on its thread)
    else if (etr_vkn_vis_rec_begin) etr_vkn_vis_rec_begin(r, cb, p->slot);
    return r;
}
// [5.15з 2.12] the chunk's thread, right before the engine draws into it: its visibility begin (DM_VK_NATIVE_PARREC_VISBEGIN)
void etr_vkn_rec_chunk_start(etr_vkn_rec *r) {
    if (!r || !r->rec || !r->vis_pend) return;
    r->vis_pend = 0;
    if (etr_vkn_vis_rec_begin) etr_vkn_vis_rec_begin(r, r->cb, r->slot);
}
// Ends chunk recorder r (its buffer waits for the parent's split); its fenced syncs go to the parent (fenced at the parent's queue: later, never early).
int etr_vkn_rec_chunk_end(etr_vkn_rec *r, etr_vkn_rec *p) {
    if (!r || !r->rec || !p) return -1;
    cpu_mark();   // [fps 29.11]
    vkn_rp_rec_close(r->rp);
    for (uint32_t j = 0; j < r->npm; j++) mark_sync(r, r->pm[j], 1);
    r->npm = 0;
    if (etr_vkn_fsprog_rec_end) etr_vkn_fsprog_rec_end(r->ctx);   // [5.20 V0b 2.12] (no pass open: its spans ended with the pass)
    if (r->vis_pend) r->vis_pend = 0;   // [5.15з] (never started: a split that gave up - its visibility never began)
    else if (etr_vkn_vis_rec_end) etr_vkn_vis_rec_end(r);
    if (vkn_mprof_level() >= 1) vkn_mprof_rec_close((uint32_t)r->ctx, r->cb);   // [fps 29.11] its bottom stamp (no pass open)
    r->rec = 0;
    const int rc = vkn_mtf_end((uint32_t)r->ctx);
    for (uint32_t j = 0; j < r->nfs; j++) { if (p->nfs < FS_MAX) p->fs[p->nfs++] = r->fs[j]; else { atomic_fetch_add_explicit(&c_fs_full, 1, RLX); r->fs[j]->fence = vkn_mtf_queued() + CTX_N; } }
    r->nfs = 0;
    return rc;
}
// The parent's recording goes on in a new buffer after the chunks ins[0..n-1] (vkn_mtf_split): part A ends here (the pass, its clears,
// the held / merged draws, pending fence marks, the visibility results); the new buffer gets a new recording serial (the per-recording
// caches of 2.2 / 2.3 / 2.5 are forked by the caller). 0 = ok; -1 = refused before anything changed; -2 = the recording is lost (red).
int etr_vkn_rec_split(etr_vkn_rec *p, const uint32_t *ins, uint32_t n, uint32_t tail) {
    if (!g_on || !p || !p->rec) return -1;
    vkn_rp_rec_switch(p->rp, VK_NULL_HANDLE);   // the pass ends, pending clears run (in part A)
    for (uint32_t j = 0; j < p->npm; j++) mark_sync(p, p->pm[j], 1);
    p->npm = 0;
    if (etr_vkn_vis_rec_end) etr_vkn_vis_rec_end(p);
    vkn_mprof_rec_part_end((uint32_t)p->ctx);   // [fps 29.11] (part A still open: its last stamps)
    if (etr_vkn_fsprog_pass_end) etr_vkn_fsprog_pass_end(p->ctx);   // [5.20 V0b 2.12] (the pass ended above: no span open; part A is still the buffer)
    const VkCommandBuffer cb = vkn_mtf_split((uint32_t)p->ctx, ins, n, tail);
    if (!cb) {

        if (vkn_mtf_cb((uint32_t)p->ctx) == p->cb) { if (etr_vkn_vis_rec_begin) etr_vkn_vis_rec_begin(p, p->cb, p->slot); return -1; }   // refused: part A goes on
        LOG(RED "[vkn] frame: the split of context %d lost its recording (the tail did not begin)", p->ctx);
        p->rec = 0; return -2;
    }
    p->cb = cb; p->serial = atomic_fetch_add_explicit(&g_rec_serial, 1, RLX) + 1;
    if (etr_vkn_fsprog_rec_switch) etr_vkn_fsprog_rec_switch(p->ctx, cb);   // [5.20 V0b 2.12] the tail's spans in the tail's buffer (the same pools)
    vkn_rp_rec_switch(p->rp, cb);
    vkn_mprof_rec_switch((uint32_t)p->ctx, cb);   // [fps 29.11] the bottom stamp goes into the tail (else the recording left the GPU time)
    if (etr_vkn_vis_rec_split_begin) etr_vkn_vis_rec_split_begin(p, cb, p->slot, tail);
    else if (etr_vkn_vis_rec_begin) etr_vkn_vis_rec_begin(p, cb, p->slot);
    return 0;
}
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { return r && r->rec ? r->cb : VK_NULL_HANDLE; }
uint64_t etr_vkn_rec_serial(etr_vkn_rec *r) { return r && r->rec ? r->serial : 0; }   // [С4/1 26.11]
int etr_vkn_rec_serial_keyed(void) { return g_recid; }
int etr_vkn_rec_ctx_index(etr_vkn_rec *r) { return r ? r->ctx : -1; }
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r) { return r ? r->rp : NULL; }
struct vkn_img *etr_vkn_rec_texture(const void *nvn_texture) { return etr_vkn_tex_img(nvn_texture); }

// ---- the native entries ----
typedef void (*fn_begin)(NVNcommandBuffer *);
typedef NVNcommandHandle (*fn_end)(NVNcommandBuffer *);
typedef void (*fn_submit)(NVNqueue *, int, const NVNcommandHandle *);
typedef void (*fn_cbfence)(NVNcommandBuffer *, NVNsync *, NVNsyncCondition, int);
typedef NVNsyncWaitResult (*fn_wait)(const NVNsync *, uint64_t);
typedef void (*fn_waitev)(NVNcommandBuffer *, const NVNevent *, NVNeventWaitMode, uint32_t);
typedef void (*fn_signal)(NVNevent *, NVNeventSignalMode, uint32_t);
#define OLD(T, name) ((T)etr_vkn_old(name))

static void n_begin(NVNcommandBuffer *c) {
    fn_begin o = OLD(fn_begin, "nvnCommandBufferBeginRecording"); if (o) o(c);
    const int v = ctx_of(c, 1);
    if (v < 0) { atomic_fetch_add_explicit(&c_begin_other, 1, RLX); return; }
    etr_vkn_rec *r = &g_rec[v >> 1];
    const uint32_t slot = (uint32_t)(v & 1);
    if (r->rec) { if (etr_vkn_shc_event) etr_vkn_shc_event(r->ctx, 5 /* ETR_SHC_EV_CLOSE */); vkn_rp_rec_close(r->rp); if (etr_vkn_fsprog_rec_end) etr_vkn_fsprog_rec_end(r->ctx); if (etr_vkn_vis_rec_end) etr_vkn_vis_rec_end(r); vkn_mprof_rec_close((uint32_t)r->ctx, r->cb); vkn_mtf_end((uint32_t)r->ctx); r->rec = 0; }   // begun twice (counted by vkn_mtf)
    if (r->ctx == 0) { cpu_frame_start(); apr_note_head(); } else cpu_mark();   // [fps 29.11] MAIN's begin = the frame start; [apres 3.12] after the present's return
    const uint64_t tl0 = etr_tl_on ? vkn_now_ns() : 0, w0 = vkn_mtf_thread_wait_ns();
    const VkCommandBuffer cb = vkn_mtf_begin((uint32_t)r->ctx, slot);
    cpu_wait_add(w0);   // [fps 29.11] the ring wait (the GPU still had this slot)
    if (etr_tl_on) etr_tl_begin_at(r->ctx, tl0, vkn_now_ns());   // [ovl 27.11] (MAIN's begin starts a frame; the time in the ring wait)
    r->slot = slot; r->nfs = 0; r->npm = 0;
    if (!cb) { atomic_fetch_add_explicit(&c_begin_fail, 1, RLX); return; }
    r->serial = atomic_fetch_add_explicit(&g_rec_serial, 1, RLX) + 1;   // [С4/1 26.11] (before rec: readers see it with the recording)
    r->cb = cb; vkn_rp_rec_begin(r->rp, cb, slot); r->rec = 1;
    if (etr_vkn_shc_rec_begin) etr_vkn_shc_rec_begin(r->ctx, slot);   // [4.6] the slot's GPU work is done: the verify copies, the late check
    vkn_mprof_rec_begin((uint32_t)r->ctx, slot, cb, atomic_load_explicit(&g_frames, RLX));   // [2.8]
    if (etr_vkn_vis_rec_begin) etr_vkn_vis_rec_begin(r, cb, slot);   // [2.6] the slot's query pools reset (nothing recorded before)
    if (etr_vkn_fsprog_rec_begin) etr_vkn_fsprog_rec_begin(r->ctx, cb, slot, atomic_load_explicit(&g_frames, RLX));   // [5.20 V0 1.12] (after the profiler: its detailed choice)
}
static NVNcommandHandle n_end(NVNcommandBuffer *c) {
    fn_end o = OLD(fn_end, "nvnCommandBufferEndRecording");
    const NVNcommandHandle h = o ? o(c) : (NVNcommandHandle)(uintptr_t)c;
    const int v = ctx_of(c, 0);
    if (v < 0) return h;
    etr_vkn_rec *r = &g_rec[v >> 1];
    if (r->rec && r->slot == (uint32_t)(v & 1)) {
        cpu_mark();   // [fps 29.11]
        // [2.3 26.11, wave-1 tail (b)] END_FRAME is the last buffer of the frame's submit (array order): every GPU write of the frame ->
        // host reads (query results, particle counters, readback pools: plan 3.9), before its vkEndCommandBuffer
        if (r->ctx == CTX_N - 1) etr_vkn_ops_end_of_frame(r);
        if (etr_vkn_shc_event) etr_vkn_shc_event(r->ctx, 5 /* ETR_SHC_EV_CLOSE */);   // [4.6] (before the pass ends)
        vkn_rp_rec_close(r->rp);
        for (uint32_t j = 0; j < r->npm; j++) mark_sync(r, r->pm[j], 1);   // [2.13] the syncs fenced inside a pass: marked here, outside it
        r->npm = 0;
        if (etr_vkn_fsprog_rec_end) etr_vkn_fsprog_rec_end(r->ctx);   // [5.20 V0 1.12] (no pass open: its spans ended with the pass)
        if (etr_vkn_vis_rec_end) etr_vkn_vis_rec_end(r);   // [2.6] query / timestamp results into their reports (outside the pass, before vkEndCommandBuffer)
        vkn_mprof_rec_close((uint32_t)r->ctx, r->cb);   // [2.8] (no pass open: its bottom stamp, the canary)
        r->rec = 0;
        if (vkn_mtf_end((uint32_t)r->ctx) == 0) __atomic_store_n(&r->handle, h, __ATOMIC_RELEASE);
        if (etr_tl_on) etr_tl_end_at(r->ctx, vkn_now_ns());   // [ovl 27.11]
    }
    return h;
}
static void n_submit(NVNqueue *q, int n, const NVNcommandHandle *h) {
    NVNcommandHandle other[32]; int no = 0;
    for (int i = 0; i < n; i++) {
        int k = -1;
        for (int c = 0; c < CTX_N && h[i]; c++) if (__atomic_load_n(&g_rec[c].handle, __ATOMIC_ACQUIRE) == h[i]) { k = c; break; }
        if (k < 0) { if (no < 32) other[no++] = h[i]; continue; }
        etr_vkn_rec *r = &g_rec[k];
        __atomic_store_n(&r->handle, 0, __ATOMIC_RELEASE);
        const uint64_t s = vkn_mtf_queue((uint32_t)k);
        if (etr_tl_on) etr_tl_queue_at(k, s, vkn_now_ns());   // [ovl 27.11]
        for (uint32_t j = 0; j < r->nfs; j++) { r->fs[j]->fence = s ? s : 0; r->fs[j]->fenced = SYNC_OURS; }
        r->nfs = 0;
    }
    if (no) {   // a buffer of no context: the old path executes it
        atomic_fetch_add_explicit(&c_submit_other, (uint64_t)no, RLX);
        fn_submit o = OLD(fn_submit, "nvnQueueSubmitCommands"); if (o) o(q, no, other);
    }
}
static void n_qfence(NVNqueue *q, NVNsync *s, NVNsyncCondition cond, int flags) {
    (void)q; (void)cond; (void)flags;
    sync_t *o = (sync_t *)s; o->fence = vkn_mtf_queued(); o->fenced = SYNC_OURS;
    if (g_fmark) sm_put(o, 0);   // [2.13] (a queue fence: the submit's fence, no mark)
}
static void n_cbfence(NVNcommandBuffer *c, NVNsync *s, NVNsyncCondition cond, int flags) {
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r) { atomic_fetch_add_explicit(&c_fs_other, 1, RLX); fn_cbfence o = OLD(fn_cbfence, "nvnCommandBufferFenceSync"); if (o) o(c, s, cond, flags); return; }
    sync_t *o = (sync_t *)s; o->fence = SERIAL_PENDING; o->fenced = SYNC_OURS;   // not done until this buffer is queued and finished
    if (r->nfs < FS_MAX) r->fs[r->nfs++] = o;
    else { atomic_fetch_add_explicit(&c_fs_full, 1, RLX); o->fence = vkn_mtf_queued() + CTX_N; }   // (never: a recording fences a few)
    if (g_fmark) {   // [2.13] signalled where it stands in the buffer (Switch), not at the end of the submit
        if (!vkn_rp_is_open(r->rp)) mark_sync(r, o, 0);
        else { sm_put(o, 0); if (r->npm < FS_MAX) r->pm[r->npm++] = o; else atomic_fetch_add_explicit(&c_mark_none, 1, RLX); }
    }
}
static void n_qflush(NVNqueue *q) {
    (void)q; const uint64_t t0 = etr_tl_on ? vkn_now_ns() : 0;
    cpu_mark(); atomic_store_explicit(&g_cpu_flush, t0 ? t0 : vkn_now_ns(), RLX);   // [fps 29.11] the frame's work handed to the GPU (the last flush wins)
    atomic_store_explicit(&g_cpu_wflush, atomic_load_explicit(&g_cpu_wait, RLX), RLX);
    vkn_mtf_flush();
    if (etr_tl_on) etr_tl_wait_at(ETR_TL_W_FLUSH, t0, vkn_now_ns());   // [ovl 27.11]
}
static NVNsyncWaitResult n_wait_(const NVNsync *s, uint64_t timeout);
static NVNsyncWaitResult n_wait(const NVNsync *s, uint64_t timeout) {   // [ovl 27.11] the timeline's time in SyncWait (per thread)
    const uint64_t w0 = vkn_mtf_thread_wait_ns();   // [fps 29.11] a blocking wait of a frame thread is not the frame's CPU time
    if (!etr_tl_on) { const NVNsyncWaitResult r = n_wait_(s, timeout); cpu_wait_add(w0); return r; }
    const uint64_t t0 = vkn_now_ns(); const NVNsyncWaitResult r = n_wait_(s, timeout);
    etr_tl_wait_at(ETR_TL_W_SYNC, t0, vkn_now_ns());
    cpu_wait_add(w0);
    return r;
}
static NVNsyncWaitResult n_wait_(const NVNsync *s, uint64_t timeout) {
    const sync_t *o = (const sync_t *)s;
    if (o->fenced == SYNC_OURS) {
        if (vkn_mtf_done(o->fence)) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        if (o->fence == SERIAL_PENDING) return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;   // its buffer is not even queued yet
        const uint64_t tok = g_fmark ? sm_get(o) : 0;
        if (tok) {   // [2.13] the GPU may have passed the fence's place long before its submit ends: the mark, the submit's fence bounds it
            if (vkn_mtf_mark_done(tok - 1)) { atomic_fetch_add_explicit(&c_mark_early, 1, RLX); return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
            atomic_fetch_add_explicit(&c_mark_polls, 1, RLX);
            return vkn_mtf_wait_mark(o->fence, timeout, tok - 1) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
        }
        return vkn_mtf_wait(o->fence, timeout) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    if (!o->fenced) { atomic_fetch_add_explicit(&c_wait_never, 1, RLX); return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }   // as the HLE (DOOM): threshold 0 is reached
    atomic_fetch_add_explicit(&c_wait_hle, 1, RLX);
    fn_wait w = OLD(fn_wait, "nvnSyncWait");
    return w ? w(s, timeout) : NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
}
static NVNboolean n_qwaitsync(NVNqueue *q, const NVNsync *s) { (void)q; (void)s; return 1; }
static void n_waitev(NVNcommandBuffer *c, const NVNevent *e, NVNeventWaitMode m, uint32_t v) {
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r || !e) { atomic_fetch_add_explicit(&c_gate_other, 1, RLX); fn_waitev o = OLD(fn_waitev, "nvnCommandBufferWaitEvent"); if (o) o(c, e, m, v); return; }
    vkn_mtf_gate((uint32_t)r->ctx, ((const ev_t *)e)->val, m == NVN_EVENT_WAIT_MODE_GEQUAL_WRAP ? VKN_MTF_GATE_GEQUAL_WRAP : VKN_MTF_GATE_EQUAL, v);
    if (etr_tl_on) etr_tl_gate_at(vkn_now_ns());   // [ovl 27.11]
}
static fn_signal o_signal;
static void w_signal(NVNevent *e, NVNeventSignalMode m, uint32_t v) { if (o_signal) o_signal(e, m, v); if (etr_tl_on) etr_tl_signal_at(vkn_now_ns()); vkn_mtf_poke(); }
static NVNwindowAcquireTextureResult n_acquire(NVNwindow *w, NVNsync *s, int *idx) {
    win_t *o = (win_t *)w;
    *idx = o->ntex ? o->next++ % o->ntex : 0;
    const uint64_t tl0 = etr_tl_on ? vkn_now_ns() : 0;
    etr_vkn_pace_acquire(o, *idx);   // [pace 26.11] the HLE's vsync: blocks (sleeps) until this texture's display slot + one period (DM_VK_NATIVE_PACE=1 only; default uncapped, owner 26.11)
    if (etr_tl_on) etr_tl_wait_at(ETR_TL_W_ACQUIRE, tl0, vkn_now_ns());   // [ovl 27.11]
    if (s) { sync_t *y = (sync_t *)s; y->fence = *idx >= 0 && *idx < 4 ? g_pres_serial[*idx] : vkn_mtf_queued(); y->fenced = SYNC_OURS; }
    atomic_fetch_add_explicit(&c_acquires, 1, RLX);
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
}
static void n_present(NVNqueue *q, NVNwindow *w, int idx) {
    (void)q;
    const uint64_t tl0 = etr_tl_on ? vkn_now_ns() : 0;   // [ovl 27.11]
    win_t *o = (win_t *)w; o->presents++;
    const uint64_t slot = etr_vkn_pace_present(o, idx);   // [pace 26.11] this present's display slot, avail[idx], the presenter's period (before it presents)
    vkn_img *im = idx >= 0 && idx < o->ntex && idx < 4 ? etr_vkn_tex_img(o->tex[idx]) : NULL;
    uint64_t s = 0;
    if (im && !vkn_rp_use(im)) {
        const int32_t *crop = o->crop[2] > 0 && o->crop[3] > 0 ? o->crop : NULL;
        s = vkn_mtf_present(im->img, im->d.format, im->d.w, im->d.h, im->d.levels, im->d.layers, vkn_rp_rest(im), crop, o->interval > 0 ? o->interval : 1);
        apr_note_ret();   // [apres 3.12]
    } else {
        const uint64_t n = atomic_fetch_add_explicit(&c_present_noimg, 1, RLX);
        if (n < 8) LOG(RED "[vkn] frame: present of window texture %d: %s; the frame is not shown", idx, !im ? "no image of ours (DM_VK_NATIVE_TEX=0?)" : "the image has no memory");
        vkn_mtf_flush();
    }
    if (idx >= 0 && idx < 4) g_pres_serial[idx] = s ? s : vkn_mtf_queued();
    if (etr_tl_on) etr_tl_present_at(s ? s : vkn_mtf_queued(), tl0, vkn_now_ns());   // [ovl 27.11] (its frame: the newest whose buffers it covers)
    atomic_fetch_add_explicit(&c_presents, 1, RLX);
    const uint64_t f = atomic_fetch_add(&g_frames, 1) + 1;
    etr_vkn_pass_frame_end(f);
    etr_vkn_prof_present(f, im);   // [2.8] frame counters, the dump's frame rule
    etr_vkn_pace_feed(o, slot, s != 0);   // [pace 26.11] the on-screen counter, perf.txt, dm_perf_present (the HLE's present fed them; before the frame mark)
    etr_vkn_tick_present();   // [owner 26.11] the game speed census: one step per render frame
    if (dm_nvn_frame_mark) ETR_NU_TIMED(ETR_NU_FRAME_MARK, dm_nvn_frame_mark());   // [7.3] counted (the present service of hle_nvn.c)
    if (f == 1 || f % 600 == 0) LOG("[vkn] frame: present #%llu (window texture %d, serial %llu)", (unsigned long long)f, idx, (unsigned long long)s);
}

// ---- [Р27 3.12] the suspend of route B's frame (gfx/nvn/nvn_host.c dm_gfx_suspend: hle_hold.c's pause menu and background, hle_lifecycle.c's
// exit). 1 = done here (the HLE skips the translator's drain), 0 = not route B's (not installed / DM_VK_NATIVE_HOLD=0): the HLE's way.
int etr_vkn_gfx_suspend(int on);
int etr_vkn_gfx_suspend(int on) {
    if (!g_on || !g_hold) return 0;
    vkn_mtf_susp_report r;
    vkn_mtf_suspend(on, (uint32_t)g_hold_gate_ms, &r);
    if (on) LOG("%s[vkn] hold [Р27]: route B held at the frame boundary in %.1f ms (presents wait for the release; no gate goes to the GPU as a GPU wait): "
                "presents in flight %u; GPU-waited gates closed %u (opened by their signal %u, set by the host %u; %.1f ms); submits drained %u in %.1f ms; GPU %s",
                r.gates_forced || !r.idle ? RED : "", r.total_ms, r.pres_waited, r.gates_closed, r.gates_signal, r.gates_forced, r.gate_ms, r.subs_drained, r.drain_ms,
                r.idle ? "idle" : "NOT idle (work in flight after the cap)");
    else LOG("[vkn] hold [Р27]: route B released in %.1f ms (%u buffers that waited behind a gate submitted now)", r.total_ms, r.released);
    return 1;
}

// ---- install ----
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
int etr_vkn_frame_install(const void *main_base, uint64_t main_size) {
    if (g_on) return 0;
    if (!vkn_mt_on()) { LOG(RED "[vkn] frame: vkn_mt is not initialised (hle_etr_vkn_cmd.c install failed): no native frame; DM_VK_NATIVE=1 cannot run"); return -1; }
    g_base = main_base; g_size = main_size;
    if (!g_base || g_size < CTX_GLOBALS + 8 * CTX_N) { LOG(RED "[vkn] frame: main image too small: not this build"); return -1; }
    const char *e = getenv("DM_VK_NATIVE_SUBMIT");
    g_submit = !e || !*e ? 1 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : -1;
    if (g_submit < 0) { LOG(RED "[vkn] DM_VK_NATIVE_SUBMIT=%s: not 0 / 1, using 1", e); g_submit = 1; }
    g_gate_ms = env_int("DM_VK_NATIVE_GATE_MS", 50); if (g_gate_ms <= 0) g_gate_ms = 50;
    g_fmark = env_int("DM_VK_NATIVE_FENCEMARK", 1) != 0; g_prest = env_int("DM_VK_NATIVE_PRESENT_REST", 1) != 0;   // [2.13]
    g_recid = env_int("DM_VK_NATIVE_RECID", 1) != 0;   // [С4/1 26.11]
    const int gidle = env_int("DM_VK_NATIVE_GPUIDLE", 0) != 0;   // [gidle 3.12] the GPU between frames (a diagnostic: default off; needs the timeline)
    const int tl = env_int("DM_VK_NATIVE_TIMELINE", 0) != 0 || gidle;   // [ovl 27.11] the frame timeline (a diagnostic: default off)
    g_nowait = env_int("DM_VK_NATIVE_PRESENT_NOWAIT", 1) != 0;   // [pres 27.11]
    g_chunk_vis = env_int("DM_VK_NATIVE_PARREC_VISBEGIN", 1) != 0;   // [5.15з 2.12]
    g_cbh_on = env_int("DM_VK_NATIVE_RECCUR", 1) != 0;                // [5.15з 2.12]
    g_hold = env_int("DM_VK_NATIVE_HOLD", 1) != 0;                     // [Р27 3.12]
    g_hold_gate_ms = env_int("DM_VK_NATIVE_HOLD_GATE_MS", 200); if (g_hold_gate_ms <= 0) g_hold_gate_ms = 200;
    g_apres = env_int("DM_VK_NATIVE_APRESENT", 1) != 0;                  // [apres 3.12]
    g_apres_ab = env_int("DM_VK_NATIVE_APRESENT_AB", 0); if (g_apres_ab < 0) g_apres_ab = 0;
    const vkn_mtf_cfg cfg = {.nctx = ETR_CTX_ALL, .submit = g_submit ? VKN_MTF_SUBMIT_ONE : VKN_MTF_SUBMIT_EACH, .gate_ms = (uint32_t)g_gate_ms, .present_rest = g_prest, .stamps = tl,
                             .gpu_gate = g_nowait, .apresent = g_apres, .apresent_ab_s = (uint32_t)g_apres_ab};
    if (vkn_mtf_init(&cfg)) return -1;
    if (g_apres) LOG("%s[vkn] frame: DM_VK_NATIVE_APRESENT=1 [apres]: %s%s", vkn_mtf_apresent_able() ? "" : RED,
                     vkn_mtf_apresent_able() ? "the asynchronous present - the game thread returns after the present's vkQueueSubmit, vkQueuePresentKHR / ADPF / pacing on the present thread \"dm-present\" (depth 1; "
                                               "\"[vkn] apresent/10s\")" : "the presenter has no two phases or DM_VK_NATIVE_PRESENT_REST=0: one presenter call (as =0)",
                     g_apres_ab ? " - A/B on the fly (DM_VK_NATIVE_APRESENT_AB): async / sync periods, a line at every switch" : "");
    etr_tl_install(tl);
    etr_tl_gidle_install(gidle);   // [gidle 3.12]
    if (gidle) LOG("[vkn] frame: DM_VK_NATIVE_GPUIDLE=1: \"[vkn] timeline/10s gpu idle [gidle]\" (the GPU between frames: the present's arrival and work, the next "
                   "frame's head late by the CPU / by the driver, the whole GPU's busy share); the timeline is on with it");
    if (tl) { vkn_mtf_set_tl(etr_tl_mtf); LOG("[vkn] frame: DM_VK_NATIVE_TIMELINE=1: \"[vkn] timeline/10s\" (threads, contexts, submits with GPU stamps, waits, present; ms from MAIN's begin)"); }
    etr_vkn_pace_install();   // [pace 26.11] DM_VK_NATIVE_PACE
    etr_vkn_tick_install(main_base, main_size);   // [owner 26.11] the game speed census (refused on another build: the frame goes on)
    { void dm_hangwatch_start(void) __attribute__((weak)); if (dm_hangwatch_start) dm_hangwatch_start(); }   // [Р1 2.12] DM_HANG_WATCH (hle_hangwatch.c)
    for (int i = 0; i < ETR_CTX_REC; i++) { g_rec[i].ctx = i; g_rec[i].rp = vkn_rp_rec_new((uint32_t)i); if (!g_rec[i].rp) { LOG(RED "[vkn] frame: out of memory"); return -1; } }
    static const struct { const char *n; void *f; } k_nat[] = {
        {"nvnCommandBufferBeginRecording", (void *)n_begin}, {"nvnCommandBufferEndRecording", (void *)n_end}, {"nvnQueueSubmitCommands", (void *)n_submit},
        {"nvnQueueFenceSync", (void *)n_qfence}, {"nvnCommandBufferFenceSync", (void *)n_cbfence}, {"nvnQueueFlush", (void *)n_qflush},
        {"nvnSyncWait", (void *)n_wait}, {"nvnQueueWaitSync", (void *)n_qwaitsync}, {"nvnCommandBufferWaitEvent", (void *)n_waitev},
        {"nvnWindowAcquireTexture", (void *)n_acquire}, {"nvnQueuePresentTexture", (void *)n_present}};
    int bad = 0;
    for (unsigned k = 0; k < sizeof k_nat / sizeof k_nat[0]; k++) bad |= etr_vkn_native(k_nat[k].n, k_nat[k].f) != 0;
    bad |= etr_vkn_alongside("nvnEventSignal", (void *)w_signal, (void **)&o_signal) != 0;
    g_on = 1;
    LOG("%s[vkn] frame (package 2.1): %u native entries (begin / end / submit / fences / flush / waits / event wait / acquire / present) + EventSignal alongside; "
        "DM_VK_NATIVE_SUBMIT=%d (%s), DM_VK_NATIVE_GATE_MS=%d; [2.13] DM_VK_NATIVE_FENCEMARK=%d (%s), DM_VK_NATIVE_PRESENT_REST=%d (%s); "
        "[С4/1] DM_VK_NATIVE_RECID=%d (%s); [pres] DM_VK_NATIVE_PRESENT_NOWAIT=%d (%s); [Р27] DM_VK_NATIVE_HOLD=%d (%s), DM_VK_NATIVE_HOLD_GATE_MS=%d", bad ? RED : "", (unsigned)(sizeof k_nat / sizeof k_nat[0]), g_submit,
        g_submit ? "one vkQueueSubmit of the 13 context buffers at the engine's QueueFlush" : "one vkQueueSubmit per buffer, as the game", g_gate_ms,
        g_fmark, g_fmark ? "CommandBufferFenceSync signals where it stands in the buffer: a VkEvent" : "at the end of its submit", g_prest,
        g_prest ? "the presenter takes the image from its resting layout, no submit of ours" : "a transition submit a present",
        g_recid, g_recid ? "a recording = command buffer + its serial: bindings bound again in every recording" : "a recording = its command buffer only (the 26.11 crash; the compute guard rebinds)",
        g_nowait, g_nowait ? "END_FRAME's event wait on the GPU (VkEvent set at EventSignal), the present never waits for it" : "the CPU gate: the present waits for the signal",
        g_hold, g_hold ? "a pause / the background / the exit stop route B at the frame boundary, its GPU-waited gate opened and its submits drained before the clock stops" : "the translator's drain, as before (route B's frame is not stopped)",
        g_hold_gate_ms);
    return bad ? -1 : 0;
}

// ---- census (10 s) ----
void etr_vkn_frame_census(void) {
    if (!g_on) return;
    static vkn_mtf_stats p; static uint64_t pf, pother, psub_other;
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    const uint64_t f = atomic_load(&g_frames), df = f - pf;
    const uint64_t other = atomic_load(&c_begin_other), so = atomic_load(&c_submit_other);
    if (!df && s.begins == p.begins) return;
    const double n = df ? (double)df : 1.0;
    const int red = s.gate_forced != p.gate_forced || s.submit_fail != p.submit_fail || s.begin_fail != p.begin_fail || s.fence_timeouts != p.fence_timeouts || s.present_fail != p.present_fail || s.fence_lost != p.fence_lost;
    LOG("%s[vkn] frame/10s: %llu frames; per frame: buffers %.1f, flushes %.2f, vkQueueSubmit %.2f (%.1f buffers each), early flushes %.2f, ring waits %.2f (%.2f ms), "
        "waits %.1f (%.2f ms, timeouts %llu), gates %.2f (opened by the signal %llu, forced %llu), prologues %.2f (%.1f commands); presents %llu (failed %llu); "
        "fails: begin %llu end %llu submit %llu fence %llu (device lost %llu; [5.5f] fence = not finished after 5 s, still held), presenter gate ticks %llu; list max %llu; buffers of no context: begun %llu, submitted to the old path %llu; waits on HLE syncs %llu, never fenced %llu",
        red ? RED : "", (unsigned long long)df, (s.queued - p.queued) / n, (s.flushes - p.flushes) / n, (s.submits - p.submits) / n,
        s.submits > p.submits ? (double)(s.submit_bufs - p.submit_bufs) / (double)(s.submits - p.submits) : 0.0, (s.early_flushes - p.early_flushes) / n,
        (s.ring_waits - p.ring_waits) / n, (s.ring_wait_ns - p.ring_wait_ns) / n / 1e6, (s.waits - p.waits) / n, (s.wait_ns - p.wait_ns) / n / 1e6,
        (unsigned long long)(s.wait_timeouts - p.wait_timeouts), (s.gates - p.gates) / n, (unsigned long long)(s.gate_opens_poke - p.gate_opens_poke),
        (unsigned long long)(s.gate_forced - p.gate_forced), (s.prologues - p.prologues) / n, s.prologues > p.prologues ? (double)(s.prologue_cmds - p.prologue_cmds) / (double)(s.prologues - p.prologues) : 0.0,
        (unsigned long long)(s.presents - p.presents), (unsigned long long)(s.present_fail - p.present_fail), (unsigned long long)(s.begin_fail - p.begin_fail),
        (unsigned long long)(s.end_fail - p.end_fail), (unsigned long long)(s.submit_fail - p.submit_fail), (unsigned long long)(s.fence_timeouts - p.fence_timeouts),
        (unsigned long long)(s.fence_lost - p.fence_lost), (unsigned long long)(s.gate_ticks - p.gate_ticks),
        (unsigned long long)s.max_list, (unsigned long long)(other - pother), (unsigned long long)(so - psub_other), (unsigned long long)atomic_load(&c_wait_hle),
        (unsigned long long)atomic_load(&c_wait_never));
    // [2.13] why each vkQueueSubmit happened (per frame), who forced gates, the fence marks
    static const char *const cn[VKN_MTF_C_N] = {"QueueFlush", "event signal (gated tail)", "present (pump)", "present (own)", "wait before the flush", "begin of a listed buffer", "list full / submit 0", "end"};
    char b[600]; int o = 0;
    for (int c = 0; c < VKN_MTF_C_N; c++) { const uint64_t v = s.submits_by[c] - p.submits_by[c]; if (v) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.2f", o ? ", " : "", cn[c], v / n); }
    char gfb[300]; int go = 0;
    for (int c = 0; c < VKN_MTF_C_N; c++) { const uint64_t v = s.gate_forced_by[c] - p.gate_forced_by[c]; if (v) go += snprintf(gfb + go, sizeof gfb - (size_t)go, "%s%s %llu", go ? ", " : "", cn[c], (unsigned long long)v); }
    LOG("[vkn] frame submits/10s [2.13]: vkQueueSubmit a frame by cause: %s; gates forced by: %s; presents from the resting layout %llu (DM_VK_NATIVE_PRESENT_REST=%d); "
        "fence marks (DM_VK_NATIVE_FENCEMARK=%d) since start: set at the fence %llu, at the end of the buffer (fenced in a pass) %llu, none (all used / no device) %llu (marks full %llu), "
        "table lost %llu; waits: the mark already set %llu, marked waits %llu (ended by the mark %llu)",
        o ? b : "none", go ? gfb : "none", (unsigned long long)(s.presents_rest - p.presents_rest), g_prest, g_fmark, (unsigned long long)atomic_load(&c_mark_now),
        (unsigned long long)atomic_load(&c_mark_late), (unsigned long long)atomic_load(&c_mark_none), (unsigned long long)s.marks_full, (unsigned long long)atomic_load(&c_mark_lost),
        (unsigned long long)atomic_load(&c_mark_early), (unsigned long long)atomic_load(&c_mark_polls), (unsigned long long)s.waits_by_mark);
    // [pres 27.11] where the gated tail waits: on the GPU (DM_VK_NATIVE_PRESENT_NOWAIT=1) or on the CPU (the present's loop)
    {
        const uint64_t gg = s.gg_gates - p.gg_gates, opened = (s.gg_open_poke - p.gg_open_poke) + (s.gg_open_poll - p.gg_open_poll) + (s.gg_forced - p.gg_forced);
        const int rg = s.gg_forced != p.gg_forced || s.gg_fallback != p.gg_fallback;
        LOG("%s[vkn] frame present/10s [pres]: DM_VK_NATIVE_PRESENT_NOWAIT=%d; gated tails waited on the GPU %.2f a frame (opened by the signal %llu, by a poll %llu, forced %llu), "
            "closed after their submit %.2f ms avg (max since start %.2f ms); CPU gates instead (no events / wait buffer) %llu; presents that waited for a gate %llu "
            "(%.2f ms a frame in the present's gate loop); prologue commands recorded behind a closed GPU gate %llu (run after that tail)",
            rg ? RED : "", g_nowait, gg / n, (unsigned long long)(s.gg_open_poke - p.gg_open_poke), (unsigned long long)(s.gg_open_poll - p.gg_open_poll),
            (unsigned long long)(s.gg_forced - p.gg_forced), opened ? (double)(s.gg_closed_ns - p.gg_closed_ns) / (double)opened / 1e6 : 0.0, s.gg_closed_max_ns / 1e6,
            (unsigned long long)(s.gg_fallback - p.gg_fallback), (unsigned long long)(s.presents_waited - p.presents_waited), (double)(s.present_gate_ns - p.present_gate_ns) / n / 1e6,
            (unsigned long long)(s.gg_pro_behind - p.gg_pro_behind));
    }
    {   // [apres 3.12] the asynchronous present: presents by mode, the game thread's time in the presenter, its waits, phase B on the present thread,
        // the hand-off, the next frame's MAIN begin after the present's return (by mode: compare with gidle's "next frame"), the period by mode
        const uint64_t na = s.apr_pres[1] - p.apr_pres[1], ns1 = s.apr_pres[0] - p.apr_pres[0], nb = s.apr_b - p.apr_b;
        static uint64_t phn[2], phu[2], phq[2], pin[2], piu[2], ppc[5];
        uint64_t hn[2], hu[2], hq[2], in[2], iu[2], pc[5] = {0};
        void dm_vk_present_split_counts(uint64_t c[5]) __attribute__((weak));
        if (dm_vk_present_split_counts) dm_vk_present_split_counts(pc);
        char md[2][200];
        for (int m = 0; m < 2; m++) {
            hn[m] = atomic_load(&c_apr_hd_n[m]); hu[m] = atomic_load(&c_apr_hd_us[m]); hq[m] = atomic_load(&c_apr_hd_sq[m]); in[m] = atomic_load(&c_apr_iv_n[m]); iu[m] = atomic_load(&c_apr_iv_us[m]);
            const uint64_t dn = hn[m] - phn[m], dI = in[m] - pin[m]; const double mean = dn ? (double)(hu[m] - phu[m]) / dn : 0, var = dn ? (double)(hq[m] - phq[m]) / dn - mean * mean : 0;
            const uint64_t mn = atomic_exchange(&c_apr_hd_min[m], 0);
            snprintf(md[m], sizeof md[m], "%.3f ms (sd %.3f, min %.3f, %llu frames), present period %.2f ms (%llu)", mean / 1e3, var > 0 ? sqrt(var) / 1e3 : 0.0, mn ? (mn - 1) / 1e3 : 0.0,
                     (unsigned long long)dn, dI ? (double)(iu[m] - piu[m]) / dI / 1e3 : 0.0, (unsigned long long)dI);
        }
        if (g_apres || na || nb) {
            const int rd = s.apr_fail != p.apr_fail || s.apr_order_miss != p.apr_order_miss;
            LOG("%s[vkn] apresent/10s [apres]: DM_VK_NATIVE_APRESENT=%d%s; presents async %llu / one call %llu; the game thread in the presenter: async (phase A: acquire + RCAS + submit) %.3f ms, "
                "one call %.3f ms; waited for room (the previous present's phase B; queue depth 1) %llu times, %.3f ms a frame; present thread (vkQueuePresentKHR + ADPF + pacing) "
                "%.3f ms avg / %.3f max since start (%llu), hand-off %.3f avg / %.3f max since start ms; next frame's submits that waited for it %llu (%.3f ms), went with it pending %llu; failed %llu; "
                "the next frame's MAIN after the present's return: async %s; one call %s; presenter: phase B run by the next present itself %llu, OUT_OF_DATE / SURFACE_LOST deferred %llu, failed %llu; A/B switches %llu",
                rd ? RED : "", g_apres, g_apres_ab ? " (A/B on the fly, DM_VK_NATIVE_APRESENT_AB)" : "", (unsigned long long)na, (unsigned long long)ns1,
                na ? (double)(s.apr_call_ns[1] - p.apr_call_ns[1]) / na / 1e6 : 0.0, ns1 ? (double)(s.apr_call_ns[0] - p.apr_call_ns[0]) / ns1 / 1e6 : 0.0,
                (unsigned long long)(s.apr_room_waits - p.apr_room_waits), (double)(s.apr_room_ns - p.apr_room_ns) / n / 1e6,
                nb ? (double)(s.apr_b_ns - p.apr_b_ns) / nb / 1e6 : 0.0, s.apr_b_max_ns / 1e6, (unsigned long long)nb, nb ? (double)(s.apr_hand_ns - p.apr_hand_ns) / nb / 1e6 : 0.0, s.apr_hand_max_ns / 1e6,
                (unsigned long long)(s.apr_order_waits - p.apr_order_waits), (double)(s.apr_order_ns - p.apr_order_ns) / 1e6, (unsigned long long)(s.apr_order_miss - p.apr_order_miss),
                (unsigned long long)(s.apr_fail - p.apr_fail), md[1], md[0], (unsigned long long)(pc[2] - ppc[2]), (unsigned long long)(pc[3] - ppc[3]), (unsigned long long)(pc[4] - ppc[4]),
                (unsigned long long)(s.apr_switches - p.apr_switches));
        }
        for (int m = 0; m < 2; m++) { phn[m] = hn[m]; phu[m] = hu[m]; phq[m] = hq[m]; pin[m] = in[m]; piu[m] = iu[m]; }
        memcpy(ppc, pc, sizeof ppc);
    }
    if (s.susp != p.susp || s.susp_pres_waits != p.susp_pres_waits || s.susp_cpu_gates != p.susp_cpu_gates || s.susp_gg_forced != p.susp_gg_forced || s.susp_not_idle != p.susp_not_idle)
        LOG("%s[vkn] hold/10s [Р27]: DM_VK_NATIVE_HOLD=%d; suspends %llu (since start %llu): presents that waited for the release %llu, gated buffers kept on the CPU gate %llu, "
            "GPU-waited gates set by the host (no signal in %d ms) %llu, submits drained %llu, suspends with work left on the GPU %llu, buffers submitted at the release %llu",
            s.susp_gg_forced != p.susp_gg_forced || s.susp_not_idle != p.susp_not_idle ? RED : "", g_hold, (unsigned long long)(s.susp - p.susp), (unsigned long long)s.susp,
            (unsigned long long)(s.susp_pres_waits - p.susp_pres_waits), (unsigned long long)(s.susp_cpu_gates - p.susp_cpu_gates), g_hold_gate_ms,
            (unsigned long long)(s.susp_gg_forced - p.susp_gg_forced), (unsigned long long)(s.susp_drained - p.susp_drained), (unsigned long long)(s.susp_not_idle - p.susp_not_idle),
            (unsigned long long)(s.susp_released - p.susp_released));
    {   // [fps 29.11] the counter's CPU time
        static uint64_t pw, pww, pfr, pnf;
        const uint64_t w = atomic_load(&c_cpu_win), ww = atomic_load(&c_cpu_waits), fr = atomic_load(&c_cpu_frames), nf = atomic_load(&c_cpu_nofl), dfr = fr - pfr;
        if (dfr) LOG("[vkn] cpu/10s [fps]: %llu frames: MAIN's begin -> the frame's last QueueFlush %.2f ms, GPU waits of the frame threads inside it %.2f ms, "
                     "CPU (the counter's C) %.2f ms a frame; frames without a flush %llu", (unsigned long long)dfr, (double)(w - pw) / dfr / 1e6, (double)(ww - pww) / dfr / 1e6,
                     (double)((w - pw) - (ww - pww)) / dfr / 1e6, (unsigned long long)(nf - pnf));
        pw = w; pww = ww; pfr = fr; pnf = nf;
    }
    p = s; pf = f; pother = other; psub_other = so;
    etr_vkn_pace_census();   // [pace 26.11]
    etr_vkn_tick_census();   // [owner 26.11]
    etr_tl_census();         // [ovl 27.11] DM_VK_NATIVE_TIMELINE=1
    { extern void dm_svc_census(uint64_t frames) __attribute__((weak)); if (dm_svc_census) dm_svc_census(df); }   // [6.1 3.12] DM_SVC_CENSUS=1 (hle_svc_census.c)
}
#endif
