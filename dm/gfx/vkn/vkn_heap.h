// [ETERNAL route B] Resources of our own driver (docs/NATIVE_PLAN_2026-11-25.md 3.6 / 3.7, package 1.5): images and their views,
// samplers, the bindless heap (one descriptor set of sampled images, one of samplers), shader modules. Shared core: no game addresses,
// no NVN, no translator; dm/host/hle_etr_vkn_tex.c / _create.c are the game side and pass plain Vulkan descriptions.
//
// Memory. At DM_VK_NATIVE=2 every image here is EXTRA memory (the old path keeps its own copy of each texture), so image memory is
// capped: an image is created at once (a VkImage costs no memory), its memory is bound only while the bound total stays under the cap
// (cfg.mem_cap; 0 = never bind). An unbound image is "lazy": it has no views and its heap entries point at the placeholder; what it
// would cost (vkGetImageMemoryRequirements) is counted, so the census tells what route B's textures need in total. Memory comes in
// chunks of cfg.chunk_mb (one VkDeviceMemory each, first-fit inside; drivers allow ~4096 allocations, Eternal has tens of thousands of
// textures); an image bigger than a chunk gets its own allocation. Only optimal-tiling images live in the chunks (no granularity issue).
// Destruction is deferred: a released image / view goes after VKN_HEAP_GRACE_MS (mode 2 records no frames; stage 2 moves this onto
// vkn_retire, the frame-based delay).
// Heap. One set per engine pool (texture pools hold sampled images, sampler pools samplers), every entry valid from the start (the
// placeholder 1x1 image / the default sampler): no partially-bound feature needed. Update-after-bind flags only when the device enabled
// descriptor indexing (cfg.uab). Capacity = min(wanted, device limit, max); creation failing halves it (down to 1024).
// Thread safe: one lock for images + memory, one per heap, one for the sampler cache.
#ifndef DM_VKN_HEAP_H
#define DM_VKN_HEAP_H
#include "vkn.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct vkn_heap_cfg {
    uint64_t mem_cap;        // bytes of image memory route B may bind (0 = none: every image lazy)
    uint32_t chunk_mb;       // chunk size (0 = 32)
    int uab;                 // descriptor indexing enabled on the device: update-after-bind sets
    uint32_t max_samplers;   // VkSamplers route B may hold (0 = min(maxSamplerAllocationCount / 2, 2000))
    int placeholder_clear;   // 1 = clear the placeholder and move it to SHADER_READ_ONLY_OPTIMAL with a one-shot submit (needs the queue)
} vkn_heap_cfg;
// After vkn_device() exists, once. 0 = ok (one log line).
int vkn_heap_init(const vkn_heap_cfg *cfg);
void vkn_heap_shutdown(void);   // host tests: everything now
enum { VKN_HEAP_GRACE_MS = 2000 };
void vkn_heap_set_grace_ms(uint32_t ms);   // host tests

// ---- format helpers ----
// The device can make an optimal-tiling image of this format / type / usage / flags (vkGetPhysicalDeviceImageFormatProperties).
int vkn_fmt_image_ok(VkFormat f, VkImageType type, VkImageUsageFlags usage, VkImageCreateFlags flags);
VkFormatFeatureFlags vkn_fmt_features(VkFormat f);   // optimalTilingFeatures (cached)
int vkn_fmt_is_depth(VkFormat f);                    // 1 depth, 2 stencil only, 3 depth + stencil, 0 colour
int vkn_fmt_is_compressed(VkFormat f);

// ---- images ----
typedef struct vkn_img_desc {
    VkImageType type; VkFormat format; uint32_t w, h, d, layers, levels;
    VkSampleCountFlagBits samples; VkImageCreateFlags flags; VkImageUsageFlags usage;
} vkn_img_desc;
typedef struct vkn_view_desc {
    VkImageViewType type; VkFormat format; uint32_t base_level, levels, base_layer, layers;
    VkComponentMapping swz; VkImageAspectFlags aspect;
    uint32_t att;   // [2.4] 1 = an attachment view (vkn_rpass): every aspect of a depth / stencil format (a sampled view has one)
} vkn_view_desc;
typedef struct vkn_img vkn_img;
struct vkn_img {
    VkImage img; vkn_img_desc d; uint64_t tag;     // the owner's key
    uint64_t need, align; uint32_t type_bits;      // memory requirements
    VkDeviceMemory mem; uint64_t mem_off; int32_t chunk; uint8_t bound, lazy_reason;
    uint32_t rp_state;                             // [2.4] vkn_rpass (atomic): 0 = no frame used it yet (UNDEFINED), [2.12] 1 = being put into the prologue, 2 = its init recorded there
    uint8_t gpu_written;                           // [С4/1 fast28] (atomic) a render target / storage image of a recording: its storage no longer holds its texels
    uint32_t last_write;                           // [pic29] (atomic) frame + 1 of the last pass / clear / storage bind that wrote it (vkn_rp_stamp); 0 = never
    uint32_t shares; uint8_t alias;                // [С4/1 fast30] the OWNER's (game side, core never reads them): extra holders of this image, alias state bits
    uint32_t taint;                                // [fast31] (atomic) frame + 1 when a draw that sampled a STALE image drew into it (hle_etr_vkn_stale.c)
    uint8_t wctx, wkind;                           // [fast31] (atomic) who wrote it last: context + 1 (0 = unknown), VKN_WK_* (vkn_img_stamp_by)
    uint32_t wseq; uint8_t wkeep1;                 // [4.6 27.11] (atomic) writes counted by vkn_img_stamp_by / _stamp / _wseq_bump, except the pass begins
                                                   // of context wkeep1 - 1 (0 = none; hle_etr_vkn_shcache.c sets it on the shadow atlas and tracks those itself)
    uint8_t lclr;                                  // [ghost6 29.11] the OWNER's (atomic): a colour target of a scene context (dm/host/hle_etr_vkn_loadclr.c)
    uint8_t lclr_w;                                // [ghost6b 29.11] the OWNER's (atomic): 1 + its entry in the loadclear readers watch (0 = none)
    // private
    struct vkn_view_ent *views; uint32_t nviews; uint64_t release_ns; vkn_img *next;
    uint64_t release_serial;   // [5.5f.8 2.12] vkn_mtf_queued() at vkn_img_release: destroyed once the grace passed AND that serial finished
    uint64_t uid;              // [5.5f.9 2.12] a serial of its own (never 0, never reused): vkn_rpass's framebuffer cache keys on it - the
                               // address and the view handles of a gone image may come back
    struct vkn_grp *grp; uint64_t grp_off; vkn_img *grp_next;   // [3.1 29.11] the shared memory it is bound in (vkn_img_bind_grp; NULL = its own)
};
enum { VKN_LAZY_NONE, VKN_LAZY_CAP, VKN_LAZY_NOMEM, VKN_LAZY_OFF };
// The image (no memory yet). NULL = refused (*why; nothing left behind).
vkn_img *vkn_img_create(const vkn_img_desc *d, uint64_t tag, const char **why);
// Binds memory under the cap. 1 = bound (now or before), 0 = lazy (img->lazy_reason says why).
int vkn_img_bind(vkn_img *im);
// The view (cached on the image; at most VKN_IMG_VIEWS different ones). VK_NULL_HANDLE = unbound image or refused.
enum { VKN_IMG_VIEWS = 32 };   // [С4/1 fast30] 32 (was 16): images shared by several engine textures over one storage collect their views
VkImageView vkn_img_view(vkn_img *im, const vkn_view_desc *v);
// [3.13] the description of a view this image made (vkn_img_view); 0 = not one of its views
int vkn_img_view_desc(vkn_img *im, VkImageView v, vkn_view_desc *out);
void vkn_img_release(vkn_img *im);   // deferred (grace) destruction of the image, its views and its memory range
// [pic29 26.11] Write stamps: the frame number (set at every present by the game side) goes into last_write (+1) of every image a pass
// begins on, a remembered clear clears, or a storage bind may write (vkn_img_stamp). A sampled image that was written once and not for
// many frames since is a candidate for stale content on screen (dm/host/hle_etr_vkn_stale.c).
void vkn_img_frame_set(uint32_t frame);
uint32_t vkn_img_frame(void);
// [fast31] the same + who: the context (0..31, -1 unknown) and the kind of write; the stale census names the last writer of a storage range
enum { VKN_WK_NONE, VKN_WK_PASS, VKN_WK_CLEAR, VKN_WK_STORAGE_DRAW, VKN_WK_STORAGE_DISPATCH, VKN_WK_COPY, VKN_WK_N };
static inline void vkn_img_stamp_by(vkn_img *im, int ctx, int kind) {
    if (!im) return;
    const uint32_t f = vkn_img_frame() + 1;
    if (__atomic_load_n(&im->last_write, __ATOMIC_RELAXED) != f) __atomic_store_n(&im->last_write, f, __ATOMIC_RELAXED);
    const uint8_t c = (uint8_t)(ctx >= 0 && ctx < 255 ? ctx + 1 : 0), k = (uint8_t)kind;
    if (__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) != c) __atomic_store_n(&im->wctx, c, __ATOMIC_RELAXED);
    if (__atomic_load_n(&im->wkind, __ATOMIC_RELAXED) != k) __atomic_store_n(&im->wkind, k, __ATOMIC_RELAXED);
    if (!(kind == VKN_WK_PASS && ctx >= 0 && __atomic_load_n(&im->wkeep1, __ATOMIC_RELAXED) == (uint8_t)(ctx + 1))) __atomic_fetch_add(&im->wseq, 1, __ATOMIC_RELAXED);   // [4.6]
}
static inline void vkn_img_stamp(vkn_img *im) {
    if (!im) return;
    const uint32_t f = vkn_img_frame() + 1;
    if (__atomic_load_n(&im->last_write, __ATOMIC_RELAXED) != f) __atomic_store_n(&im->last_write, f, __ATOMIC_RELAXED);
    __atomic_fetch_add(&im->wseq, 1, __ATOMIC_RELAXED);   // [4.6]
}
// [4.6 27.11] a write the stamps do not see (texture uploads / refills: hle_etr_vkn_texfill.c): the write counter only
static inline void vkn_img_wseq_bump(vkn_img *im) { if (im) __atomic_fetch_add(&im->wseq, 1, __ATOMIC_RELAXED); }
void vkn_heap_collect(int force);    // frees what is due (force: everything released)

// ---- [3.1 29.11] shared image memory: memory aliasing as NVN pool storage ----
// A group is ONE memory range (device-local, from the chunks; a range bigger than half a chunk gets its own allocation) that several
// images are bound into at offsets the owner chooses (two images over the same bytes = memory aliasing). The owner (dm/host/
// hle_etr_vkn_rtalias.c) decides who goes where and that two images share bytes only where the engine's textures share storage on the
// Switch. The group lives while its owner holds it (vkn_grp_release) or an image is bound in it (until that image is destroyed). Its
// bytes count once into bound_bytes (the cap); the images in it add nothing there.
// Content rule (Vulkan memory aliasing): after one image of a group wrote its bytes, another image over them sees undefined content -
// as the Switch sees another texture's bytes over its storage. The first use of an image (vkn_rpass vkn_rp_use) zero-fills it only
// when no other image over its bytes was put into use before (fresh memory = zero, as a new pool; afterwards the bytes belong to
// whoever wrote them last): vkn_img_grp_inited_other.
typedef struct vkn_grp vkn_grp;
vkn_grp *vkn_grp_create(uint64_t size, uint64_t align, uint32_t type_bits, uint64_t tag, const char **why);   // NULL = refused (*why)
// 1 = im (no memory yet) bound at off of g; 0 = refused (*why: memory type, alignment, outside the group, already bound)
int vkn_img_bind_grp(vkn_img *im, vkn_grp *g, uint64_t off, const char **why);
void vkn_grp_release(vkn_grp *g);   // the owner is done with it (the memory goes with the last image bound in it)
uint64_t vkn_grp_size(const vkn_grp *g);
// another image of im's group over im's bytes was put into use (vkn_rpass rp_state != 0): 1 (counted: a first use without the zero fill)
int vkn_img_grp_inited_other(const vkn_img *im);
// another image of im's group over im's bytes was written later than im (vkn_img.last_write): 1 (LOADCLEAR clears the newest only)
int vkn_img_grp_newer(const vkn_img *im);
int vkn_img_grp_overlap(const vkn_img *a, const vkn_img *b);   // both in one group and their bytes overlap
// a pass / clear wrote im: 1 when the previous writer of its group was ANOTHER image over its bytes (*prev_tag, *prev_frame: its tag
// and stamp; frame = now's stamp). For the census of alias switches; values only (no pointer to an image that may be gone).
int vkn_grp_note_write(vkn_img *im, uint32_t frame, uint64_t *prev_tag, uint32_t *prev_frame);
// the census: the group's bytes when im is the one its memory is charged to (the newest image bound in it), else 0; im's own need when no group
uint64_t vkn_img_grp_charge(const vkn_img *im);

// ---- samplers (deduplicated: the engine makes many equal ones; drivers cap samplers at ~4000) ----
// VK_NULL_HANDLE = refused (over the cap: the placeholder sampler is the caller's fallback).
VkSampler vkn_sampler_get(const VkSamplerCreateInfo *ci);
VkSampler vkn_sampler_default(void);

// ---- the bindless heap ----
enum { VKN_HEAP_TEX, VKN_HEAP_SAMP };
typedef struct vkn_heap vkn_heap;
vkn_heap *vkn_heap_create(int kind, uint32_t want, uint32_t max, const char **why);
void vkn_heap_destroy(vkn_heap *h);
uint32_t vkn_heap_cap(const vkn_heap *h);
// [ETERNAL 5.15г] a count bumped after every change of any heap entry's mirror (read it BEFORE vkn_heap_entry: an answer checked under
// count n stays true while the count is n)
uint64_t vkn_heap_gen(void);
VkDescriptorSetLayout vkn_heap_layout(const vkn_heap *h);
VkDescriptorSet vkn_heap_set(const vkn_heap *h);
// Entry idx: a view (VK_NULL_HANDLE = the placeholder) / a sampler (VK_NULL_HANDLE = the default). 0 = written, -1 = idx out of the heap.
int vkn_heap_put_view(vkn_heap *h, uint32_t idx, VkImageView v);
// [2.4] the same with the layout the image rests in (vkn_rpass.h vkn_rp_rest: GENERAL for storage images); put_view = SHADER_READ_ONLY_OPTIMAL
int vkn_heap_put_view_layout(vkn_heap *h, uint32_t idx, VkImageView v, VkImageLayout layout);
int vkn_heap_put_sampler(vkn_heap *h, uint32_t idx, VkSampler s);
// [ETERNAL 3.6б-2] What entry idx holds now (a texture heap: the view - the placeholder's own view for an empty entry - and its layout; a
// sampler heap: the sampler, the default one for an empty entry): lock-free, the last written. 0 = ok, -1 = out of the heap / no mirror.
int vkn_heap_entry(const vkn_heap *h, uint32_t idx, uint64_t *obj, VkImageLayout *layout);

// ---- shader modules ----
VkShaderModule vkn_module_create(const uint32_t *words, size_t n);   // counted; VK_NULL_HANDLE = refused
void vkn_module_destroy(VkShaderModule m);

typedef struct vkn_heap_stats {
    uint64_t imgs_live, imgs_made, imgs_refused, imgs_released, imgs_freed, imgs_pending;
    uint64_t bound_live, bound_bytes, lazy_live, lazy_bytes, need_bytes, lazy_cap, lazy_nomem;   // need = every live image's requirement
    uint64_t chunks, chunk_bytes, dedicated, dedicated_bytes, mem_cap;
    uint64_t views_live, views_made, views_refused, views_full;
    uint64_t samplers, sampler_gets, sampler_refused;
    uint64_t heaps, heap_writes, heap_out;
    uint64_t modules_live, modules_made, modules_refused, module_bytes;
    uint64_t grp_live, grp_bytes, grp_made, grp_refused, grp_imgs, grp_img_need, grp_bind_refused, grp_nozero;   // [3.1] groups, their bytes; images bound in them, what they would cost alone
    uint64_t imgs_held_gpu;   // [5.5f.8 2.12] collects that kept a released image past its grace: a submit queued before its release still ran
    uint64_t chunk_used;      // [5.5f.7 2.12] bytes taken in the shared chunks now (their ranges: 0 once every image in them is gone)
    uint64_t chunk_nomem, fr_lost;   // [5.5f.7] chunks not made for want of CPU memory (the bind: lazy, no memory); ranges not given back (never: the take reserves)
} vkn_heap_stats;
void vkn_heap_stats_get(vkn_heap_stats *s);

#ifdef __cplusplus
}
#endif
#endif
