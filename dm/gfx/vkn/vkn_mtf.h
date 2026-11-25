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
//     after cfg.gate_ms when somebody needs it (a wait, a present, the next flush) is forced open (counted, red);
//   - the PROLOGUE: commands that must run before everything recorded after them (images entering their resting layout, the present
//     image back to rest): recorded under a lock from any thread (vkn_mtf_prologue), put FIRST into the next submit;
//   - present (vkn_mtf_present): the image goes rest -> TRANSFER_SRC in a small submit of its own (after everything queued before), the
//     presenter blits it (dm_vk_present_image, android/vulkan_present.cpp: synchronous, keeps TRANSFER_SRC), the prologue takes it back.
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
// The engine's GPU-side wait inside the open recording of ctx: the buffer is not submitted before (*word cond value) on the CPU.
void vkn_mtf_gate(uint32_t ctx, const volatile uint32_t *word, int mode, uint32_t value);

// ---- the queue (any thread) ----
// Queues ctx's ended buffer: its item serial (0 = nothing ended to queue; counted). Submit 0: submitted now.
uint64_t vkn_mtf_queue(uint32_t ctx);
uint64_t vkn_mtf_queued(void);              // the newest serial queued (what a fence of the engine's queue covers)
int vkn_mtf_flush(void);                    // submits the frame list (up to the first closed gate); 0 = ok
int vkn_mtf_done(uint64_t serial);          // 1 = finished on the GPU (0 = done from the start)
// 1 = done within timeout_ns (UINT64_MAX = no limit; capped at 5 s, after which the device counts as hung); 0 = not done.
// Flushes / forces a gate when serial is not submitted yet and timeout_ns > 0.
int vkn_mtf_wait(uint64_t serial, uint64_t timeout_ns);
void vkn_mtf_poke(void);                    // a gate's word may have changed: submit what opened
// Records fn(cb, arg) into the prologue (the next submit runs it first). 0 = recorded, -1 = no device / failure.
typedef void (*vkn_mtf_pro_fn)(VkCommandBuffer cb, void *arg);
int vkn_mtf_prologue(vkn_mtf_pro_fn fn, void *arg);
// Presents `img` (resting in `rest`, `aspect` colour): everything queued before is submitted (gates waited for / forced), the image
// goes to TRANSFER_SRC, the presenter shows it, the prologue takes it back to `rest`. crop {x, y, w, h} (NULL / zero size = all).
// Returns the item serial covering the present's own submission (the acquire sync of this image; 0 = failed / no presenter).
uint64_t vkn_mtf_present(VkImage img, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageLayout rest, const int32_t crop[4], int interval);

typedef struct vkn_mtf_stats {
    uint64_t begins, ends, queued, flushes, submits, submit_bufs, early_flushes, ring_waits, ring_wait_ns, waits, wait_ns, wait_timeouts;
    uint64_t gates, gated_flushes, gate_opens_poke, gate_forced, prologues, prologue_cmds, presents, present_fail, begin_fail, submit_fail;
    uint64_t end_fail, queue_none, fence_timeouts, max_list;
} vkn_mtf_stats;
void vkn_mtf_stats_get(vkn_mtf_stats *s);
// Host tests: the order of the last submits (buffers per submit), and a way back to a fresh state.
uint32_t vkn_mtf_last_submit(VkCommandBuffer *cbs, uint32_t cap);   // buffers of the newest vkQueueSubmit, prologue first
void vkn_mtf_fini(void);                    // waits for everything, destroys the objects (tests)

#ifdef __cplusplus
}
#endif
#endif
