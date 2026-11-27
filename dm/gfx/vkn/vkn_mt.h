// [ETERNAL route B] vkn_mt: recording from several engine contexts on the game's own threads (docs/NATIVE_PLAN_2026-11-25.md 3.2, 3.11,
// package 1.4). Shared core part (dm/gfx/vkn rules, vkn.h): no game addresses, no NVN; the port (dm/host/hle_etr_vkn_cmd.c) maps its
// engine objects to plain context numbers and call kinds and calls in here.
//
// What it holds:
//   - one recorder object per engine context (up to VKN_MT_CTX_MAX): the ring slot the engine is on, begin / end / submit bookkeeping
//     (array-order check of the submits), the last writer, and - once a Vulkan device exists - its own VkCommandPool with a ring of
//     VKN_MT_RING primary command buffers (stage 2 records into them; mode 2 only creates them);
//   - per-thread counter blocks (calls by kind x context, tags x context): written by their own thread only (plain relaxed stores, no
//     read-modify-write, no shared line per call), summed by the census every 10 s (vkn_mt_census);
//   - the owner check: which thread writes which context (always: the census lists the threads of each context and the hand-offs between
//     them); with cfg.check, every call is a span (vkn_mt_enter / vkn_mt_leave) and a second thread entering a context while another one
//     is inside a call on it is a COLLISION: counted, reported at once (cfg.report, a red line by default);
//   - vkn_mt_map: an insert-only u64 -> u32 table with lock-free reads (writers serialised by a mutex), for lookups on every call
//     (the port: command buffer address -> context and ring slot; later: pipeline keys).
// Thread safety: vkn_mt_init before any other thread calls in; everything else from any thread. The census and the Vulkan init / fini
// are serialised among themselves (one mutex).
#ifndef DM_VKN_MT_H
#define DM_VKN_MT_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_MT_CTX_MAX = 32, VKN_MT_RING = 2, VKN_MT_THREADS = 128, VKN_MT_KINDS_MAX = 256, VKN_MT_TAGS_MAX = 64 };
#define VKN_MT_K_SETUP 1u   // kind flag: a call on the context's object outside its recording (memory, begin / end, submit, queries
                            // of the state): not a "write" for the hand-off count and allowed outside begin .. end

typedef struct vkn_mt_collision {
    uint32_t ctx, kind_in, kind_new;   // the context; the kind of the call already inside; the kind of the call that entered
    int32_t tid_in, tid_new;           // their system thread ids
    uint64_t where_in, where_new;      // the callers' return addresses as the port passed them
    uint64_t n;                        // collisions so far (all contexts), this one included
} vkn_mt_collision;

typedef struct vkn_mt_cfg {
    uint32_t nctx; const char *const *ctx_name;                        // the engine contexts, in their submission (array) order
    uint32_t nkind; const char *const *kind_name; const uint8_t *kind_flags;   // call kinds (the port's entries); flags may be NULL
    uint32_t ntag; const char *const *tag_name;                        // tags of calls (the port: compute functions, draw paths)
    int check;                                                         // 1 = owner check spans (vkn_mt_enter / vkn_mt_leave)
    void (*report)(const vkn_mt_collision *c);                         // on the colliding thread; NULL = vkn_logf red line
    uint32_t norder;   // [P3] the first norder contexts are the engine's, submitted in array order (0 = all nctx); the rest: our chunk / tail recorders
} vkn_mt_cfg;

int vkn_mt_init(const vkn_mt_cfg *cfg);   // 0 = ok; -1 = bad configuration (logged). Once.
int vkn_mt_on(void);                      // 1 after a successful vkn_mt_init
int vkn_mt_check(void);                   // cfg.check
uint32_t vkn_mt_nctx(void);
// [2.13] the port's note when no call reaches the counters (DM_VK_NATIVE=1: native entries): the census then says "calls not counted (note)"
// instead of zeros and leaves out the per-context / per-entry lists. NULL = none (default). The string must live as long as the census.
void vkn_mt_set_calls_note(const char *note);

// ---- the hot path (any thread) ----
typedef struct vkn_mt_thr vkn_mt_thr;
vkn_mt_thr *vkn_mt_self(void);            // this thread's record (registered on its first call; past VKN_MT_THREADS one shared record)
// One call of `kind` on context `ctx` (ctx >= nctx: "not a context"). A recording kind on a context counts a hand-off when this thread is
// not the context's last writer, and a call outside begin .. end when the context is not recording.
void vkn_mt_count(vkn_mt_thr *t, uint32_t kind, uint32_t ctx);
void vkn_mt_tag(vkn_mt_thr *t, uint32_t tag, uint32_t ctx);
// Owner check span (cfg.check): returns the token to pass to vkn_mt_leave (0 = this call does not own the span: nested, or a
// collision, which was counted and reported). where = the caller's return address (for the report).
uint32_t vkn_mt_enter(vkn_mt_thr *t, uint32_t ctx, uint32_t kind, uint64_t where);
void vkn_mt_leave(uint32_t token);

// ---- the frame structure (from the port's begin / end / submit observations) ----
// slot = the engine's ring slot of the command buffer begun (VKN_MT_RING slots; ~0u = the next one). Frame = a begin of context 0.
void vkn_mt_begin(uint32_t ctx, uint32_t slot);
void vkn_mt_end(uint32_t ctx);
void vkn_mt_submit(uint32_t ctx);         // checks the array order: 0, 1, .., nctx-1 every frame
uint32_t vkn_mt_slot(uint32_t ctx);

// ---- the census: deltas since the previous call; log != 0 writes the generic lines ("[vkn] mt ..."). The arrays stay valid until the
// next call. ----
typedef struct vkn_mt_snap {
    uint64_t dt_ns, frames, calls, noctx, threads_active, threads_known;
    const uint64_t *kind;        // [nkind] calls by kind
    const uint64_t *ctx;         // [nctx + 1] calls by context (the last = not a context)
    const uint64_t *tag;         // [ntag * (nctx + 1)] tagged calls by context, this window
    const uint64_t *tag_total;   // [ntag * (nctx + 1)] since start
    uint64_t begins, ends, submits, handoffs, outside, order_errors, double_begins, end_without_begin, slot_repeats;
    uint64_t collisions, collisions_total;
} vkn_mt_snap;
void vkn_mt_census(vkn_mt_snap *out, int log);

// ---- Vulkan: the recorder objects' own pools (one VkCommandPool per context, RESET_COMMAND_BUFFER, + VKN_MT_RING primary buffers).
// A context's pool is used only by the thread writing the context (the owner check is what proves that rule holds). ----
int vkn_mt_vk_init(void);                 // 0 = ok (or done before); -1 = no device yet; -2 = a Vulkan call failed (logged)
int vkn_mt_vk_ready(void);
VkCommandBuffer vkn_mt_vk_cb(uint32_t ctx);   // the buffer of the context's current ring slot (VK_NULL_HANDLE before init)
VkCommandBuffer vkn_mt_vk_cb_slot(uint32_t ctx, uint32_t slot);   // [2.1] the buffer of ring slot `slot` (vkn_mtf submits a listed one)
// Reset + begin / end the current slot's buffer (stage 2 and the host test; mode 2 records nothing). The caller guarantees the GPU is done
// with it (the engine's ring wait). 0 = ok.
int vkn_mt_vk_begin(uint32_t ctx);
int vkn_mt_vk_end(uint32_t ctx);
void vkn_mt_vk_fini(void);

// ---- the lock-free read table ----
typedef struct vkn_mt_map vkn_mt_map;
vkn_mt_map *vkn_mt_map_new(uint32_t cap);                                   // cap rounded up to a power of two (>= 16)
int vkn_mt_map_put(vkn_mt_map *m, uint64_t key, uint32_t val);              // key != 0; insert or replace; 0 = ok, -1 = full / bad key
int vkn_mt_map_get(const vkn_mt_map *m, uint64_t key, uint32_t *val);       // 1 = found (no lock, any thread)
uint32_t vkn_mt_map_count(const vkn_mt_map *m);

#ifdef __cplusplus
}
#endif
#endif
