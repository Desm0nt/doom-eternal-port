// [ETERNAL route B 5.5f.2 2.12] vkn_qwait.h: the presenter's waits for the GPU without the queue lock (header only: android/vulkan_present.cpp
// and tests/vkn_mtf_test.c). The queue lock (render_mutex) is also what vkn_mtf's submitting thread takes while it holds the frame list's
// mutex, and the host event that opens a GPU-waited gate (END_FRAME's tail, DM_VK_NATIVE_PRESENT_NOWAIT=1) is set under that mutex. A
// presenter that held the queue lock across vkQueueWaitIdle / its present fence closed the cycle presenter (queue lock) -> GPU (gate) ->
// vkn_mtf's mutex -> submitter (waits for the queue lock): for ever after a minimise / Surface change during loading, up to 10 s in the
// overlap present (review 03, R13). Here the queue lock is held only for the queue call itself - an empty vkQueueSubmit with a fence, which
// signals once everything submitted before has finished (what vkQueueWaitIdle waits for: work that takes a fence; presents take none) - the
// wait goes in slices without it, and between the slices tick() (vkn_mtf_gate_tick) opens / forces late gates as any other GPU poll does.
// No game addresses, no NVN.
#pragma once
#include <stdint.h>
#include <time.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vkn_qw_lock { void (*lock)(void *ctx); void (*unlock)(void *ctx); void *ctx; } vkn_qw_lock;   // the queue lock the caller holds
typedef void (*vkn_qw_tick_fn)(void);
enum { VKN_QW_SLICE_NS = 2000000 };

static inline uint64_t vkn_qw_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

// Waits for fence f up to timeout_ns (UINT64_MAX: no limit) with lk released (held again on return; lk NULL: none held), tick() between the
// slices. VK_SUCCESS, VK_TIMEOUT or the error of vkWaitForFences.
static inline VkResult vkn_qw_fence(VkDevice dev, VkFence f, uint64_t timeout_ns, const vkn_qw_lock *lk, vkn_qw_tick_fn tick) {
    if (lk) lk->unlock(lk->ctx);
    const uint64_t t0 = vkn_qw_now_ns();
    VkResult r;
    for (;;) {
        const uint64_t spent = vkn_qw_now_ns() - t0;
        uint64_t sl = VKN_QW_SLICE_NS;
        if (timeout_ns != UINT64_MAX) { if (spent >= timeout_ns) { r = VK_TIMEOUT; break; } if (timeout_ns - spent < sl) sl = timeout_ns - spent; }
        r = vkWaitForFences(dev, 1, &f, VK_TRUE, sl);
        if (r != VK_TIMEOUT) break;
        if (tick) tick();
    }
    if (lk) lk->lock(lk->ctx);
    return r;
}

// vkQueueWaitIdle's wait for everything submitted to q before, the queue lock lk held only for the submit: *fence is made at the first use
// (unsignalled) and reset before the next. Without a fence (creation failed): vkQueueWaitIdle under the lock, as before.
static inline VkResult vkn_qw_idle(VkDevice dev, VkQueue q, VkFence *fence, const vkn_qw_lock *lk, vkn_qw_tick_fn tick) {
    VkResult r = VK_SUCCESS;
    if (!*fence) { const VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0}; if (vkCreateFence(dev, &fi, NULL, fence) != VK_SUCCESS) *fence = VK_NULL_HANDLE; }
    else r = vkResetFences(dev, 1, fence);
    if (!*fence || r != VK_SUCCESS) return vkQueueWaitIdle(q);
    if ((r = vkQueueSubmit(q, 0, NULL, *fence)) != VK_SUCCESS) return r;
    return vkn_qw_fence(dev, *fence, UINT64_MAX, lk, tick);
}

#ifdef __cplusplus
}
#endif
