// [ETERNAL route B] vkn_mtf (vkn_mtf.h): the frame list, one submit, item serials over Vulkan fences, gates, the prologue, present.
// No game addresses, no NVN (dm/gfx/vkn rules). DOS2's vkn_frame.c is the single-thread model of one engine thread (one ring of
// presented buffers + one off-frame buffer, its own pass / texture modules) and is not lifted; taken from it: the 5 s fence wait that
// counts a lost / hung device for the safe-mode ladder, the presenter's contract (the image in TRANSFER_SRC, the work producing it on
// the queue before the call, never under the queue lock), the deferred frame end (vkn_frame_end once the frame two before finished).
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_mtf.h"
#include "vkn.h"
#include "vkn_mt.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
// The presenter (android/vulkan_present.cpp; weak: host tests define their own, other front ends have none -> no present).
extern int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) __attribute__((weak));
// [2.13] the same presenter taking the image in its resting layout (its command buffer moves it to TRANSFER_SRC and back): no submit of ours
extern int dm_vk_present_image_rest(VkImage image, VkFormat format, uint32_t width, uint32_t height, VkImageLayout rest, const int32_t crop[4], int32_t interval) __attribute__((weak));
// [apres 3.12] the same presenter in two phases (cfg.apresent): phase A = dm_vk_present_image_rest up to and including the present's vkQueueSubmit on
// the calling thread (*pending = 1: phase B left), phase B = vkQueuePresentKHR and what follows it (0 = done / nothing left, else the VkResult the
// one-call present would have returned)
extern int dm_vk_present_submit_rest(VkImage image, VkFormat format, uint32_t width, uint32_t height, VkImageLayout rest, const int32_t crop[4], int32_t interval, int *pending) __attribute__((weak));
extern int dm_vk_present_finish(void) __attribute__((weak));
// The safe-mode ladder (gfx/vulkan/engine/xbg_safe_mode.inc; weak): a lost device / a fence that never signals, once per process.
extern int xbg_safe_mode_record(const char *why) __attribute__((weak));
// [ETERNAL 7.4 3.12] route B's ladder (host/hle_etr_safe.c; weak): the test DM_GFX_FAKE_GPU_CRASH before a submit (1 = fail it with
// VK_ERROR_DEVICE_LOST, 2 = count a fence that never signalled; rec raises SIGBUS inside), and the note for the app after a device loss
extern int vkn_safe_fake_submit(void) __attribute__((weak));
extern void vkn_safe_note_lost(const char *where) __attribute__((weak));

enum { SUBS = 64, LIST = 96, PRO_RING = 8, PRES_RING = 4, LAST_MAX = 64, STAMPS = 32, SQ = 3 };   // [gidle 3.12] SQ: queries a stamp pair
enum { FENCE_CAP_NS = 5000000000ull };
enum { B_IDLE, B_REC, B_ENDED, B_LISTED, B_SUBMITTED, B_CHAINED };   // [П3] B_CHAINED: ended, listed after its parent's buffer (vkn_mtf_split)

typedef struct { uint64_t serial; uint8_t state, gated; const volatile uint32_t *gw; int gmode; uint32_t gval;
                 VkEvent ev[VKN_MTF_MARKS]; uint32_t nmark, gen;   // [2.13] the fence marks of this buffer; gen: its begins (atomic)
                 VkEvent gev; VkCommandBuffer gcb; uint8_t gg, gset; uint64_t gsince;
                 uint8_t chain[VKN_MTF_CHAIN]; uint32_t nchain; } mtf_buf;   // [П3] the contexts whose buffers (same slot) follow this one in the list;   // [pres 27.11] its GPU-waited gate: the event, the
                 // pre-recorded wait buffer (made once), submitted with the GPU wait / the host set it, when it was submitted (CPU ns)
typedef struct { uint32_t slot; int open; uint32_t redir; mtf_buf b[VKN_MT_RING]; } mtf_ctx;   // [П3] redir: tail + 1 while the recording goes on there
// [5.5f.1 2.12] first..last: the serials it carries; busy: holds its fence (in flight, or confirmed while a waiter still waits on the fence);
// freeme: confirmed (the fence signalled / the device lost), freed by its last waiter; hung: reported once as not finished after the cap
typedef struct { VkFence fence; uint64_t first, last; uint8_t busy, freeme, hung; uint32_t waiters; } mtf_sub;
typedef struct { uint32_t ctx, slot; uint64_t serial; uint64_t blocked_ns; } mtf_item;
// [ovl 27.11] a pair of pre-recorded timestamp buffers around one submit (the timeline); reusable once its submit finished
typedef struct { VkCommandBuffer top, bot; uint64_t last, cpu_ns; uint32_t nbuf, cause; uint8_t used, read; } mtf_stamp;

static struct {
    int on, vk; vkn_mtf_cfg cfg; VkDevice dev; VkQueue queue;
    pthread_mutex_t mu;
    mtf_ctx c[VKN_MT_CTX_MAX];
    mtf_sub sub[SUBS];
    mtf_item list[LIST]; uint32_t nlist;
    _Atomic uint64_t qserial;   // written under mu; [5.15ж 1.12] read without it by vkn_mtf_queued (was lock + unlock per pool lookup of route B)
    uint64_t flush_upto;   // under mu
    // [5.5f.1 2.12] under mu: the first serial of the submit in progress (0 none; in flight for done_recalc_locked while it takes a fence), the
    // fence slots in use (SUBS; host tests fewer), the device-lost latch of the completion model (any FAULTCHECK), the fence wait cap
    uint64_t pend_first; int nsubs, dev_lost; uint64_t fence_cap_ns;
    _Atomic uint64_t done;
    VkCommandPool pool; VkCommandBuffer pro[PRO_RING], pres[PRES_RING]; uint64_t pro_serial[PRO_RING], pres_serial[PRES_RING];
    uint32_t pro_cur, pres_cur; int pro_open; uint32_t pro_cmds;
    uint64_t present_serial[4]; uint32_t npresents;   // the frame end: the serials of the last presents
    VkCommandBuffer last[LAST_MAX]; uint32_t nlast;
    vkn_mtf_stats st; uint32_t red_gate, red_fence, red_fail;
    int cause;   // [2.13] VKN_MTF_C_* of the pump / submit in progress (under mu)
    // [2.13] the event entry points through vkGetDeviceProcAddr (libdm.so's Vulkan trampolines list only what the old path links); NULL = no marks
    PFN_vkCreateEvent ev_create; PFN_vkDestroyEvent ev_destroy; PFN_vkResetEvent ev_reset; PFN_vkGetEventStatus ev_status; PFN_vkCmdSetEvent ev_cmd_set;
    // [С4/1 fast28 26.11] the failure hook, the device-lost latch, the contexts of the submit in progress (under mu)
    vkn_mtf_fail_fn fail_fn; int lost_stop, failed_once; _Atomic int lost; uint32_t cur_mask;
    // [ovl 27.11] the timeline: its hook, the GPU stamps (query pool of 2 x STAMPS, the ring of buffer pairs; made at the first submit)
    vkn_mtf_tl_fn tl; VkQueryPool sq; mtf_stamp stamp[STAMPS]; uint32_t st_cur; int st_tried; double tick_ns;
    // [pres 27.11] the GPU-waited gates: entry points (vkGetDeviceProcAddr, as the marks'), how many are submitted and still closed (under mu)
    PFN_vkCmdWaitEvents ev_cmd_wait; PFN_vkSetEvent ev_set; uint32_t gpend;
    // [Р27 3.12] vkn_mtf_suspend (under mu): suspended (presents wait at their start, no closed gate goes to the GPU as a GPU wait), presents
    // past their start (the suspend waits for them), the condition the waiting presents sleep on (broadcast at the release)
    int held; uint32_t pres_in; pthread_cond_t hcv;
} g = {.mu = PTHREAD_MUTEX_INITIALIZER, .hcv = PTHREAD_COND_INITIALIZER};
static void gg_check_locked(int force, int by_poke);   // [pres 27.11] below the gates
#define ST(f, v) __atomic_add_fetch(&g.st.f, (v), __ATOMIC_RELAXED)
static uint64_t done_get(void) { return atomic_load_explicit(&g.done, memory_order_acquire); }
static void done_set(uint64_t s) { uint64_t d = done_get(); while (s > d && !atomic_compare_exchange_weak_explicit(&g.done, &d, s, memory_order_acq_rel, memory_order_acquire)) {} }
// [5.5f.1 2.12] The completion model (review 01, 02). Every serial up to qserial is in one of three places: the list (queued, not submitted),
// a submit in flight (its fence not yet seen signalled; the one being submitted counts) or resolved (its fence signalled, its submit failed /
// was dropped and never reached the GPU, or the device is lost). done = the newest serial with every serial up to it resolved, so it never
// passes work the GPU may still read: a failing submit N leaves N-1 held (it used to raise done past N-1), and a fence wait that runs out
// releases nothing - the fence slot, its buffers and what they use stay held until the fence signals or the device is declared lost (it
// used to count a 5 s timeout as done: the next begin reset a buffer the GPU still read and the fence was reset while pending). Under mu.
static void done_recalc_locked(void) {
    uint64_t lo = atomic_load_explicit(&g.qserial, memory_order_relaxed);
    if (g.nlist && g.list[0].serial - 1 < lo) lo = g.list[0].serial - 1;   // (the list is in serial order)
    if (g.pend_first && g.pend_first - 1 < lo) lo = g.pend_first - 1;
    for (int i = 0; i < g.nsubs; i++) { const mtf_sub *x = &g.sub[i]; if (x->busy && !x->freeme && x->first - 1 < lo) lo = x->first - 1; }
    done_set(lo);
}
static void sub_free(mtf_sub *x) { x->busy = 0; x->freeme = 0; x->hung = 0; }
static void sub_confirm_nr(mtf_sub *x) { if (x->waiters) x->freeme = 1; else sub_free(x); }   // its work finished (no recalc: the caller's)
static void dev_lost_locked(const char *where);
const char *vkn_mtf_result_name(int r) {
    switch (r) {
        case VK_SUCCESS: return "VK_SUCCESS"; case VK_TIMEOUT: return "VK_TIMEOUT"; case VK_NOT_READY: return "VK_NOT_READY";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY"; case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED"; case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR"; case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR"; case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        default: return "VkResult";
    }
}
void vkn_mtf_set_fail_hook(vkn_mtf_fail_fn fn, int lost_stop) { pthread_mutex_lock(&g.mu); g.fail_fn = fn; g.lost_stop = lost_stop; pthread_mutex_unlock(&g.mu); }
int vkn_mtf_lost(void) { return atomic_load_explicit(&g.lost, memory_order_acquire); }
// a failing submit / present (under mu): counted by kind; the first one calls the hook; DEVICE_LOST latches when asked
static void fail_note(VkResult r, int what) {
    if (r == VK_ERROR_DEVICE_LOST) ST(submit_lost, what == 0); else ST(submit_other, what == 0);
    g.st.last_fail = (int32_t)r;
    if (!g.failed_once) { g.failed_once = 1; if (g.fail_fn) g.fail_fn((int)r, g.cur_mask, what); }
    if (r == VK_ERROR_DEVICE_LOST) dev_lost_locked(what ? "the present" : "vkQueueSubmit");
}
// [5.5f.1 2.12] VK_ERROR_DEVICE_LOST seen anywhere (a submit, the present, a fence wait / status): a latch, whatever FAULTCHECK says - every
// submit in flight counts as finished (the GPU runs nothing any more; its fences may never signal) and later ones as soon as they are made.
// lost_stop (FAULTCHECK bit 4) also stops submits and presents (vkn_mtf_lost), as before. Under mu.
static void safe_count(const char *what, VkResult r);
static void dev_lost_locked(const char *where) {
    if (!g.dev_lost) {
        g.dev_lost = 1; vkn_logf(RED "mtf: VK_ERROR_DEVICE_LOST at %s: every submit in flight counts as finished from now on (the GPU is gone)", where);
        safe_count(where, VK_ERROR_DEVICE_LOST);   // [7.4] a loss seen by a fence wait / status counts too (once per process: the ladder's record)
        if (vkn_safe_note_lost) vkn_safe_note_lost(where);
    }
    if (g.lost_stop && !atomic_load(&g.lost)) {
        atomic_store_explicit(&g.lost, 1, memory_order_release); g.st.lost = 1;
        vkn_logf(RED "mtf: GPU LOST (VK_ERROR_DEVICE_LOST): nothing is submitted or presented from now on (DM_VK_NATIVE_FAULTCHECK bit 4); the game must be restarted");
    }
    for (int i = 0; i < g.nsubs; i++) { mtf_sub *x = &g.sub[i]; if (x->busy && !x->freeme) { ST(fence_lost, 1); sub_confirm_nr(x); } }
    done_recalc_locked();
}


int vkn_mtf_on(void) { return g.on; }
int vkn_mtf_submit_mode(void) { return g.cfg.submit; }
void vkn_mtf_test_set_submit(int m);   // host tests: the submit mode at run time (one process has one core instance)
void vkn_mtf_test_set_submit(int m) { pthread_mutex_lock(&g.mu); g.cfg.submit = m; pthread_mutex_unlock(&g.mu); }
void vkn_mtf_test_set_stamps(int on);   // [ovl 27.11] host tests: the timeline's stamps at run time (made at the next submit)
void vkn_mtf_test_set_stamps(int on) { pthread_mutex_lock(&g.mu); g.cfg.stamps = on; pthread_mutex_unlock(&g.mu); }
void vkn_mtf_test_set_gpu_gate(int on);   // [pres 27.11] host tests: the GPU-waited gates at run time
void vkn_mtf_test_set_gpu_gate(int on) { pthread_mutex_lock(&g.mu); g.cfg.gpu_gate = on; pthread_mutex_unlock(&g.mu); }

// ---- [apres 3.12] the asynchronous present (cfg.apresent, vkn_mtf.h) ----
// One present thread ("dm-present", made at the first asynchronous present) runs phase B of the present phase A left: depth 1 (the next present's
// acquire must not overtake it, so a second one could never be queued). ap.busy: from the post to the end of phase B - the cheap check of the
// waits below. ap.mu is never held together with g.mu (the thread takes g.mu after phase B for the stats, pres_in and the failure path).
enum { AP_ORDER_CAP_NS = 100000000ull, AP_ORDER_SLICE_NS = 2000000 };
static struct {
    pthread_mutex_t mu; pthread_cond_t cv;   // cv: a job posted / phase B done
    pthread_t th; int started, stop, job;    // under mu
    uint64_t post_ns;                        // under mu: when phase A handed the job over
    _Atomic int busy, mode;                  // busy: a phase B posted and not finished; mode: the last present's (vkn_mtf_apresent_mode)
    uint64_t ab_k;                           // under g.mu: the A/B period of the last present + 1 (0 = none yet)
} ap = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};
void vkn_mtf_test_set_apresent(int on, uint32_t ab_s, int present_rest);   // [apres 3.12] host tests: the asynchronous present (and present_rest) at run time
void vkn_mtf_test_set_apresent(int on, uint32_t ab_s, int present_rest) { pthread_mutex_lock(&g.mu); g.cfg.apresent = on; g.cfg.apresent_ab_s = ab_s; g.cfg.present_rest = present_rest; ap.ab_k = 0; pthread_mutex_unlock(&g.mu); }
static int ap_busy(void) { return atomic_load_explicit(&ap.busy, memory_order_acquire); }
static void *ap_main(void *arg) {
    (void)arg;
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), "dm-present");
#endif
    pthread_mutex_lock(&ap.mu);
    for (;;) {
        while (!ap.job && !ap.stop) pthread_cond_wait(&ap.cv, &ap.mu);
        if (!ap.job) break;   // stopped with nothing left
        const uint64_t post = ap.post_ns;
        pthread_mutex_unlock(&ap.mu);
        const uint64_t t0 = vkn_now_ns();
        const int r = dm_vk_present_finish ? dm_vk_present_finish() : 0;
        const uint64_t t1 = vkn_now_ns(), b = t1 - t0, hd = t0 > post ? t0 - post : 0;
        pthread_mutex_lock(&g.mu);
        g.st.apr_b++; g.st.apr_b_ns += b; if (b > g.st.apr_b_max_ns) g.st.apr_b_max_ns = b;
        g.st.apr_hand_ns += hd; if (hd > g.st.apr_hand_max_ns) g.st.apr_hand_max_ns = hd;
        if (r) {   // the failure path of a present (as present_impl's): counted, red, the fail hook, the device-lost latch
            ST(present_fail, 1); g.st.apr_fail++;
            if (g.red_fail++ < 16) vkn_logf(RED "mtf: the presenter's vkQueuePresentKHR failed on the present thread (%s, %d) [apres]", vkn_mtf_result_name(r), r);
            fail_note((VkResult)r, 1);
        }
        if (g.pres_in) g.pres_in--;   // (vkn_mtf_present left it counted: a suspend waits for this phase B)
        pthread_mutex_unlock(&g.mu);
        pthread_mutex_lock(&ap.mu);
        ap.job = 0; atomic_store_explicit(&ap.busy, 0, memory_order_release); pthread_cond_broadcast(&ap.cv);
    }
    pthread_mutex_unlock(&ap.mu);
    return NULL;
}
static int ap_post(void) {   // phase A left a present: 1 = handed to the present thread, 0 = no thread (the caller runs phase B itself)
    pthread_mutex_lock(&ap.mu);
    if (!ap.started) {
        if (pthread_create(&ap.th, NULL, ap_main, NULL)) { pthread_mutex_unlock(&ap.mu); return 0; }
        ap.started = 1;
    }
    ap.job = 1; ap.post_ns = vkn_now_ns(); atomic_store_explicit(&ap.busy, 1, memory_order_release);
    pthread_cond_broadcast(&ap.cv);
    pthread_mutex_unlock(&ap.mu);
    return 1;
}
// a present's start: the previous phase B first (the "room" in the queue of depth 1). The caller holds no lock of vkn_mtf's.
static void ap_room(void) {
    if (!ap_busy()) return;
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&ap.mu); while (ap.job) pthread_cond_wait(&ap.cv, &ap.mu); pthread_mutex_unlock(&ap.mu);
    const uint64_t d = vkn_now_ns() - t0;
    pthread_mutex_lock(&g.mu); g.st.apr_room_waits++; g.st.apr_room_ns += d; pthread_mutex_unlock(&g.mu);
}
// before a vkQueueSubmit of the next frame (flush, early flush, begin of a listed buffer, CPU-gated tail, submit-each): the previous present's
// phase B first, so its vkQueuePresentKHR (Android: the image's release, itself a queue operation) is ahead of the next frame's work in queue
// order, as NVN's present on the Switch. Bounded (AP_ORDER_CAP_NS, then the submit goes: counted as a miss there). The caller holds no lock of
// vkn_mtf's (phase B takes the presenter's locks and, on its waits, g.mu through vkn_mtf_gate_tick).
static void ap_order(void) {
    if (!ap_busy()) return;
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&ap.mu);
    while (ap.job && vkn_now_ns() - t0 < AP_ORDER_CAP_NS) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += AP_ORDER_SLICE_NS; if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&ap.cv, &ap.mu, &ts);
    }
    pthread_mutex_unlock(&ap.mu);
    const uint64_t d = vkn_now_ns() - t0;
    pthread_mutex_lock(&g.mu); g.st.apr_order_waits++; g.st.apr_order_ns += d; pthread_mutex_unlock(&g.mu);
}
static void ap_stop(void) {   // vkn_mtf_fini: the thread finishes what is posted and ends
    pthread_mutex_lock(&ap.mu); const int st = ap.started; ap.stop = 1; pthread_cond_broadcast(&ap.cv); pthread_mutex_unlock(&ap.mu);
    if (st) pthread_join(ap.th, NULL);
    pthread_mutex_lock(&ap.mu); ap.started = 0; ap.stop = 0; ap.job = 0; atomic_store(&ap.busy, 0); atomic_store(&ap.mode, 0); pthread_mutex_unlock(&ap.mu);
}
int vkn_mtf_apresent_able(void) { return g.cfg.present_rest && dm_vk_present_submit_rest && dm_vk_present_finish; }
int vkn_mtf_apresent_mode(void) { return atomic_load_explicit(&ap.mode, memory_order_relaxed); }
// this present's mode (under mu): cfg.apresent, the A/B period (a log line at every switch)
static int ap_mode_locked(void) {
    if (!g.cfg.apresent || !vkn_mtf_apresent_able()) return 0;
    if (!g.cfg.apresent_ab_s) return 1;
    const uint64_t k = vkn_now_ns() / ((uint64_t)g.cfg.apresent_ab_s * 1000000000ull);
    const int m = (k & 1) ? 0 : 1;
    if (ap.ab_k != k + 1) {
        if (ap.ab_k) g.st.apr_switches++;
        ap.ab_k = k + 1;
        vkn_logf("mtf: apresent A/B [apres]: %s from now on (DM_VK_NATIVE_APRESENT_AB=%u s; switches so far %llu)",
                 m ? "ASYNC (vkQueuePresentKHR on the present thread)" : "SYNC (one presenter call, as DM_VK_NATIVE_APRESENT=0)", g.cfg.apresent_ab_s, (unsigned long long)g.st.apr_switches);
    }
    return m;
}
// [5.5f.1 2.12] host tests: the fence wait cap (0 = the default 5 s), the fence slots in use (n <= SUBS; refused while a slot >= n is busy)
static void reap_locked(void);
void vkn_mtf_test_set_fence_cap(uint64_t ns);
void vkn_mtf_test_set_fence_cap(uint64_t ns) { pthread_mutex_lock(&g.mu); g.fence_cap_ns = ns ? ns : FENCE_CAP_NS; pthread_mutex_unlock(&g.mu); }
int vkn_mtf_test_set_subs(int n);
int vkn_mtf_test_set_subs(int n) {
    if (n < 1 || n > SUBS) return -1;
    pthread_mutex_lock(&g.mu);
    if (g.vk) reap_locked();
    int rc = 0;
    for (int i = n; i < SUBS; i++) if (g.sub[i].busy) rc = -1;
    if (!rc) g.nsubs = n;
    pthread_mutex_unlock(&g.mu);
    return rc;
}
int vkn_mtf_init(const vkn_mtf_cfg *cfg) {
    if (g.on) return 0;
    if (!cfg || !cfg->nctx || cfg->nctx > VKN_MT_CTX_MAX || !vkn_mt_on()) { vkn_logf(RED "mtf: bad configuration or vkn_mt not initialised"); return -1; }
    g.cfg = *cfg; if (!g.cfg.gate_ms) g.cfg.gate_ms = 50;
    g.cfg.submit = cfg->submit == VKN_MTF_SUBMIT_EACH ? VKN_MTF_SUBMIT_EACH : VKN_MTF_SUBMIT_ONE;
    g.nsubs = SUBS; g.fence_cap_ns = FENCE_CAP_NS;   // [5.5f.1]
    g.on = 1;
    return 0;
}
// the Vulkan objects, at the first begin with a device (under mu)
static int vk_init_locked(void) {
    if (g.vk) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return -1;
    if (vkn_mt_vk_init() != 0) return -1;
    g.dev = d->dev; g.queue = d->queue;
    VkResult r = VK_SUCCESS;
    for (int i = 0; i < SUBS && r == VK_SUCCESS; i++) { const VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; r = vkCreateFence(g.dev, &fi, NULL, &g.sub[i].fence); }
    const VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = d->family};
    if (r == VK_SUCCESS) r = vkCreateCommandPool(g.dev, &pi, NULL, &g.pool);
    if (r == VK_SUCCESS) { const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = PRO_RING};
                           r = vkAllocateCommandBuffers(g.dev, &ai, g.pro); }
    if (r == VK_SUCCESS) { const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = PRES_RING};
                           r = vkAllocateCommandBuffers(g.dev, &ai, g.pres); }
    if (r != VK_SUCCESS) {
        for (int i = 0; i < SUBS; i++) if (g.sub[i].fence) { vkDestroyFence(g.dev, g.sub[i].fence, NULL); g.sub[i].fence = VK_NULL_HANDLE; }
        if (g.pool) vkDestroyCommandPool(g.dev, g.pool, NULL);
        g.pool = VK_NULL_HANDLE;
        vkn_logf(RED "mtf: fences / prologue pool not created (VkResult %d): no native frame", (int)r);
        return -1;
    }
    g.vk = 1;
    g.ev_create = (PFN_vkCreateEvent)vkGetDeviceProcAddr(g.dev, "vkCreateEvent"); g.ev_destroy = (PFN_vkDestroyEvent)vkGetDeviceProcAddr(g.dev, "vkDestroyEvent");   // [2.13]
    g.ev_reset = (PFN_vkResetEvent)vkGetDeviceProcAddr(g.dev, "vkResetEvent"); g.ev_status = (PFN_vkGetEventStatus)vkGetDeviceProcAddr(g.dev, "vkGetEventStatus");
    g.ev_cmd_set = (PFN_vkCmdSetEvent)vkGetDeviceProcAddr(g.dev, "vkCmdSetEvent");
    if (!g.ev_create || !g.ev_destroy || !g.ev_reset || !g.ev_status || !g.ev_cmd_set) { g.ev_create = NULL; vkn_logf(RED "mtf: no VkEvent entry points: fence marks off (a CommandBufferFenceSync is done with its submit)"); }
    g.ev_cmd_wait = (PFN_vkCmdWaitEvents)vkGetDeviceProcAddr(g.dev, "vkCmdWaitEvents"); g.ev_set = (PFN_vkSetEvent)vkGetDeviceProcAddr(g.dev, "vkSetEvent");   // [pres 27.11]
    if (g.cfg.gpu_gate && (!g.ev_create || !g.ev_cmd_wait || !g.ev_set)) vkn_logf(RED "mtf: no vkCmdWaitEvents / vkSetEvent: event gates stay on the CPU (the present waits for the gated tail, as DM_VK_NATIVE_PRESENT_NOWAIT=0)");
    vkn_logf("mtf: native frame ready: %u contexts x %d ring buffers, %s, %d fences, prologue ring %d, gate cap %u ms, presenter %s", g.cfg.nctx, VKN_MT_RING,
             g.cfg.submit == VKN_MTF_SUBMIT_ONE ? "one vkQueueSubmit of the frame list at the engine's QueueFlush (DM_VK_NATIVE_SUBMIT=1)" : "one vkQueueSubmit per queued buffer (DM_VK_NATIVE_SUBMIT=0, as the game)",
             SUBS, PRO_RING, g.cfg.gate_ms, dm_vk_present_image ? "dm_vk_present_image" : "none (frames are not shown)");
    return 0;
}

// ---- fences ----
// Every in-flight submit whose fence signalled: confirmed (slot free, or freed by its last waiter); done recalculated. Under mu.
static void reap_locked(void) {
    gg_check_locked(1, 0);   // [pres 27.11] (every poll of the GPU also opens / forces the GPU-waited gates; nothing when none is closed)
    for (int i = 0; i < g.nsubs; i++) {
        mtf_sub *x = &g.sub[i];
        if (!x->busy || x->freeme) continue;
        if (g.dev_lost) { ST(fence_lost, 1); sub_confirm_nr(x); continue; }   // [5.5f.1] (submits made after the loss)
        const VkResult r = vkGetFenceStatus(g.dev, x->fence);
        if (r == VK_SUCCESS) sub_confirm_nr(x);
        else if (r == VK_ERROR_DEVICE_LOST) { dev_lost_locked("vkGetFenceStatus"); return; }
    }
    done_recalc_locked();   // [5.5f.1] (also after a failed submit / the list moved on)
}
static void safe_count(const char *what, VkResult r) {
    if (!xbg_safe_mode_record || (r != VK_ERROR_DEVICE_LOST && r != VK_TIMEOUT)) return;
    char w[160]; snprintf(w, sizeof w, "%s %s in the native frame (vkn_mtf)", r == VK_ERROR_DEVICE_LOST ? "VK_ERROR_DEVICE_LOST in" : "GPU hang: fence wait timed out in", what);
    if (xbg_safe_mode_record(w) > 0) vkn_logf(RED "mtf: %s: counted for the safe-mode ladder (gfx-safe-mode)", w);
}
// [5.5f.1 2.12] a submit not finished after the cap (or a failing wait): counted (fence_timeouts), the safe-mode ladder, one red line - once a
// submit; it stays held (never counted as done) until its fence signals or the device is lost. Under mu.
static void hung_note_locked(mtf_sub *x, VkResult r, const char *what, uint64_t t0) {
    if (x->hung || !x->busy || x->freeme) return;
    x->hung = 1; ST(fence_timeouts, 1); safe_count(what, r);
    if (g.red_fence++ < 16) vkn_logf(RED "mtf: a submit (items %llu..%llu) not finished by the GPU after %.1f s (%s: %s, VkResult %d): still held, its buffers are not reused before its fence signals or the device is lost",
                                     (unsigned long long)x->first, (unsigned long long)x->last, (vkn_now_ns() - t0) / 1e9, what, vkn_mtf_result_name((int)r), (int)r);
}
// [5.5f.1 2.12] Waits under mu until x is confirmed: its fence signalled or the device lost (a timeout is reported once and waited again).
// Closed GPU-waited gates are forced each round: nothing on the GPU may wait for a host signal that needs mu. Rare: 64 / 8 submits back.
static void sub_wait_locked(mtf_sub *x, const char *what) {
    const uint64_t t0 = vkn_now_ns();
    while (x->busy && !x->freeme && !g.dev_lost) {
        gg_check_locked(2, 0);
        const VkResult r = vkWaitForFences(g.dev, 1, &x->fence, VK_TRUE, g.fence_cap_ns);
        if (r == VK_SUCCESS) { sub_confirm_nr(x); done_recalc_locked(); break; }
        if (r == VK_ERROR_DEVICE_LOST) { dev_lost_locked(what); break; }
        hung_note_locked(x, r, what, t0);
        if (r != VK_TIMEOUT) { struct timespec d = {0, 1000000}; nanosleep(&d, NULL); }   // (out of memory: again after a pause)
    }
}
static mtf_sub *oldest_locked(int no_waiters) {   // the oldest submit in flight (not confirmed); no_waiters: only one no other thread waits on
    mtf_sub *o = NULL;
    for (int i = 0; i < g.nsubs; i++) { mtf_sub *x = &g.sub[i]; if (x->busy && !x->freeme && !(no_waiters && x->waiters) && (!o || x->first < o->first)) o = x; }
    return o;
}
// A free fence slot (under mu); waits for the oldest submit when all are in flight (counted as a ring wait).
static mtf_sub *sub_take_locked(void) {
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < g.nsubs; i++) if (!g.sub[i].busy) return &g.sub[i];
        reap_locked();
    }
    // [5.5f.1] every slot in flight (never in a frame): wait for the oldest submit NO other thread waits on - a slot with a waiter keeps its
    // fence until that waiter leaves (the review's addendum: this submit used to be dropped, "no free fence ... buffers lost")
    for (int round = 0; round < 4; round++) {
        mtf_sub *old = oldest_locked(1);
        if (!old) return NULL;   // (every submit in flight has a waiter: more waiting threads than slots)
        const uint64_t t0 = vkn_now_ns();
        sub_wait_locked(old, "vkWaitForFences (fence ring)");
        ST(ring_waits, 1); ST(ring_wait_ns, vkn_now_ns() - t0);
        reap_locked();
        for (int i = 0; i < g.nsubs; i++) if (!g.sub[i].busy) return &g.sub[i];
    }
    return NULL;
}

// ---- the prologue (under mu) ----
static int pro_open_locked(void) {
    if (g.pro_open) return 0;
    const uint32_t k = g.pro_cur % PRO_RING;
    if (g.pro_serial[k] > done_get()) {   // its last submit still runs: wait (rare: 8 submits back)
        reap_locked();
        // [5.5f.1] until done passes it (only a confirmed fence moves done; the oldest submit in flight first); none in flight: its submit is
        // resolved (only a listed item still holds done back). [pres 27.11] closed GPU gates forced by the wait (never in a frame)
        for (mtf_sub *o; g.pro_serial[k] > done_get() && !g.dev_lost && (o = oldest_locked(0)) != NULL; reap_locked()) sub_wait_locked(o, "vkWaitForFences (prologue ring)");
        ST(ring_waits, 1);
    }
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkResetCommandBuffer(g.pro[k], 0) != VK_SUCCESS || vkBeginCommandBuffer(g.pro[k], &bi) != VK_SUCCESS) return -1;
    g.pro_open = 1; g.pro_cmds = 0;
    return 0;
}
int vkn_mtf_prologue(vkn_mtf_pro_fn fn, void *arg) {
    if (!g.on || !fn) return -1;
    pthread_mutex_lock(&g.mu);
    int rc = -1;
    if (!vk_init_locked() && !pro_open_locked()) { fn(g.pro[g.pro_cur % PRO_RING], arg); g.pro_cmds++; ST(prologue_cmds, 1); if (g.gpend) ST(gg_pro_behind, 1); rc = 0; }
    pthread_mutex_unlock(&g.mu);
    return rc;
}

// [ovl 27.11] the stamp ring (under mu, a device): a query pool and 2 x STAMPS buffers recorded once (reset the pair + a BOTTOM_OF_PIPE
// timestamp / a BOTTOM_OF_PIPE timestamp); without timestamps on the queue (timestampPeriod 0) the timeline stays CPU only.
// [gidle 3.12] SQ queries a pair: [0] TOP_OF_PIPE first (the command processor reached the submit), [1] BOTTOM_OF_PIPE (everything before
// finished), [2] the bottom buffer's BOTTOM_OF_PIPE (this submit finished)
static void stamps_init_locked(void) {
    g.st_tried = 1;
    const vkn_dev *d = vkn_device();
    if (!d || d->props.limits.timestampPeriod <= 0.0f) { vkn_logf("mtf: no GPU timestamps on this device: the frame timeline is CPU only"); return; }
    const VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = SQ * STAMPS};
    if (vkCreateQueryPool(g.dev, &qi, NULL, &g.sq) != VK_SUCCESS) { g.sq = VK_NULL_HANDLE; vkn_logf(RED "mtf: timeline query pool not created: CPU only"); return; }
    VkCommandBuffer cb[2 * STAMPS];
    const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2 * STAMPS};
    VkResult r = vkAllocateCommandBuffers(g.dev, &ai, cb);
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    for (uint32_t i = 0; i < STAMPS && r == VK_SUCCESS; i++) {
        g.stamp[i].top = cb[2 * i]; g.stamp[i].bot = cb[2 * i + 1];
        if ((r = vkBeginCommandBuffer(g.stamp[i].top, &bi)) != VK_SUCCESS) break;
        vkCmdResetQueryPool(g.stamp[i].top, g.sq, SQ * i, SQ);
        vkCmdWriteTimestamp(g.stamp[i].top, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g.sq, SQ * i);   // [gidle 3.12]
        vkCmdWriteTimestamp(g.stamp[i].top, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.sq, SQ * i + 1);
        if ((r = vkEndCommandBuffer(g.stamp[i].top)) != VK_SUCCESS) break;
        if ((r = vkBeginCommandBuffer(g.stamp[i].bot, &bi)) != VK_SUCCESS) break;
        vkCmdWriteTimestamp(g.stamp[i].bot, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.sq, SQ * i + 2);
        r = vkEndCommandBuffer(g.stamp[i].bot);
    }
    if (r != VK_SUCCESS) { vkDestroyQueryPool(g.dev, g.sq, NULL); g.sq = VK_NULL_HANDLE; vkn_logf(RED "mtf: timeline stamp buffers not recorded (VkResult %d): CPU only", (int)r); return; }
    g.tick_ns = d->props.limits.timestampPeriod;
    vkn_logf("mtf: frame timeline stamps on: %d pairs, %.3f ns a tick", STAMPS, g.tick_ns);
}
// ---- submit (under mu): [the open prologue] + bufs, one vkQueueSubmit, one fence; *serial = the newest item it carries ----
// [pres 27.11] nb buffers in bufs carrying nitems list items (a GPU-waited gate adds its wait buffer before its item); tlflag goes to the
// timeline's cause (VKN_MTF_TL_CAUSE_GPU_TAIL: this submit is a tail whose gate the GPU waits for). [5.5f.1] first..last: the serials it carries
// (a failure resolves them: done_recalc_locked - never done_set(last) past an earlier submit still in flight)
static int submit_x_locked(VkCommandBuffer *bufs, uint32_t nb, uint32_t nitems, uint64_t first, uint64_t last, uint32_t tlflag);
static int submit_locked(VkCommandBuffer *bufs, uint32_t n, uint64_t last) { return submit_x_locked(bufs, n, n, last, last, 0); }
static int submit_fail_locked(int pro) { g.pend_first = 0; if (pro >= 0) g.pro_serial[pro] = 0; done_recalc_locked(); return -1; }   // [5.5f.1] (nothing of it on the GPU)
static int submit_x_locked(VkCommandBuffer *bufs, uint32_t nb, uint32_t nitems, uint64_t first, uint64_t last, uint32_t tlflag) {
    VkCommandBuffer all[2 * LIST + 4]; uint32_t k = 0; const uint32_t n = nitems;
    g.pend_first = first ? first : last;   // [5.5f.1] in flight from here (the fence ring wait below reaps)
    int pro = -1, st = -1;
    if (g.cfg.stamps && !g.st_tried) stamps_init_locked();
    if (g.sq && g.cfg.stamps) {   // [ovl 27.11] a free stamp pair (its last submit finished; unread samples are dropped)
        const mtf_stamp *p = &g.stamp[g.st_cur % STAMPS];
        if (!p->used || p->last <= done_get()) { st = (int)(g.st_cur % STAMPS); all[k++] = p->top; } else ST(stamps_skipped, 1);
    }
    if (g.pro_open) {
        const uint32_t pk = g.pro_cur % PRO_RING;
        if (vkEndCommandBuffer(g.pro[pk]) == VK_SUCCESS) { all[k++] = g.pro[pk]; pro = (int)pk; ST(prologues, 1); }
        g.pro_open = 0; g.pro_cur++;
    }
    for (uint32_t i = 0; i < nb && k < 2 * LIST + 2; i++) all[k++] = bufs[i];
    if (k == (st >= 0 ? 1u : 0u)) { g.pend_first = 0; return 0; }
    if (st >= 0) all[k++] = g.stamp[st].bot;
    if (atomic_load_explicit(&g.lost, memory_order_acquire)) { ST(lost_submits_dropped, 1); return submit_fail_locked(pro); }   // [С4/1 fast28] the device is gone
    if (g.cause != VKN_MTF_C_FINI && ap_busy()) g.st.apr_order_miss++;   // [apres 3.12] the previous present's phase B still pending (ap_order's cap / a path without it)
    mtf_sub *s = sub_take_locked();
    if (!s) { ST(submit_fail, 1); if (g.red_fail++ < 16) vkn_logf(RED "mtf: no free fence for a submit: %u buffers lost", k); return submit_fail_locked(pro); }
    if (vkResetFences(g.dev, 1, &s->fence) != VK_SUCCESS) { ST(submit_fail, 1); return submit_fail_locked(pro); }
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = k, .pCommandBuffers = all};
    const uint64_t t_sub = g.tl || st >= 0 ? vkn_now_ns() : 0;
    const int fake = vkn_safe_fake_submit ? vkn_safe_fake_submit() : 0;   // [7.4] the safe-mode test (nothing unless DM_GFX_FAKE_GPU_CRASH armed it)
    if (fake == 2) safe_count("vkWaitForFences (test DM_GFX_FAKE_GPU_CRASH=hang)", VK_TIMEOUT);
    VkResult r = VK_ERROR_DEVICE_LOST;
    if (fake != 1) { vkn_queue_lock(); r = vkQueueSubmit(g.queue, 1, &si, s->fence); vkn_queue_unlock(); }
    if (r != VK_SUCCESS) {
        ST(submit_fail, 1); safe_count("vkQueueSubmit", r);
        if (g.red_fail++ < 16) vkn_logf(RED "mtf: vkQueueSubmit of %u buffers (contexts %#x) failed (%s, VkResult %d): their work is lost, waits on them return", k, g.cur_mask, vkn_mtf_result_name((int)r), (int)r);
        fail_note(r, 0);   // [С4/1 fast28] the first failure's report (the hook), the device-lost latch
        return submit_fail_locked(pro);
    }
    s->busy = 1; s->first = g.pend_first; s->last = last; s->waiters = 0; s->freeme = 0; s->hung = 0; g.pend_first = 0;
    if (pro >= 0) g.pro_serial[pro] = last;
    ST(submits, 1); ST(submit_bufs, n); ST(submits_by[g.cause < VKN_MTF_C_N ? g.cause : VKN_MTF_C_QUEUE], 1);
    g.nlast = k < LAST_MAX ? k : LAST_MAX; memcpy(g.last, all, sizeof all[0] * g.nlast);
    if (st >= 0) { mtf_stamp *p = &g.stamp[st]; p->used = 1; p->read = 0; p->last = last; p->cpu_ns = t_sub; p->nbuf = n; p->cause = (uint32_t)g.cause | tlflag; g.st_cur++; }
    if (g.tl) g.tl(VKN_MTF_TL_SUBMIT, last, (uint64_t)n | (uint64_t)((uint32_t)g.cause | tlflag) << 32, t_sub);
    return 0;
}
void vkn_mtf_set_tl(vkn_mtf_tl_fn fn) { pthread_mutex_lock(&g.mu); g.tl = fn; pthread_mutex_unlock(&g.mu); }
int vkn_mtf_stamps_take(vkn_mtf_stamp *out, int cap) {
    if (!g.on || !out || cap <= 0) return 0;
    pthread_mutex_lock(&g.mu);
    int n = 0;
    if (g.vk && g.sq) {
        reap_locked();
        const uint64_t d = done_get();
        for (uint32_t j = 0; j < STAMPS && n < cap; j++) {   // oldest first
            const uint32_t i = (g.st_cur + j) % STAMPS; mtf_stamp *p = &g.stamp[i];
            if (!p->used || p->read || p->last > d) continue;
            uint64_t t[SQ] = {0, 0, 0};   // [gidle 3.12] the CP, the begin, the end
            const VkResult r = vkGetQueryPoolResults(g.dev, g.sq, SQ * i, SQ, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT);
            p->read = 1;
            if (r != VK_SUCCESS || t[2] < t[1]) { ST(stamps_lost, 1); continue; }
            out[n++] = (vkn_mtf_stamp){p->last, p->cpu_ns, (uint64_t)((double)t[1] * g.tick_ns), (uint64_t)((double)t[2] * g.tick_ns), p->nbuf, p->cause,
                                       t[0] && t[0] <= t[1] ? (uint64_t)((double)t[0] * g.tick_ns) : 0};
        }
    }
    pthread_mutex_unlock(&g.mu);
    return n;
}
static int gate_open(const mtf_buf *b) {
    if (!b->gated || !b->gw) return 1;
    const uint32_t v = __atomic_load_n(b->gw, __ATOMIC_ACQUIRE);
    return b->gmode == VKN_MTF_GATE_GEQUAL_WRAP ? (int32_t)(v - b->gval) >= 0 : v == b->gval;
}
// ---- [pres 27.11] GPU-waited gates (cfg.gpu_gate) ----
// The engine's CommandBufferWaitEvent is a wait of the GPU front end on the event's memory word (Horizon / NVN: the CPU never waits; the
// job 0x33a7490 writes the word with EventSignal while the GPU runs the frame). Here: the buffer's own VkEvent and a buffer recorded once
// with vkCmdWaitEvents(HOST -> ALL_COMMANDS, host writes made visible to every later access) go right before the gated buffer in the same
// vkQueueSubmit, so the whole gated buffer waits on the GPU, as the CPU gate held the whole buffer (the engine records the wait first in
// END_FRAME); the host sets the event once the word holds the value. Legal (VUID-vkCmdWaitEvents-pEvents-01163): outside a render pass,
// srcStageMask = HOST. Under mu.
enum { GATE_SLICE_NS = 500000 };
static int gg_ready_locked(mtf_buf *b) {   // 0 = the event and its wait buffer exist
    if (!g.cfg.gpu_gate || !g.vk || !g.ev_create || !g.ev_cmd_wait || !g.ev_set) return -1;
    if (b->gcb) return 0;
    if (!b->gev) { const VkEventCreateInfo ei = {.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO}; if (g.ev_create(g.dev, &ei, NULL, &b->gev) != VK_SUCCESS) { b->gev = VK_NULL_HANDLE; return -1; } }
    VkCommandBuffer cb = VK_NULL_HANDLE;
    const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(g.dev, &ai, &cb) != VK_SUCCESS) return -1;
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    if (vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) return -1;   // (a failed buffer stays in the pool: freed with it)
    g.ev_cmd_wait(cb, 1, &b->gev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 1, &mb, 0, NULL, 0, NULL);
    if (vkEndCommandBuffer(cb) != VK_SUCCESS) return -1;
    b->gcb = cb;
    return 0;
}
static void gg_set_locked(mtf_buf *b, int how, uint64_t now) {   // how: 0 the signal (poke), 1 a poll, 2 forced
    g.ev_set(g.dev, b->gev); b->gset = 1; if (g.gpend) g.gpend--;
    const uint64_t d = now > b->gsince ? now - b->gsince : 0;
    ST(gg_closed_ns, d); if (d > g.st.gg_closed_max_ns) g.st.gg_closed_max_ns = d;
    if (how == 0) ST(gg_open_poke, 1); else if (how == 1) ST(gg_open_poll, 1); else ST(gg_forced, 1);
}
// Every submitted GPU-waited gate still closed: set when its word holds the value; force 1: also the ones closed for gate_ms (red), 2: all.
static void gg_check_locked(int force, int by_poke) {
    if (!g.gpend) return;
    const uint64_t now = vkn_now_ns();
    for (uint32_t c = 0; c < g.cfg.nctx; c++) for (int sl = 0; sl < VKN_MT_RING; sl++) {
        mtf_buf *b = &g.c[c].b[sl];
        if (!b->gg || b->gset) continue;
        if (gate_open(b)) { gg_set_locked(b, by_poke ? 0 : 1, now); continue; }
        if (force >= 2 || (force == 1 && now - b->gsince >= (uint64_t)g.cfg.gate_ms * 1000000ull)) {   // [Р27] 3: the suspend
            if (g.red_gate++ < 16) vkn_logf(RED "mtf: the GPU-waited event gate of context %u (word %#x, want %s %#x) still closed %.1f ms after its submit: set by the host (forced%s)", c,
                                            b->gw ? __atomic_load_n(b->gw, __ATOMIC_RELAXED) : 0u, b->gmode == VKN_MTF_GATE_GEQUAL_WRAP ? ">=" : "==", b->gval, (now - b->gsince) / 1e6,
                                            force == 3 ? ": the suspend - its signal did not come; the game stops on the frozen clock" : force == 2 ? ": a wait under the queue lock" : "");
            if (force == 3) ST(susp_gg_forced, 1);
            gg_set_locked(b, 2, now);
        }
    }
}
// Submits the listed items up to flush_upto, stopping at a closed gate (force: open it; a gate blocked longer than gate_ms is forced
// too when force_late). Under mu.
static void pump_locked(int force, int force_late, int by_poke) {
    uint32_t n = 0, ngg = 0; const uint64_t now = vkn_now_ns();
    uint8_t ggi[LIST];   // [pres 27.11] 1 = item n goes with a GPU wait for its gate
    while (n < g.nlist && g.list[n].serial <= g.flush_upto) {
        mtf_item *it = &g.list[n];
        mtf_buf *b = &g.c[it->ctx].b[it->slot];
        ggi[n] = 0;
        if (b->gated && !gate_open(b) && !force && g.cfg.gpu_gate && g.held && !it->blocked_ns) ST(susp_cpu_gates, 1);   // [Р27] (below: the CPU gate)
        if (b->gated && !gate_open(b) && !force && g.cfg.gpu_gate && !g.held) {   // [pres 27.11] the GPU waits for it: submitted now; [Р27] never while suspended
            if (gg_ready_locked(b) == 0) { ggi[n++] = 1; ngg++; continue; }
            if (!it->blocked_ns) ST(gg_fallback, 1);   // (no events / buffer: the CPU gate below; counted once an item)
        }
        if (b->gated && !gate_open(b)) {
            if (!it->blocked_ns) { it->blocked_ns = now; ST(gated_flushes, 1); }
            const int late = now - it->blocked_ns >= (uint64_t)g.cfg.gate_ms * 1000000ull;
            if (!force && !(force_late && late)) break;
            ST(gate_forced, 1); ST(gate_forced_by[g.cause < VKN_MTF_C_N ? g.cause : VKN_MTF_C_QUEUE], 1);
            static const char *const by[VKN_MTF_C_N] = {"the next QueueFlush", "an event signal", "the present", "the present", "a wait", "a begin", "the list", "the end"};
            if (g.red_gate++ < 16) vkn_logf(RED "mtf: the event wait of context %u (word %#x, want %s %#x) still closed after %.1f ms: submitted anyway (needed by %s)", it->ctx,
                                            __atomic_load_n(b->gw, __ATOMIC_RELAXED), b->gmode == VKN_MTF_GATE_GEQUAL_WRAP ? ">=" : "==", b->gval, (now - it->blocked_ns) / 1e6,
                                            by[g.cause < VKN_MTF_C_N ? g.cause : VKN_MTF_C_QUEUE]);
        } else if (b->gated && it->blocked_ns && by_poke) ST(gate_opens_poke, 1);
        n++;
    }
    if (!n) return;
    VkCommandBuffer bufs[2 * LIST]; uint32_t mask = 0, nb = 0, split = 0, nhead = 0; uint64_t split_last = 0;
    for (uint32_t i = 0; i < n; i++) {
        mtf_buf *b = &g.c[g.list[i].ctx].b[g.list[i].slot];
        if (ggi[i]) { if (!split && nb) { split = nb; nhead = i; split_last = g.list[i - 1].serial; } bufs[nb++] = b->gcb; }   // [pres 27.11] its GPU wait first
        bufs[nb++] = vkn_mt_vk_cb_slot(g.list[i].ctx, g.list[i].slot);
        b->state = B_SUBMITTED; mask |= g.list[i].ctx < 32 ? 1u << g.list[i].ctx : 0;
    }
    const uint64_t last = g.list[n - 1].serial;
    // [С4/1 fast28] (cur_mask: the contexts a failing submit carried) [pres 27.11] a GPU-waited tail is a vkQueueSubmit of its own right after
    // the head's (both now): the head's fence - its contexts' syncs - is not held by the gate, as at the CPU gate
    g.cur_mask = mask; int rc = 0;
    if (split) { submit_x_locked(bufs, split, nhead, g.list[0].serial, split_last, 0); rc = submit_x_locked(bufs + split, nb - split, n - nhead, g.list[nhead].serial, last, VKN_MTF_TL_CAUSE_GPU_TAIL); }
    else rc = submit_x_locked(bufs, nb, n, g.list[0].serial, last, ngg ? VKN_MTF_TL_CAUSE_GPU_TAIL : 0);
    g.cur_mask = 0;
    if (ngg && rc == 0) {   // [pres 27.11] closed on the GPU from now; a word that changed meanwhile is set at once (a poke waits for mu)
        const uint64_t t = vkn_now_ns();
        for (uint32_t i = 0; i < n; i++) if (ggi[i]) { mtf_buf *b = &g.c[g.list[i].ctx].b[g.list[i].slot]; b->gg = 1; b->gset = 0; b->gsince = t; g.gpend++; ST(gg_gates, 1); }
        gg_check_locked(0, by_poke);
    }
    memmove(g.list, g.list + n, sizeof g.list[0] * (g.nlist - n)); g.nlist -= n;
    done_recalc_locked();   // [5.5f.1] (a failed submit's items are resolved now)
}

// ---- recording ----
VkCommandBuffer vkn_mtf_begin(uint32_t ctx, uint32_t slot) {
    if (!g.on || ctx >= g.cfg.nctx) return VK_NULL_HANDLE;
    if (slot >= VKN_MT_RING) slot = (g.c[ctx].slot + 1) % VKN_MT_RING;
    ST(begins, 1);
    pthread_mutex_lock(&g.mu);
    if (vk_init_locked()) { pthread_mutex_unlock(&g.mu); ST(begin_fail, 1); return VK_NULL_HANDLE; }
    mtf_ctx *c = &g.c[ctx]; mtf_buf *b = &c->b[slot];
    if (c->open) { mtf_buf *o = &c->b[c->slot]; if (o->state == B_REC) { if (!c->redir) vkEndCommandBuffer(vkn_mt_vk_cb_slot(ctx, c->slot)); o->state = B_IDLE; } c->open = 0; }   // begun twice: the old one is dropped
    if (c->redir) { mtf_ctx *t = &g.c[c->redir - 1]; if (t->open) { vkEndCommandBuffer(vkn_mt_vk_cb_slot(c->redir - 1, t->slot)); t->b[t->slot].state = B_IDLE; t->open = 0; } c->redir = 0; ST(split_dropped, 1); }   // [П3]
    if (b->state == B_LISTED && ap_busy()) { pthread_mutex_unlock(&g.mu); ap_order(); pthread_mutex_lock(&g.mu); }   // [apres 3.12] (a submit follows)
    if (b->state == B_LISTED) { if (b->serial > g.flush_upto) g.flush_upto = b->serial; g.cause = VKN_MTF_C_BEGIN; pump_locked(1, 1, 0); ST(early_flushes, 1); }
    const uint64_t s = b->serial;
    pthread_mutex_unlock(&g.mu);
    if (s > done_get()) { const uint64_t t0 = vkn_now_ns(); vkn_mtf_wait(s, UINT64_MAX); ST(ring_waits, 1); ST(ring_wait_ns, vkn_now_ns() - t0); }
    vkn_mt_begin(ctx, slot);
    if (vkn_mt_vk_begin(ctx) != 0) { ST(begin_fail, 1); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g.mu);   // (the buffer's state is read by the submitting thread's pump)
    c->slot = slot; c->open = 1; b->state = B_REC; b->gated = 0; b->gw = NULL; b->nchain = 0;   // [П3] (its chain was listed with it)
    // [2.13] its fence marks: the last submission of this buffer finished (waited for above), so its events are free; gen first (a waiter
    // that still sees the old gen and then a reset event just polls once more)
    __atomic_add_fetch(&b->gen, 1, __ATOMIC_ACQ_REL);
    for (uint32_t k = 0; k < b->nmark && k < VKN_MTF_MARKS; k++) if (b->ev[k] && g.ev_reset) g.ev_reset(g.dev, b->ev[k]);
    b->nmark = 0;
    if (b->gg) {   // [pres 27.11] its GPU-waited gate: set (the GPU passed it: the last submission finished), back to unset for the next one
        if (!b->gset) gg_set_locked(b, 2, vkn_now_ns());   // (never: that submission could not finish with the event unset)
        if (g.ev_reset) g.ev_reset(g.dev, b->gev);
        b->gg = 0; b->gset = 0;
    }
    pthread_mutex_unlock(&g.mu);
    return vkn_mt_vk_cb(ctx);
}
static uint32_t live_ctx(uint32_t ctx) { const uint32_t r = __atomic_load_n(&g.c[ctx].redir, __ATOMIC_ACQUIRE); return r ? r - 1 : ctx; }   // [П3] where ctx records now
VkCommandBuffer vkn_mtf_cb(uint32_t ctx) {
    if (!g.on || ctx >= g.cfg.nctx || !g.c[ctx].open) return VK_NULL_HANDLE;
    const uint32_t l = live_ctx(ctx);
    return g.c[l].open ? vkn_mt_vk_cb_slot(l, g.c[l].slot) : VK_NULL_HANDLE;
}
// [П3] see vkn_mtf.h
VkCommandBuffer vkn_mtf_split(uint32_t ctx, const uint32_t *ins, uint32_t n, uint32_t tail) {
    if (!g.on || ctx >= g.cfg.nctx || tail >= g.cfg.nctx || tail == ctx || n + 1 > VKN_MTF_CHAIN || !g.c[ctx].open || g.c[ctx].redir || g.c[tail].open) { ST(split_fail, 1); return VK_NULL_HANDLE; }
    mtf_ctx *c = &g.c[ctx];
    pthread_mutex_lock(&g.mu);
    mtf_buf *b = &c->b[c->slot];
    int ok = b->state == B_REC;
    for (uint32_t k = 0; k < n && ok; k++) { const uint32_t i = ins[k]; ok = i < g.cfg.nctx && i != ctx && i != tail && !g.c[i].open && g.c[i].slot == c->slot && g.c[i].b[c->slot].state == B_ENDED; }
    pthread_mutex_unlock(&g.mu);
    if (!ok || vkn_mt_vk_end(ctx) != 0) { ST(split_fail, 1); return VK_NULL_HANDLE; }   // part A ends here
    const VkCommandBuffer cb = vkn_mtf_begin(tail, c->slot);
    pthread_mutex_lock(&g.mu);
    for (uint32_t k = 0; k < n; k++) { g.c[ins[k]].b[c->slot].state = B_CHAINED; b->chain[k] = (uint8_t)ins[k]; }
    b->chain[n] = (uint8_t)tail; b->nchain = n + 1;
    __atomic_store_n(&c->redir, tail + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g.mu);
    if (!cb) ST(split_fail, 1); else ST(splits, 1);
    return cb;
}
int vkn_mtf_end(uint32_t ctx) {
    if (!g.on || ctx >= g.cfg.nctx || !g.c[ctx].open) { ST(end_fail, 1); return -1; }
    mtf_ctx *c = &g.c[ctx];
    if (c->redir) {   // [П3] the tail ends; the parent's buffer (part A) was ended at the split
        const uint32_t t = c->redir - 1;
        const int r = vkn_mtf_end(t);
        vkn_mt_end(ctx);
        pthread_mutex_lock(&g.mu);
        if (!r) g.c[t].b[g.c[t].slot].state = B_CHAINED;
        c->open = 0; c->b[c->slot].state = B_ENDED; __atomic_store_n(&c->redir, 0, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&g.mu);
        if (!r) ST(ends, 1);
        return r;
    }
    vkn_mt_end(ctx);
    const int bad = vkn_mt_vk_end(ctx) != 0;
    pthread_mutex_lock(&g.mu);
    c->open = 0; c->b[c->slot].state = bad ? B_IDLE : B_ENDED;
    pthread_mutex_unlock(&g.mu);
    if (bad) { ST(end_fail, 1); return -1; }
    ST(ends, 1);
    return 0;
}
void vkn_mtf_gate(uint32_t ctx, const volatile uint32_t *word, int mode, uint32_t value) {
    if (!g.on || ctx >= g.cfg.nctx || !g.c[ctx].open || !word) return;
    ctx = live_ctx(ctx);   // [П3]
    pthread_mutex_lock(&g.mu);
    mtf_buf *b = &g.c[ctx].b[g.c[ctx].slot];
    b->gated = 1; b->gw = word; b->gmode = mode; b->gval = value;   // (one gate a recording: the engine records one wait a frame; the last one counts)
    pthread_mutex_unlock(&g.mu);
    ST(gates, 1);
}

// ---- the queue ----
uint64_t vkn_mtf_queue(uint32_t ctx) {
    if (!g.on || ctx >= g.cfg.nctx) return 0;
    if (g.cfg.submit == VKN_MTF_SUBMIT_EACH) ap_order();   // [apres 3.12] (a submit follows)
    pthread_mutex_lock(&g.mu);
    mtf_ctx *c = &g.c[ctx]; uint32_t slot = c->slot; mtf_buf *b = &c->b[slot];
    if (b->state != B_ENDED) { pthread_mutex_unlock(&g.mu); ST(queue_none, 1); return 0; }
    if (g.nlist + 1 + b->nchain > LIST) { g.flush_upto = g.qserial; g.cause = VKN_MTF_C_QUEUE; pump_locked(1, 1, 0); }   // (never in a sane frame: 13 a frame)
    uint64_t s = ++g.qserial;
    b->serial = s; b->state = B_LISTED;
    g.list[g.nlist++] = (mtf_item){ctx, slot, s, 0};
    for (uint32_t k = 0; k < b->nchain && g.nlist < LIST; k++) {   // [П3] the chunks and the tail, in order, right after it
        mtf_buf *x = &g.c[b->chain[k]].b[slot];
        if (x->state != B_CHAINED) { ST(chain_lost, 1); continue; }
        s = ++g.qserial; x->serial = s; x->state = B_LISTED;
        g.list[g.nlist++] = (mtf_item){b->chain[k], slot, s, 0};
        ST(chained, 1);
    }
    if (g.nlist > g.st.max_list) g.st.max_list = g.nlist;
    ST(queued, 1);
    vkn_mt_submit(ctx);   // the array-order check of vkn_mt
    if (g.cfg.submit == VKN_MTF_SUBMIT_EACH) { g.flush_upto = s; g.cause = VKN_MTF_C_QUEUE; pump_locked(0, 1, 0); }
    pthread_mutex_unlock(&g.mu);
    return s;
}
uint64_t vkn_mtf_queued(void) { return atomic_load_explicit(&g.qserial, memory_order_acquire); }   // [5.15ж 1.12] no lock: the newest serial only grows
int vkn_mtf_flush(void) {
    if (!g.on) return -1;
    ap_order();   // [apres 3.12] the previous present's vkQueuePresentKHR before the next frame's head
    pthread_mutex_lock(&g.mu);
    ST(flushes, 1);
    // an earlier frame's gated tail goes first (in order): forced when it blocked too long
    g.flush_upto = g.qserial;
    g.cause = VKN_MTF_C_FLUSH; pump_locked(0, 1, 0);
    gg_check_locked(1, 0);   // [pres 27.11] an earlier frame's GPU-waited gate closed too long: forced
    pthread_mutex_unlock(&g.mu);
    return 0;
}
void vkn_mtf_poke(void) {
    if (!g.on) return;
    pthread_mutex_lock(&g.mu);
    gg_check_locked(0, 1);   // [pres 27.11] the signal: the GPU-waited gates whose word holds the value go (vkSetEvent, no submit)
    if (g.nlist && g.list[0].serial <= g.flush_upto && ap_busy()) { pthread_mutex_unlock(&g.mu); ap_order(); pthread_mutex_lock(&g.mu); }   // [apres 3.12]
    if (g.nlist && g.list[0].serial <= g.flush_upto) { g.cause = VKN_MTF_C_POKE; pump_locked(0, 0, 1); }
    pthread_mutex_unlock(&g.mu);
}
// [5.5f.2 2.12] see vkn_mtf.h: the presenter's GPU waits (vkn_qwait.h) call it between their slices, holding no lock
void vkn_mtf_gate_tick(void) {
    if (!g.on) return;
    pthread_mutex_lock(&g.mu);
    if (g.vk) { gg_check_locked(1, 0); ST(gate_ticks, 1); }
    pthread_mutex_unlock(&g.mu);
}
// [Р27 3.12] see vkn_mtf.h. Why: a GPU-waited gate (cfg.gpu_gate) submitted at the QueueFlush waits on the GPU for the host event its CPU job
// sets with EventSignal; a pause between the flush and that signal froze the job on the clock, nothing polled the gate (the poll / force
// paths are the frame's own flush, waits and present), and the GPU sat in vkCmdWaitEvents until the kernel driver's hang timeout (KGSL 2 s:
// "HWUI Davey 2040 ms") reset it: VK_ERROR_DEVICE_LOST (3.12, three times, `work/crash1203`). The waits below poll in short sleeps (as the
// gate loops above): no condition the signal / the GPU would have to wake.
enum { SUSP_SLEEP_NS = 500000, SUSP_PRES_CAP_NS = 1000000000ull, SUSP_DRAIN_CAP_NS = 2000000000ull, SUSP_FENCE_SLICE_NS = 2000000 };
static void susp_nap_locked(void) { pthread_mutex_unlock(&g.mu); struct timespec d = {0, SUSP_SLEEP_NS}; nanosleep(&d, NULL); pthread_mutex_lock(&g.mu); }
int vkn_mtf_suspend(int on, uint32_t gate_wait_ms, vkn_mtf_susp_report *rep) {
    vkn_mtf_susp_report r; memset(&r, 0, sizeof r); r.idle = 1;
    if (!g.on) { if (rep) *rep = r; return -1; }
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&g.mu);
    if (!on) {   // the release: presents go on, gates go to the GPU again, what waited behind a gate meanwhile is submitted
        const int was = g.held; g.held = 0; pthread_cond_broadcast(&g.hcv);
        if (was && g.nlist && g.list[0].serial <= g.flush_upto) {
            const uint32_t n0 = g.nlist; g.cause = VKN_MTF_C_FLUSH; pump_locked(0, 1, 0);
            r.released = n0 - g.nlist; ST(susp_released, r.released);
        }
        pthread_mutex_unlock(&g.mu);
        r.total_ms = (vkn_now_ns() - t0) / 1e6; if (rep) *rep = r;
        return 0;
    }
    g.held = 1; ST(susp, 1);
    // 1. presents past their start finish (a present arriving from now on waits at its start); bounded: the presenter may wait for a window
    r.pres_waited = g.pres_in;
    while (g.pres_in && vkn_now_ns() - t0 < SUSP_PRES_CAP_NS) susp_nap_locked();
    // 2. GPU-waited gates still closed: their CPU job still runs (the caller freezes the clock after this call) - wait for its signal (vkn_mtf_poke
    // or the word seen by this poll), then set them by the host; from here on nothing new goes to the GPU as a GPU wait (pump_locked: g.held)
    const uint64_t tg = vkn_now_ns(), opened0 = g.st.gg_open_poke + g.st.gg_open_poll, forced0 = g.st.gg_forced;
    r.gates_closed = g.gpend;
    while (g.gpend && g.vk) {
        gg_check_locked(0, 0);
        if (!g.gpend) break;
        if (vkn_now_ns() - tg >= (uint64_t)gate_wait_ms * 1000000ull) { gg_check_locked(3, 0); break; }
        susp_nap_locked();
    }
    r.gates_signal = (uint32_t)(g.st.gg_open_poke + g.st.gg_open_poll - opened0); r.gates_forced = (uint32_t)(g.st.gg_forced - forced0);
    r.gate_ms = (vkn_now_ns() - tg) / 1e6;
    // 3. every submit in flight finishes (as wait_impl: a waiter keeps the slot, the fence in slices; a device loss ends it)
    const uint64_t td = vkn_now_ns();
    if (g.vk) {
        for (int i = 0; i < g.nsubs; i++) if (g.sub[i].busy && !g.sub[i].freeme) r.subs_drained++;
        ST(susp_drained, r.subs_drained);
        for (;;) {
            reap_locked();
            if (g.dev_lost) break;
            mtf_sub *w = oldest_locked(0);
            if (!w) break;
            if (vkn_now_ns() - td >= SUSP_DRAIN_CAP_NS) break;
            if (g.gpend) gg_check_locked(3, 0);   // (a gate submitted meanwhile by a present past its start: never waited for here)
            w->waiters++; const VkFence f = w->fence;
            pthread_mutex_unlock(&g.mu);
            const VkResult vr = vkWaitForFences(g.dev, 1, &f, VK_TRUE, SUSP_FENCE_SLICE_NS);
            pthread_mutex_lock(&g.mu);
            w->waiters--;
            if (vr == VK_SUCCESS) { if (w->busy && !w->freeme) { sub_confirm_nr(w); done_recalc_locked(); } else if (w->freeme && !w->waiters) sub_free(w); continue; }
            if (w->freeme && !w->waiters) sub_free(w);
            if (vr == VK_ERROR_DEVICE_LOST) dev_lost_locked("vkWaitForFences (suspend)");
            else if (vr != VK_TIMEOUT) susp_nap_locked();
        }
        r.idle = g.dev_lost || !oldest_locked(0);
        if (!r.idle) { ST(susp_not_idle, 1); if (g.red_fence++ < 16) vkn_logf(RED "mtf: suspend: the GPU did not finish our submits within %.1f s: suspended with work in flight", SUSP_DRAIN_CAP_NS / 1e9); }
    }
    r.drain_ms = (vkn_now_ns() - td) / 1e6;
    pthread_mutex_unlock(&g.mu);
    r.total_ms = (vkn_now_ns() - t0) / 1e6;
    if (rep) *rep = r;
    return 0;
}
int vkn_mtf_suspended(void) { pthread_mutex_lock(&g.mu); const int h = g.held; pthread_mutex_unlock(&g.mu); return h; }
int vkn_mtf_done(uint64_t serial) {
    if (serial <= done_get()) return 1;
    if (!g.on || !g.vk) return 0;
    pthread_mutex_lock(&g.mu); reap_locked(); pthread_mutex_unlock(&g.mu);
    return serial <= done_get();
}
uint64_t vkn_mtf_completed(void) {   // [5.5f.8 2.12] see vkn_mtf.h
    if (g.on && g.vk) { pthread_mutex_lock(&g.mu); reap_locked(); pthread_mutex_unlock(&g.mu); }
    return done_get();
}
// [2.13] mark != 0: also done once the fence mark mark - 1 is set (vkn_mtf_mark_done): the gate sleeps check it, the fence wait goes in slices
static int wait_impl(uint64_t serial, uint64_t timeout_ns, uint64_t mark);
int vkn_mtf_wait(uint64_t serial, uint64_t timeout_ns) { return wait_impl(serial, timeout_ns, 0); }
int vkn_mtf_wait_mark(uint64_t serial, uint64_t timeout_ns, uint64_t token) { return wait_impl(serial, timeout_ns, token + 1); }
enum { MARK_SLICE_NS = 250000 };
// [fps 29.11] this thread's time in wait_impl (fence / ring / SyncWait waits for the GPU), ns since start: the frame's CPU time leaves out the
// waits of the threads that record it (hle_etr_vkn_frame.c). A thread-local add next to the stats' own clock reads: no extra reads.
static __thread uint64_t t_wait_ns;
uint64_t vkn_mtf_thread_wait_ns(void) { return t_wait_ns; }
static void wait_took(uint64_t t0) { const uint64_t d = vkn_now_ns() - t0; ST(wait_ns, d); t_wait_ns += d; }
static int wait_impl(uint64_t serial, uint64_t timeout_ns, uint64_t mark) {
    if (serial <= done_get()) return 1;
    if (!g.on || !g.vk) return 0;
    if (mark && vkn_mtf_mark_done(mark - 1)) return 1;
    const uint64_t t0 = vkn_now_ns();
    ST(waits, 1);
    pthread_mutex_lock(&g.mu);
    if (serial > atomic_load_explicit(&g.qserial, memory_order_relaxed)) { pthread_mutex_unlock(&g.mu); wait_took(t0); return 0; }   // (never queued)
    if (timeout_ns && g.nlist && g.list[0].serial <= serial && ap_busy()) { pthread_mutex_unlock(&g.mu); ap_order(); pthread_mutex_lock(&g.mu); }   // [apres 3.12] (a submit follows)
    if (g.nlist && g.list[0].serial <= serial) {   // [5.5f.1] (listed items: the only serials not yet submitted)
        if (!timeout_ns) { pthread_mutex_unlock(&g.mu); return 0; }
        // queued but not submitted (the engine fenced and waits before its QueueFlush), or behind a closed gate: submit now
        if (serial > g.flush_upto) { g.flush_upto = g.qserial; ST(early_flushes, 1); }   // (all queued: what the QueueFlush would submit)
        g.cause = VKN_MTF_C_WAIT; pump_locked(0, 1, 0);
        while (g.nlist && g.list[0].serial <= serial) {   // a closed gate: wait for its poke up to gate_ms, then force it
            pthread_mutex_unlock(&g.mu);
            struct timespec d = {0, 200000}; nanosleep(&d, NULL);
            pthread_mutex_lock(&g.mu);
            g.cause = VKN_MTF_C_WAIT; pump_locked(0, 1, 0);
            if (mark && vkn_mtf_mark_done(mark - 1)) { pthread_mutex_unlock(&g.mu); wait_took(t0); ST(waits_by_mark, 1); return 1; }   // [2.13]
            if (timeout_ns != UINT64_MAX && vkn_now_ns() - t0 >= timeout_ns) break;
        }
        if (g.nlist && g.list[0].serial <= serial) { pthread_mutex_unlock(&g.mu); wait_took(t0); return serial <= done_get(); }
    }
    // [5.5f.1] done moves only through confirmed fences, oldest first: wait for the oldest submit in flight until done passes serial. A timeout
    // never counts as done: a finite wait returns 0, a wait without a limit is reported once after the cap (hung_note_locked) and goes on until
    // the fence signals or the device is lost (the driver's fault recovery: VK_ERROR_DEVICE_LOST, the latch).
    int ok = 0;
    for (;;) {
        reap_locked();
        if (serial <= done_get()) { ok = 1; break; }
        mtf_sub *w = oldest_locked(0);
        if (!w) { ok = serial <= done_get(); break; }   // (cannot happen: what holds done below serial is in flight)
        const uint64_t spent = vkn_now_ns() - t0;
        if (timeout_ns != UINT64_MAX && spent >= timeout_ns) { ST(wait_timeouts, 1); break; }
        uint64_t left = timeout_ns == UINT64_MAX ? g.fence_cap_ns : timeout_ns - spent;
        if (left > g.fence_cap_ns) left = g.fence_cap_ns;
        // [2.13] a marked wait goes in slices (the mark is checked between them); [pres 27.11] so does a wait while a GPU-waited gate is closed
        // (the reap above opens / forces it between the slices)
        const int sliced = mark || g.gpend;
        const uint64_t sl = mark ? MARK_SLICE_NS : GATE_SLICE_NS;
        const uint64_t slice = sliced && left > sl ? sl : left;
        w->waiters++; const VkFence f = w->fence;
        pthread_mutex_unlock(&g.mu);
        const VkResult r = vkWaitForFences(g.dev, 1, &f, VK_TRUE, slice);
        pthread_mutex_lock(&g.mu);
        w->waiters--;   // (w stays this submission while it has a waiter: confirmed slots are freed by their last waiter)
        if (r == VK_SUCCESS) { if (w->busy && !w->freeme) { sub_confirm_nr(w); done_recalc_locked(); } else if (w->freeme && !w->waiters) sub_free(w); continue; }
        if (w->freeme && !w->waiters) sub_free(w);   // (confirmed by another thread meanwhile)
        if (r == VK_ERROR_DEVICE_LOST) { dev_lost_locked("vkWaitForFences"); continue; }
        if (r == VK_TIMEOUT) {
            if (mark && vkn_mtf_mark_done(mark - 1)) { ok = 1; ST(waits_by_mark, 1); break; }
            if (timeout_ns == UINT64_MAX && vkn_now_ns() - t0 >= g.fence_cap_ns) hung_note_locked(w, r, "vkWaitForFences", t0);
            continue;
        }
        hung_note_locked(w, r, "vkWaitForFences", t0);   // another error (out of memory): reported once, again after a pause
        pthread_mutex_unlock(&g.mu); struct timespec d = {0, 1000000}; nanosleep(&d, NULL); pthread_mutex_lock(&g.mu);
    }
    pthread_mutex_unlock(&g.mu);
    wait_took(t0);
    return ok;
}

// ---- [2.13] fence marks ----
int vkn_mtf_mark(uint32_t ctx, uint64_t *token) {
    if (!g.on || !g.vk || !g.ev_create || ctx >= g.cfg.nctx || !g.c[ctx].open || !token) return -1;
    ctx = live_ctx(ctx);   // [П3]
    if (!g.c[ctx].open) return -1;
    mtf_ctx *c = &g.c[ctx]; const uint32_t slot = c->slot; mtf_buf *b = &c->b[slot];
    pthread_mutex_lock(&g.mu);
    int rc = -1;
    if (b->nmark >= VKN_MTF_MARKS) ST(marks_full, 1);
    else {
        const uint32_t k = b->nmark;
        if (!b->ev[k]) { const VkEventCreateInfo ei = {.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO}; if (g.ev_create(g.dev, &ei, NULL, &b->ev[k]) != VK_SUCCESS) b->ev[k] = VK_NULL_HANDLE; }
        if (b->ev[k]) {
            g.ev_cmd_set(vkn_mt_vk_cb_slot(ctx, slot), b->ev[k], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
            b->nmark = k + 1; ST(marks, 1);
            *token = (uint64_t)__atomic_load_n(&b->gen, __ATOMIC_ACQUIRE) << 16 | (uint64_t)ctx << 8 | (uint64_t)slot << 4 | k;
            rc = 0;
        }
    }
    pthread_mutex_unlock(&g.mu);
    return rc;
}
int vkn_mtf_mark_done(uint64_t t) {
    const uint32_t ctx = (uint32_t)(t >> 8) & 0xff, slot = (uint32_t)(t >> 4) & 0xf, k = (uint32_t)t & 0xf, gen = (uint32_t)(t >> 16);
    if (!g.on || !g.vk || ctx >= g.cfg.nctx || slot >= VKN_MT_RING || k >= VKN_MTF_MARKS) return 0;
    mtf_buf *b = &g.c[ctx].b[slot];
    if (__atomic_load_n(&b->gen, __ATOMIC_ACQUIRE) != gen) { ST(marks_done, 1); return 1; }   // begun again since: that use finished
    const VkEvent ev = b->ev[k];
    if (ev && g.ev_status && g.ev_status(g.dev, ev) == VK_EVENT_SET) { ST(marks_done, 1); return 1; }
    return 0;
}

// ---- present ----
static void bar_whole(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, uint32_t levels, uint32_t layers, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
                      VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                    .subresourceRange = {aspect, 0, levels, 0, layers}};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}
typedef struct { VkImage img; VkImageLayout rest; uint32_t levels, layers; } pres_back;
static void pro_back(VkCommandBuffer cb, void *arg) {
    const pres_back *p = arg;
    bar_whole(cb, p->img, VK_IMAGE_ASPECT_COLOR_BIT, p->levels, p->layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->rest, VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
}
static uint64_t present_impl(VkImage img, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageLayout rest, const int32_t crop[4], int interval, int mode, int *posted);
// [Р27 3.12] the frame boundary of a suspend: a present waits here while suspended (the HLE's gfx_enter of nvnQueuePresentTexture); one past
// this point is counted until it returns (the suspend waits for it). [apres 3.12] an asynchronous one until its phase B ends on the present thread.
uint64_t vkn_mtf_present(VkImage img, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageLayout rest, const int32_t crop[4], int interval) {
    if (!g.on || !img) return 0;
    ap_room();   // [apres 3.12] the previous present's phase B first (depth 1: this present's acquire never overtakes it)
    pthread_mutex_lock(&g.mu);
    if (g.held) { ST(susp_pres_waits, 1); while (g.held) pthread_cond_wait(&g.hcv, &g.mu); }
    g.pres_in++;
    const int mode = ap_mode_locked();   // [apres 3.12]
    pthread_mutex_unlock(&g.mu);
    int posted = 0;
    const uint64_t t0 = vkn_now_ns();
    const uint64_t s = present_impl(img, fmt, w, h, levels, layers, rest, crop, interval, mode, &posted);
    const uint64_t d = vkn_now_ns() - t0;
    pthread_mutex_lock(&g.mu); if (!posted) g.pres_in--; g.st.apr_pres[mode]++; g.st.apr_call_ns[mode] += d; pthread_mutex_unlock(&g.mu);
    atomic_store_explicit(&ap.mode, mode, memory_order_relaxed);
    return s;
}
static uint64_t present_impl(VkImage img, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkImageLayout rest, const int32_t crop[4], int interval, int mode, int *posted) {
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&g.mu);
    if (vk_init_locked()) { pthread_mutex_unlock(&g.mu); ST(present_fail, 1); return 0; }
    // everything queued before the present is submitted first (a gated tail: waited for up to gate_ms, then forced)
    // [pres 27.11] with GPU-waited gates (cfg.gpu_gate) the pump submits a closed gate too: nothing to wait for here, the presenter's
    // submit queues behind the tail (its first barrier: ALL_COMMANDS of everything submitted before)
    g.flush_upto = g.qserial;
    gg_check_locked(1, 0);
    g.cause = VKN_MTF_C_PRESENT; pump_locked(0, 1, 0);
    if (g.nlist && g.list[0].serial <= g.flush_upto) ST(presents_waited, 1);
    while (g.nlist && g.list[0].serial <= g.flush_upto) {
        pthread_mutex_unlock(&g.mu);
        struct timespec d = {0, 200000}; nanosleep(&d, NULL);
        pthread_mutex_lock(&g.mu);
        g.cause = VKN_MTF_C_PRESENT; pump_locked(vkn_now_ns() - t0 > 4ull * g.cfg.gate_ms * 1000000ull, 1, 0);
    }
    const vkn_mtf_tl_fn tl = g.tl;   // [ovl 27.11]
    g.st.present_gate_ns += vkn_now_ns() - t0;
    if (atomic_load_explicit(&g.lost, memory_order_acquire)) {   // [С4/1 fast28] no present on a lost device: a frame's sleep instead (the game runs on, nothing shown)
        ST(lost_presents_dropped, 1); pthread_mutex_unlock(&g.mu);
        struct timespec d = {0, 16000000}; nanosleep(&d, NULL);
        return 0;
    }
    if (g.cfg.present_rest && dm_vk_present_image_rest) {   // [2.13] the presenter's own command buffer moves the image (no submit of ours, no prologue entry)
        uint64_t s = g.flush_upto > g.qserial ? g.qserial : g.flush_upto;   // (every item up to it is submitted: the acquire sync of this image)
        if (g.pro_open) { s = ++g.qserial; if (s > g.flush_upto) g.flush_upto = s; g.cause = VKN_MTF_C_PRESENT_OWN; submit_locked(NULL, 0, s); }   // (images entering rest since the last submit)
        pthread_mutex_unlock(&g.mu);
        const uint64_t tp = vkn_now_ns(); if (tl) tl(VKN_MTF_TL_PRESENT_CALL, s, 0, tp);
        int r, pend = 0;
        if (mode) {   // [apres 3.12] phase A here; phase B (vkQueuePresentKHR ...) on the present thread, or here when there is no thread
            r = dm_vk_present_submit_rest(img, fmt, w, h, rest, crop, interval, &pend);
            if (!r && pend) { if (ap_post()) *posted = 1; else r = dm_vk_present_finish(); }
        } else r = dm_vk_present_image_rest(img, fmt, w, h, rest, crop, interval);
        const uint64_t tq = vkn_now_ns(); if (tl) tl(VKN_MTF_TL_PRESENT_DONE, s, (uint64_t)(int64_t)r, tq); ST(present_call_ns, tq - tp);
        if (r) { ST(present_fail, 1); if (g.red_fail++ < 16) vkn_logf(RED "mtf: the presenter refused the frame (%s, %d)", vkn_mtf_result_name(r), r);
                 pthread_mutex_lock(&g.mu); fail_note((VkResult)r, 1); pthread_mutex_unlock(&g.mu); }
        else { ST(presents, 1); ST(presents_rest, 1); }
        pthread_mutex_lock(&g.mu);
        g.present_serial[g.npresents % 4] = s; g.npresents++;
        const uint64_t two_back = g.npresents >= 3 ? g.present_serial[(g.npresents - 3) % 4] : 0;
        pthread_mutex_unlock(&g.mu);
        if (two_back && vkn_mtf_done(two_back)) vkn_frame_end();
        (void)levels; (void)layers;
        return s;
    }
    // the transition into TRANSFER_SRC: a buffer of the present ring (free once its last submit finished)
    const uint32_t k = g.pres_cur++ % PRES_RING;
    if (g.pres_serial[k] > done_get()) {
        const uint64_t s = g.pres_serial[k]; pthread_mutex_unlock(&g.mu); vkn_mtf_wait(s, UINT64_MAX); pthread_mutex_lock(&g.mu);
    }
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    uint64_t s = 0;
    if (vkResetCommandBuffer(g.pres[k], 0) == VK_SUCCESS && vkBeginCommandBuffer(g.pres[k], &bi) == VK_SUCCESS) {
        bar_whole(g.pres[k], img, VK_IMAGE_ASPECT_COLOR_BIT, levels, layers, rest, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                  VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (vkEndCommandBuffer(g.pres[k]) == VK_SUCCESS) {
            s = ++g.qserial;
            if (s > g.flush_upto) g.flush_upto = s;
            g.cause = VKN_MTF_C_PRESENT_OWN;
            if (submit_locked(&g.pres[k], 1, s)) s = 0;
            else g.pres_serial[k] = s;
        }
    }
    pthread_mutex_unlock(&g.mu);
    if (!s) { ST(present_fail, 1); return 0; }
    int r = -1;
    if (dm_vk_present_image) r = dm_vk_present_image(img, fmt, w, h, crop, interval);   // synchronous; keeps TRANSFER_SRC; takes the queue lock itself
    pres_back pb = {img, rest, levels, layers};
    vkn_mtf_prologue(pro_back, &pb);
    if (r) { ST(present_fail, 1); if (g.red_fail++ < 16) vkn_logf(RED "mtf: the presenter refused the frame (%s, %d)", vkn_mtf_result_name(r), r);
             pthread_mutex_lock(&g.mu); fail_note((VkResult)r, 1); pthread_mutex_unlock(&g.mu); }
    else ST(presents, 1);
    // the frame end of the core (vkn_frame_end: deferred destruction) once the present two before finished
    pthread_mutex_lock(&g.mu);
    g.present_serial[g.npresents % 4] = s; g.npresents++;
    const uint64_t two_back = g.npresents >= 3 ? g.present_serial[(g.npresents - 3) % 4] : 0;
    pthread_mutex_unlock(&g.mu);
    if (two_back && vkn_mtf_done(two_back)) vkn_frame_end();
    return s;
}

void vkn_mtf_stats_get(vkn_mtf_stats *s) { pthread_mutex_lock(&g.mu); memcpy(s, &g.st, sizeof *s); pthread_mutex_unlock(&g.mu); }
uint32_t vkn_mtf_last_submit(VkCommandBuffer *cbs, uint32_t cap) {
    pthread_mutex_lock(&g.mu); const uint32_t n = g.nlast < cap ? g.nlast : cap; if (cbs) memcpy(cbs, g.last, sizeof *cbs * n); pthread_mutex_unlock(&g.mu); return g.nlast;
}
void vkn_mtf_fini(void) {
    if (!g.on) return;
    ap_stop();   // [apres 3.12] the present thread: what is posted runs, then it ends
    pthread_mutex_lock(&g.mu);
    g.held = 0; pthread_cond_broadcast(&g.hcv);   // [Р27]
    g.flush_upto = g.qserial; g.cause = VKN_MTF_C_FINI; pump_locked(1, 1, 0);
    if (g.pro_open) { submit_locked(NULL, 0, ++g.qserial); }
    gg_check_locked(2, 0);   // [pres 27.11] (nothing may stay waiting on the GPU)
    if (g.vk) for (int i = 0; i < SUBS; i++) if (g.sub[i].busy && !g.sub[i].freeme && !g.dev_lost) vkWaitForFences(g.dev, 1, &g.sub[i].fence, VK_TRUE, FENCE_CAP_NS);   // (before the events go)
    for (uint32_t c = 0; c < VKN_MT_CTX_MAX; c++) for (int sl = 0; sl < VKN_MT_RING; sl++) {
        for (int k = 0; k < VKN_MTF_MARKS; k++)   // [2.13]
            if (g.c[c].b[sl].ev[k]) { if (g.vk && g.ev_destroy) g.ev_destroy(g.dev, g.c[c].b[sl].ev[k], NULL); g.c[c].b[sl].ev[k] = VK_NULL_HANDLE; }
        if (g.c[c].b[sl].gev) { if (g.vk && g.ev_destroy) g.ev_destroy(g.dev, g.c[c].b[sl].gev, NULL); g.c[c].b[sl].gev = VK_NULL_HANDLE; }   // [pres 27.11] (its buffer goes with the pool)
    }
    if (g.vk) {
        for (int i = 0; i < SUBS; i++) if (g.sub[i].busy && !g.sub[i].freeme && !g.dev_lost) vkWaitForFences(g.dev, 1, &g.sub[i].fence, VK_TRUE, FENCE_CAP_NS);
        for (int i = 0; i < SUBS; i++) vkDestroyFence(g.dev, g.sub[i].fence, NULL);
        if (g.sq) vkDestroyQueryPool(g.dev, g.sq, NULL);   // [ovl 27.11] (its buffers go with the pool)
        vkDestroyCommandPool(g.dev, g.pool, NULL);
    }
    pthread_mutex_unlock(&g.mu);
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;   // [Р27]
    memset(&g, 0, sizeof g); g.mu = mu; g.hcv = cv;
}
#endif
