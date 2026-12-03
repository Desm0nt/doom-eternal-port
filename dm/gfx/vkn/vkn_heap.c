// [ETERNAL route B] Resources of our own driver: images, views, samplers, the bindless heap, shader modules (vkn_heap.h; package 1.5).
#ifdef DM_VKN_CORE
#include "vkn_heap.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL lock, the colour-output fact of a module (route B: hle_etr_vkn_drv.c; weak)
#include "vkn_smod.h"   // [1.3 27.11] the shader-module store: live bytes, tokens (weak: a link without vkn_smod.c as before)
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
static vkn_heap_cfg g_cfg; static int g_init; static uint32_t g_grace_ms = VKN_HEAP_GRACE_MS;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // images, memory, views, the release list
static vkn_heap_stats g_st;                                // under g_mu (samplers / modules / heaps: atomics below)
static _Atomic uint64_t a_hgen;   // [ETERNAL 5.15г] bumped after every change of an entry's mirror (vkn_heap_gen)
static _Atomic uint64_t a_samp_gets, a_samp_ref, a_heaps, a_hwrites, a_hout, a_mod_live, a_mod_made, a_mod_ref, a_mod_bytes;
void vkn_heap_set_grace_ms(uint32_t ms) { g_grace_ms = ms; }
// [5.5f.8 2.12] route B's frame core (vkn_mtf.c; weak: other links / host tests without it release by the clock alone, as before)
extern uint64_t vkn_mtf_queued(void) __attribute__((weak));
extern uint64_t vkn_mtf_completed(void) __attribute__((weak));
static VkDevice dev(void) { const vkn_dev *d = vkn_device(); return d ? d->dev : VK_NULL_HANDLE; }

// ---------------------------------------------------------------- formats
static struct { VkFormat f; VkFormatFeatureFlags v; } g_fmt[256]; static uint32_t g_nfmt; static pthread_mutex_t g_fmt_mu = PTHREAD_MUTEX_INITIALIZER;
VkFormatFeatureFlags vkn_fmt_features(VkFormat f) {
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    pthread_mutex_lock(&g_fmt_mu);
    for (uint32_t i = 0; i < g_nfmt; i++) if (g_fmt[i].f == f) { const VkFormatFeatureFlags v = g_fmt[i].v; pthread_mutex_unlock(&g_fmt_mu); return v; }
    VkFormatProperties p; memset(&p, 0, sizeof p); vkGetPhysicalDeviceFormatProperties(d->phys, f, &p);
    if (g_nfmt < 256) { g_fmt[g_nfmt].f = f; g_fmt[g_nfmt].v = p.optimalTilingFeatures; g_nfmt++; }
    pthread_mutex_unlock(&g_fmt_mu);
    return p.optimalTilingFeatures;
}
int vkn_fmt_image_ok(VkFormat f, VkImageType type, VkImageUsageFlags usage, VkImageCreateFlags flags) {
    const vkn_dev *d = vkn_device(); if (!d || f == VK_FORMAT_UNDEFINED) return 0;
    const VkFormatFeatureFlags v = vkn_fmt_features(f);
    if ((usage & VK_IMAGE_USAGE_SAMPLED_BIT) && !(v & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return 0;
    if ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && !(v & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return 0;
    if ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && !(v & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return 0;
    if ((usage & VK_IMAGE_USAGE_STORAGE_BIT) && !(v & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return 0;
    VkImageFormatProperties ip; memset(&ip, 0, sizeof ip);
    return vkGetPhysicalDeviceImageFormatProperties(d->phys, f, type, VK_IMAGE_TILING_OPTIMAL, usage, flags, &ip) == VK_SUCCESS;
}
int vkn_fmt_is_depth(VkFormat f) {
    switch (f) {
        case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: return 1;
        case VK_FORMAT_S8_UINT: return 2;
        case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return 3;
        default: return 0;
    }
}
int vkn_fmt_is_compressed(VkFormat f) {
    return (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) ||   // BC, ETC2, EAC, ASTC LDR (contiguous enum range)
           (f >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && f <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK);    // [bcx 3.12] ASTC HDR (BC6H -> ASTC 4x4 HDR, vkn_bcgpu.c)
}

// ---------------------------------------------------------------- image memory: chunks with first-fit free ranges
typedef struct { uint64_t off, size; } frange;
// [5.5f.7 2.12] (review 26) nblk: ranges taken. The free ranges are maximal (a give merges with both neighbours), so two of them have a taken
// one between: nfr <= nblk + 1. fr_take keeps capfr >= nblk + 1 after every take (its own realloc - a take may fail), so a give - after it
// nfr <= nblk - 1 + 1 - never needs memory: a range always comes back
typedef struct chunk { VkDeviceMemory mem; uint64_t size, used; uint32_t mtype; frange *fr; uint32_t nfr, capfr, nblk; uint8_t dedicated, live; } chunk;
static chunk *g_ch; static uint32_t g_nch, g_capch;
static int fr_room(chunk *c, uint32_t need) {   // capfr >= need (0) or -1 (no memory: nothing changed)
    if (c->capfr >= need) return 0;
    uint32_t cap = c->capfr * 2 + 4; if (cap < need) cap = need;
    frange *n = realloc(c->fr, sizeof *n * cap); if (!n) return -1;
    c->fr = n; c->capfr = cap; return 0;
}
static int fr_take(chunk *c, uint64_t need, uint64_t align, uint64_t *off) {
    if (fr_room(c, c->nblk + 2)) return -1;   // [5.5f.7] (after this take: nblk + 1 taken, room for nblk + 2 free ranges = a split now and any give later)
    for (uint32_t i = 0; i < c->nfr; i++) {
        const uint64_t a = (c->fr[i].off + align - 1) & ~(align - 1), end = c->fr[i].off + c->fr[i].size;
        if (a + need > end) continue;
        const frange r = c->fr[i];
        // [r.off, a) stays free, [a + need, end) stays free
        if (a > r.off && a + need < end) {   // split in two (room: above)
            memmove(&c->fr[i + 2], &c->fr[i + 1], sizeof *c->fr * (c->nfr - i - 1)); c->nfr++;
            c->fr[i].size = a - r.off; c->fr[i + 1].off = a + need; c->fr[i + 1].size = end - a - need;
        } else if (a > r.off) c->fr[i].size = a - r.off;
        else if (a + need < end) { c->fr[i].off = a + need; c->fr[i].size = end - a - need; }
        else { memmove(&c->fr[i], &c->fr[i + 1], sizeof *c->fr * (c->nfr - i - 1)); c->nfr--; }
        *off = a; c->used += need; c->nblk++; return 0;
    }
    return -1;
}
static void fr_give(chunk *c, uint64_t off, uint64_t size) {   // sorted insert + merge with both neighbours; [5.5f.7] never allocates (fr_take)
    uint32_t i = 0; while (i < c->nfr && c->fr[i].off < off) i++;
    const int left = i > 0 && c->fr[i - 1].off + c->fr[i - 1].size == off, right = i < c->nfr && off + size == c->fr[i].off;
    if (left && right) { c->fr[i - 1].size += size + c->fr[i].size; memmove(&c->fr[i], &c->fr[i + 1], sizeof *c->fr * (c->nfr - i - 1)); c->nfr--; }
    else if (left) c->fr[i - 1].size += size;
    else if (right) { c->fr[i].off = off; c->fr[i].size += size; }
    else if (c->nfr < c->capfr) { memmove(&c->fr[i + 1], &c->fr[i], sizeof *c->fr * (c->nfr - i)); c->fr[i].off = off; c->fr[i].size = size; c->nfr++; }
    else { g_st.fr_lost++; vkn_logf(RED "heap: chunk free-range list full at a give (cannot happen: capfr %u, taken %u)", c->capfr, c->nblk); }   // (the range stays out of use; the counts below still drop)
    c->used -= size; if (c->nblk) c->nblk--;
    if (!c->used && c->fr && c->capfr) { c->nfr = 1; c->fr[0].off = 0; c->fr[0].size = c->size; }   // (empty: one whole range - also after the impossible case above)
}
// [5.5f.7 2.12] (review 25) everything the chunk needs is made before the memory is allocated, and the memory goes back if the table cannot grow
static int chunk_new(uint32_t mtype, uint64_t size, int dedicated) {   // under g_mu; index or -1
    frange *fr = NULL;
    if (!dedicated && !(fr = malloc(sizeof *fr * 4))) { g_st.chunk_nomem++; return -1; }
    uint32_t i = 0; while (i < g_nch && g_ch[i].live) i++;
    if (i == g_capch) {
        chunk *n = realloc(g_ch, sizeof *n * (g_capch * 2 + 8));
        if (!n) { free(fr); g_st.chunk_nomem++; return -1; }
        memset(n + g_capch, 0, sizeof *n * (g_capch + 8)); g_ch = n; g_capch = g_capch * 2 + 8;
    }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, mtype};
    VkDeviceMemory m = VK_NULL_HANDLE;
    if (vkAllocateMemory(dev(), &ai, NULL, &m) != VK_SUCCESS) { free(fr); return -1; }
    if (i == g_nch) g_nch++;
    chunk *c = &g_ch[i]; free(c->fr); memset(c, 0, sizeof *c);
    c->mem = m; c->size = size; c->mtype = mtype; c->dedicated = (uint8_t)dedicated; c->live = 1;
    if (!dedicated) { c->fr = fr; c->capfr = 4; c->nfr = 1; c->fr[0].off = 0; c->fr[0].size = size; }
    if (dedicated) { g_st.dedicated++; g_st.dedicated_bytes += size; } else { g_st.chunks++; g_st.chunk_bytes += size; }
    return (int)i;
}
static void chunk_free(uint32_t i) {   // under g_mu
    chunk *c = &g_ch[i];
    vkFreeMemory(dev(), c->mem, NULL);
    if (c->dedicated) { g_st.dedicated--; g_st.dedicated_bytes -= c->size; } else { g_st.chunks--; g_st.chunk_bytes -= c->size; }
    free(c->fr); memset(c, 0, sizeof *c);
}

// ---------------------------------------------------------------- images and views
typedef struct vkn_view_ent { vkn_view_desc d; VkImageView v; struct vkn_view_ent *next; } vkn_view_ent;
static vkn_img *g_rel;   // released, waiting out the grace
static uint32_t g_img_frame;   // [pic29] the write stamps' frame (vkn_heap.h vkn_img_stamp)
void vkn_img_frame_set(uint32_t frame) { __atomic_store_n(&g_img_frame, frame, __ATOMIC_RELAXED); }
uint32_t vkn_img_frame(void) { return __atomic_load_n(&g_img_frame, __ATOMIC_RELAXED); }
vkn_img *vkn_img_create(const vkn_img_desc *d, uint64_t tag, const char **why) {
    if (why) *why = NULL;
    if (!g_init || !dev()) { if (why) *why = "no device"; return NULL; }
    VkImageCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ci.flags = d->flags; ci.imageType = d->type; ci.format = d->format;
    ci.extent.width = d->w ? d->w : 1; ci.extent.height = d->h ? d->h : 1; ci.extent.depth = d->d ? d->d : 1;
    ci.mipLevels = d->levels ? d->levels : 1; ci.arrayLayers = d->layers ? d->layers : 1; ci.samples = d->samples ? d->samples : VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = d->usage; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(dev(), &ci, NULL, &img) != VK_SUCCESS) { pthread_mutex_lock(&g_mu); g_st.imgs_refused++; pthread_mutex_unlock(&g_mu); if (why) *why = "vkCreateImage failed"; return NULL; }
    vkn_img *im = calloc(1, sizeof *im);
    if (!im) { vkDestroyImage(dev(), img, NULL); if (why) *why = "no host memory"; return NULL; }
    im->img = img; im->d = *d; im->d.w = ci.extent.width; im->d.h = ci.extent.height; im->d.d = ci.extent.depth; im->d.levels = ci.mipLevels; im->d.layers = ci.arrayLayers; im->d.samples = ci.samples;
    im->tag = tag; im->chunk = -1; im->lazy_reason = VKN_LAZY_OFF;
    static _Atomic uint64_t s_uid; im->uid = atomic_fetch_add_explicit(&s_uid, 1, memory_order_relaxed) + 1;   // [5.5f.9]
    VkMemoryRequirements r; memset(&r, 0, sizeof r); vkGetImageMemoryRequirements(dev(), img, &r);
    im->need = r.size; im->align = r.alignment ? r.alignment : 1; im->type_bits = r.memoryTypeBits;
    pthread_mutex_lock(&g_mu);
    g_st.imgs_live++; g_st.imgs_made++; g_st.need_bytes += im->need; g_st.lazy_live++; g_st.lazy_bytes += im->need;
    pthread_mutex_unlock(&g_mu);
    return im;
}
// a range of `need` bytes of memory type mt (a chunk's free range, or its own allocation past half a chunk); -1 = none (under g_mu)
static int mem_take(int mt, uint64_t need, uint64_t align, uint64_t *off) {
    const uint64_t csz = (uint64_t)(g_cfg.chunk_mb ? g_cfg.chunk_mb : 32) << 20;
    int ci = -1; *off = 0;
    if (mt >= 0 && need > csz / 2) ci = chunk_new((uint32_t)mt, need, 1);
    else if (mt >= 0) {
        for (uint32_t i = 0; i < g_nch && ci < 0; i++) if (g_ch[i].live && !g_ch[i].dedicated && g_ch[i].mtype == (uint32_t)mt && !fr_take(&g_ch[i], need, align, off)) ci = (int)i;
        if (ci < 0) { const int n = chunk_new((uint32_t)mt, csz, 0); if (n >= 0 && !fr_take(&g_ch[n], need, align, off)) ci = n; }
    }
    return ci;
}
static void mem_give(int ci, uint64_t off, uint64_t need) { if (g_ch[ci].dedicated) chunk_free((uint32_t)ci); else fr_give(&g_ch[ci], off, need); }   // under g_mu
int vkn_img_bind(vkn_img *im) {
    if (!im) return 0;
    pthread_mutex_lock(&g_mu);
    if (im->bound) { pthread_mutex_unlock(&g_mu); return 1; }
    const uint64_t used = g_st.bound_bytes;
    if (!g_cfg.mem_cap || used + im->need > g_cfg.mem_cap) {
        if (im->lazy_reason != VKN_LAZY_CAP) g_st.lazy_cap++;
        im->lazy_reason = VKN_LAZY_CAP; pthread_mutex_unlock(&g_mu); return 0;
    }
    const int mt = vkn_mem_type(im->type_bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    uint64_t off = 0; const int ci = mem_take(mt, im->need, im->align, &off);
    if (ci < 0 || vkBindImageMemory(dev(), im->img, g_ch[ci].mem, off) != VK_SUCCESS) {
        if (ci >= 0) mem_give(ci, off, im->need);
        if (im->lazy_reason != VKN_LAZY_NOMEM) g_st.lazy_nomem++;
        im->lazy_reason = VKN_LAZY_NOMEM; pthread_mutex_unlock(&g_mu); return 0;
    }
    im->mem = g_ch[ci].mem; im->mem_off = off; im->chunk = ci; im->bound = 1; im->lazy_reason = VKN_LAZY_NONE;
    g_st.bound_live++; g_st.bound_bytes += im->need; g_st.lazy_live--; g_st.lazy_bytes -= im->need;
    pthread_mutex_unlock(&g_mu);
    return 1;
}
static VkImageAspectFlags aspect_of(VkFormat f, VkImageAspectFlags want) {
    const int z = vkn_fmt_is_depth(f);
    if (!z) return VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageAspectFlags all = (z & 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (z & 2 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    if (z == 2) all = VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageAspectFlags a = want & all;
    return a ? (a == all && z == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT : a) : (z == 2 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT);   // a sampled view has one aspect
}
int vkn_img_view_desc(vkn_img *im, VkImageView v, vkn_view_desc *out) {   // [3.13]
    if (!im || !v || !out) return 0;
    pthread_mutex_lock(&g_mu);
    int r = 0; for (vkn_view_ent *e = im->views; e; e = e->next) if (e->v == v) { *out = e->d; r = 1; break; }
    pthread_mutex_unlock(&g_mu);
    return r;
}
VkImageView vkn_img_view(vkn_img *im, const vkn_view_desc *v) {
    if (!im || !v) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    if (!im->bound) { pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }
    vkn_view_desc k = *v;
    if (k.base_level >= im->d.levels) k.base_level = im->d.levels - 1;
    if (!k.levels || k.base_level + k.levels > im->d.levels) k.levels = im->d.levels - k.base_level;
    if (k.base_layer >= im->d.layers) k.base_layer = im->d.layers - 1;
    if (!k.layers || k.base_layer + k.layers > im->d.layers) k.layers = im->d.layers - k.base_layer;
    if (k.format == VK_FORMAT_UNDEFINED) k.format = im->d.format;
    k.aspect = aspect_of(k.format, k.aspect);
    if (k.att) { const int z = vkn_fmt_is_depth(k.format); k.att = 1; k.aspect = !z ? VK_IMAGE_ASPECT_COLOR_BIT : z == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : k.aspect; }   // [2.4] attachment: every aspect
    if ((k.type == VK_IMAGE_VIEW_TYPE_CUBE || k.type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && (!(im->d.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) || k.layers % 6))
        k.type = k.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (k.type == VK_IMAGE_VIEW_TYPE_CUBE && k.layers != 6) k.type = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    if ((k.type == VK_IMAGE_VIEW_TYPE_2D || k.type == VK_IMAGE_VIEW_TYPE_1D) && k.layers > 1) k.layers = 1;
    for (vkn_view_ent *e = im->views; e; e = e->next) if (!memcmp(&e->d, &k, sizeof k)) { const VkImageView r = e->v; pthread_mutex_unlock(&g_mu); return r; }
    if (im->nviews >= VKN_IMG_VIEWS) { g_st.views_full++; pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }
    VkImageViewCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; ci.image = im->img; ci.viewType = k.type; ci.format = k.format; ci.components = k.swz;
    ci.subresourceRange.aspectMask = k.aspect; ci.subresourceRange.baseMipLevel = k.base_level; ci.subresourceRange.levelCount = k.levels;
    ci.subresourceRange.baseArrayLayer = k.base_layer; ci.subresourceRange.layerCount = k.layers;
    VkImageView view = VK_NULL_HANDLE; vkn_view_ent *e = NULL;
    if (vkCreateImageView(dev(), &ci, NULL, &view) != VK_SUCCESS || !(e = calloc(1, sizeof *e))) {
        if (view) vkDestroyImageView(dev(), view, NULL);
        g_st.views_refused++; pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE;
    }
    e->d = k; e->v = view; e->next = im->views; im->views = e; im->nviews++;
    g_st.views_live++; g_st.views_made++;
    pthread_mutex_unlock(&g_mu);
    return view;
}
static void grp_unref_img(vkn_img *im);
static void img_destroy(vkn_img *im) {   // under g_mu
    for (vkn_view_ent *e = im->views, *n; e; e = n) { n = e->next; vkDestroyImageView(dev(), e->v, NULL); free(e); g_st.views_live--; }
    vkDestroyImage(dev(), im->img, NULL);
    if (im->grp) grp_unref_img(im);   // [3.1] its group's memory stays for the others
    else if (im->bound) {
        chunk *c = &g_ch[im->chunk];
        if (c->dedicated) chunk_free((uint32_t)im->chunk); else fr_give(c, im->mem_off, im->need);
    }
    g_st.imgs_freed++; g_st.imgs_pending--;
    free(im);
}
void vkn_img_release(vkn_img *im) {
    if (!im) return;
    pthread_mutex_lock(&g_mu);
    im->release_ns = vkn_now_ns(); im->next = g_rel; g_rel = im;
    im->release_serial = vkn_mtf_queued ? vkn_mtf_queued() : 0;   // [5.5f.8] every submit queued so far may still use it (review 24)
    g_st.imgs_live--; g_st.imgs_released++; g_st.imgs_pending++; g_st.need_bytes -= im->need;
    if (im->bound) { g_st.bound_live--; if (!im->grp) g_st.bound_bytes -= im->need; } else { g_st.lazy_live--; g_st.lazy_bytes -= im->need; }   // [3.1] a group's bytes go with the group
    pthread_mutex_unlock(&g_mu);
}
// [5.5f.8 2.12] (review 24) an image goes after the grace AND once the GPU finished every submit queued before its release (vkn_mtf_done:
// confirmed fences only since 5.5f.1): the clock alone freed it under a submit still running past the grace. A force (teardown) frees all.
// (vkn_mtf_completed before g_mu: vkn_mtf's prologue callbacks run under its mutex and may take g_mu)
void vkn_heap_collect(int force) {
    const uint64_t now = vkn_now_ns(), grace = (uint64_t)g_grace_ms * 1000000ull, fin = vkn_mtf_completed ? vkn_mtf_completed() : UINT64_MAX;
    pthread_mutex_lock(&g_mu);
    for (vkn_img **pp = &g_rel; *pp;) {
        vkn_img *im = *pp;
        const int due = force || now - im->release_ns >= grace;
        const int gpu = force || im->release_serial <= fin;
        if (due && gpu) { *pp = im->next; img_destroy(im); } else { if (due) g_st.imgs_held_gpu++; pp = &im->next; }
    }
    // empty chunks beyond the first of their type go back
    for (uint32_t i = 0; i < g_nch; i++) {
        if (!g_ch[i].live || g_ch[i].dedicated || g_ch[i].used) continue;
        int other = 0; for (uint32_t j = 0; j < g_nch; j++) if (j != i && g_ch[j].live && !g_ch[j].dedicated && g_ch[j].mtype == g_ch[i].mtype) other = 1;
        if (other || force) chunk_free(i);
    }
    pthread_mutex_unlock(&g_mu);
}

// ---------------------------------------------------------------- [3.1 29.11] shared image memory (vkn_heap.h)
struct vkn_grp {
    uint64_t size, align, mem_off, tag; VkDeviceMemory mem; int32_t chunk; uint32_t mtype, refs; vkn_img *imgs;   // refs: the owner + every image bound
    pthread_mutex_t wmu; uint64_t w_tag, w_off, w_end; uint32_t w_frame; uint8_t w_have;               // the last writer (values: vkn_grp_note_write)
};
static void grp_unref(vkn_grp *g) {   // under g_mu
    if (!g || !g->refs || --g->refs) return;
    mem_give(g->chunk, g->mem_off, g->size);
    g_st.grp_live--; g_st.grp_bytes -= g->size; g_st.bound_bytes -= g->size;
    pthread_mutex_destroy(&g->wmu); free(g);
}
static void grp_unref_img(vkn_img *im) {   // under g_mu: im leaves its group's list
    vkn_grp *g = im->grp;
    for (vkn_img **pp = &g->imgs; *pp; pp = &(*pp)->grp_next) if (*pp == im) { *pp = im->grp_next; break; }
    g_st.grp_imgs--; g_st.grp_img_need -= im->need;
    im->grp = NULL; im->grp_next = NULL;
    grp_unref(g);
}
vkn_grp *vkn_grp_create(uint64_t size, uint64_t align, uint32_t type_bits, uint64_t tag, const char **why) {
    if (why) *why = NULL;
    if (!g_init || !dev() || !size) { if (why) *why = "no device"; return NULL; }
    if (align < 4096) align = 4096;
    if (align & (align - 1)) { if (why) *why = "alignment not a power of two"; return NULL; }
    vkn_grp *g = calloc(1, sizeof *g);
    if (!g) { if (why) *why = "no host memory"; return NULL; }
    pthread_mutex_lock(&g_mu);
    const char *w = NULL; int ci = -1; uint64_t off = 0;
    const int mt = vkn_mem_type(type_bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (!g_cfg.mem_cap || g_st.bound_bytes + size > g_cfg.mem_cap) w = "over the cap";
    else if (mt < 0) w = "no memory type";
    else if ((ci = mem_take(mt, size, align, &off)) < 0) w = "no memory";
    if (w) { g_st.grp_refused++; pthread_mutex_unlock(&g_mu); free(g); if (why) *why = w; return NULL; }
    g->size = size; g->align = align; g->mem_off = off; g->tag = tag; g->mem = g_ch[ci].mem; g->chunk = ci; g->mtype = (uint32_t)mt; g->refs = 1;
    pthread_mutex_init(&g->wmu, NULL);
    g_st.grp_live++; g_st.grp_made++; g_st.grp_bytes += size; g_st.bound_bytes += size;
    pthread_mutex_unlock(&g_mu);
    return g;
}
uint64_t vkn_grp_size(const vkn_grp *g) { return g ? g->size : 0; }
int vkn_img_bind_grp(vkn_img *im, vkn_grp *g, uint64_t off, const char **why) {
    if (why) *why = NULL;
    if (!im || !g) { if (why) *why = "no image / group"; return 0; }
    pthread_mutex_lock(&g_mu);
    const char *w = NULL;
    if (im->bound) w = "already bound";
    else if (!((im->type_bits >> g->mtype) & 1)) w = "memory type";
    else if ((g->mem_off + off) % im->align) w = "alignment";
    else if (off > g->size || im->need > g->size - off) w = "outside the group";
    else if (vkBindImageMemory(dev(), im->img, g->mem, g->mem_off + off) != VK_SUCCESS) w = "vkBindImageMemory failed";
    if (w) { g_st.grp_bind_refused++; pthread_mutex_unlock(&g_mu); if (why) *why = w; return 0; }
    im->mem = g->mem; im->mem_off = g->mem_off + off; im->chunk = -1; im->bound = 1; im->lazy_reason = VKN_LAZY_NONE;
    im->grp = g; im->grp_off = off; im->grp_next = g->imgs; g->imgs = im; g->refs++;
    g_st.bound_live++; g_st.lazy_live--; g_st.lazy_bytes -= im->need; g_st.grp_imgs++; g_st.grp_img_need += im->need;
    pthread_mutex_unlock(&g_mu);
    return 1;
}
void vkn_grp_release(vkn_grp *g) { if (!g) return; pthread_mutex_lock(&g_mu); grp_unref(g); pthread_mutex_unlock(&g_mu); }
static int over(const vkn_img *a, const vkn_img *b) { return a->grp_off < b->grp_off + b->need && b->grp_off < a->grp_off + a->need; }
int vkn_img_grp_inited_other(const vkn_img *im) {
    if (!im || !im->grp) return 0;
    int r = 0;
    pthread_mutex_lock(&g_mu);
    if (im->grp) for (const vkn_img *o = im->grp->imgs; o && !r; o = o->grp_next) r = o != im && over(o, im) && __atomic_load_n(&o->rp_state, __ATOMIC_ACQUIRE) != 0;
    if (r) g_st.grp_nozero++;
    pthread_mutex_unlock(&g_mu);
    return r;
}
int vkn_img_grp_newer(const vkn_img *im) {
    if (!im || !im->grp) return 0;
    int r = 0; const uint32_t mine = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
    pthread_mutex_lock(&g_mu);
    if (im->grp) for (const vkn_img *o = im->grp->imgs; o && !r; o = o->grp_next) {
        const uint32_t lw = __atomic_load_n(&o->last_write, __ATOMIC_RELAXED);
        r = o != im && over(o, im) && lw && (int32_t)(lw - mine) > 0;
    }
    pthread_mutex_unlock(&g_mu);
    return r;
}
int vkn_img_grp_overlap(const vkn_img *a, const vkn_img *b) {
    if (!a || !b || a == b) return 0;
    pthread_mutex_lock(&g_mu); const int r = a->grp && a->grp == b->grp && over(a, b); pthread_mutex_unlock(&g_mu);
    return r;
}
int vkn_grp_note_write(vkn_img *im, uint32_t frame, uint64_t *prev_tag, uint32_t *prev_frame) {
    vkn_grp *g = im ? im->grp : NULL;   // (an image in a group stays in it until it is destroyed: the caller holds it)
    if (!g) return 0;
    const uint64_t lo = im->grp_off, hi = im->grp_off + im->need;
    pthread_mutex_lock(&g->wmu);
    const int sw = g->w_have && g->w_tag != im->tag && g->w_off < hi && lo < g->w_end;
    if (sw) { if (prev_tag) *prev_tag = g->w_tag; if (prev_frame) *prev_frame = g->w_frame; }
    g->w_have = 1; g->w_tag = im->tag; g->w_off = lo; g->w_end = hi; g->w_frame = frame;
    pthread_mutex_unlock(&g->wmu);
    return sw;
}
uint64_t vkn_img_grp_charge(const vkn_img *im) {
    if (!im) return 0;
    pthread_mutex_lock(&g_mu); const uint64_t r = !im->grp ? im->need : im->grp->imgs == im ? im->grp->size : 0; pthread_mutex_unlock(&g_mu);
    return r;
}

// ---------------------------------------------------------------- samplers
typedef struct { VkSamplerCreateInfo k; VkSamplerReductionMode red; VkSampler s; } samp_ent;
static samp_ent *g_samp; static uint32_t g_nsamp, g_capsamp, g_maxsamp; static pthread_mutex_t g_samp_mu = PTHREAD_MUTEX_INITIALIZER;
static VkSampler g_samp_default;
static void samp_key(const VkSamplerCreateInfo *ci, VkSamplerCreateInfo *k, VkSamplerReductionMode *red) {
    *k = *ci; k->pNext = NULL; k->sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    *red = VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO) { *red = ((const VkSamplerReductionModeCreateInfo *)p)->reductionMode; break; }
}
VkSampler vkn_sampler_get(const VkSamplerCreateInfo *ci) {
    if (!g_init || !ci) return VK_NULL_HANDLE;
    atomic_fetch_add(&a_samp_gets, 1);
    VkSamplerCreateInfo k; VkSamplerReductionMode red; samp_key(ci, &k, &red);
    pthread_mutex_lock(&g_samp_mu);
    for (uint32_t i = 0; i < g_nsamp; i++) if (!memcmp(&g_samp[i].k, &k, sizeof k) && g_samp[i].red == red) { const VkSampler s = g_samp[i].s; pthread_mutex_unlock(&g_samp_mu); return s; }
    VkSamplerCreateInfo cc = k;
    VkSamplerReductionModeCreateInfo rci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .pNext = NULL, .reductionMode = red};
    if (red != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) cc.pNext = &rci;
    VkSampler s = VK_NULL_HANDLE;
    if (g_nsamp >= g_maxsamp || vkCreateSampler(dev(), &cc, NULL, &s) != VK_SUCCESS) { pthread_mutex_unlock(&g_samp_mu); atomic_fetch_add(&a_samp_ref, 1); return VK_NULL_HANDLE; }
    if (g_nsamp == g_capsamp) { samp_ent *n = realloc(g_samp, sizeof *n * (g_capsamp * 2 + 16)); if (!n) { vkDestroySampler(dev(), s, NULL); pthread_mutex_unlock(&g_samp_mu); return VK_NULL_HANDLE; } g_samp = n; g_capsamp = g_capsamp * 2 + 16; }
    g_samp[g_nsamp].k = k; g_samp[g_nsamp].red = red; g_samp[g_nsamp].s = s; g_nsamp++;
    pthread_mutex_unlock(&g_samp_mu);
    return s;
}
VkSampler vkn_sampler_default(void) { return g_samp_default; }

// ---------------------------------------------------------------- the placeholder image
static VkImage g_ph_img; static VkDeviceMemory g_ph_mem; static VkImageView g_ph_view;
static int placeholder_make(void) {
    VkImageCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.extent.width = ci.extent.height = ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev(), &ci, NULL, &g_ph_img) != VK_SUCCESS) return -1;
    uint64_t bytes = 0;
    if (vkn_image_mem(g_ph_img, &g_ph_mem, &bytes)) return -1;
    VkImageViewCreateInfo vi; memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = g_ph_img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
    if (vkCreateImageView(dev(), &vi, NULL, &g_ph_view) != VK_SUCCESS) return -1;
    if (g_cfg.placeholder_clear) {   // zero, then SHADER_READ_ONLY (the layout the heap's entries are written with)
        VkCommandBuffer cb = vkn_once_begin();
        if (cb) {
            VkImageMemoryBarrier b; memset(&b, 0, sizeof b);
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = g_ph_img;
            b.subresourceRange = vi.subresourceRange; b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
            VkClearColorValue z; memset(&z, 0, sizeof z);
            vkCmdClearColorImage(cb, g_ph_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &vi.subresourceRange);
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
            if (vkn_once_end(cb)) vkn_logf(RED "heap: the placeholder's clear did not complete (its contents are undefined)");
        }
    }
    return 0;
}

// ---------------------------------------------------------------- the heap
struct vkn_heap { int kind; uint32_t cap; VkDescriptorSetLayout layout; VkDescriptorPool pool; VkDescriptorSet set; pthread_mutex_t mu;
                  uintptr_t *mobj; uint32_t *mlay; };   // [ETERNAL 3.6б-2] the mirror of every entry (view / sampler, layout): vkn_heap_entry
static VkDescriptorType heap_type(int kind) { return kind == VKN_HEAP_TEX ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER; }
static int heap_fill(vkn_heap *h, uint32_t first, uint32_t n) {   // placeholder / default sampler into [first, first+n); under h->mu
    enum { B = 1024 };
    VkDescriptorImageInfo ii[B];
    for (uint32_t done = 0; done < n;) {
        const uint32_t k = n - done < B ? n - done : B;
        for (uint32_t i = 0; i < k; i++) { ii[i].sampler = g_samp_default; ii[i].imageView = g_ph_view; ii[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }
        if (h->mobj) for (uint32_t i = 0; i < k; i++) {
            __atomic_store_n(&h->mobj[first + done + i], h->kind == VKN_HEAP_TEX ? (uintptr_t)g_ph_view : (uintptr_t)g_samp_default, __ATOMIC_RELAXED);
            __atomic_store_n(&h->mlay[first + done + i], (uint32_t)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, __ATOMIC_RELAXED);
        }
        VkWriteDescriptorSet w; memset(&w, 0, sizeof w);
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w.dstSet = h->set; w.dstBinding = 0; w.dstArrayElement = first + done; w.descriptorCount = k;
        w.descriptorType = heap_type(h->kind); w.pImageInfo = ii;
        vkUpdateDescriptorSets(dev(), 1, &w, 0, NULL);
        done += k;
    }
    atomic_fetch_add_explicit(&a_hgen, 1, memory_order_acq_rel);   // [5.15г]
    return 0;
}
static int heap_try(vkn_heap *h, uint32_t cap) {
    VkDescriptorSetLayoutBinding b; memset(&b, 0, sizeof b);
    b.binding = 0; b.descriptorType = heap_type(h->kind); b.descriptorCount = cap; b.stageFlags = VK_SHADER_STAGE_ALL;
    VkDescriptorBindingFlagsEXT bf = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT_EXT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT_EXT;
    VkDescriptorSetLayoutBindingFlagsCreateInfoEXT fi; memset(&fi, 0, sizeof fi);
    fi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT; fi.bindingCount = 1; fi.pBindingFlags = &bf;
    VkDescriptorSetLayoutCreateInfo li; memset(&li, 0, sizeof li);
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO; li.bindingCount = 1; li.pBindings = &b;
    if (g_cfg.uab) { li.pNext = &fi; li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT_EXT; }
    if (vkCreateDescriptorSetLayout(dev(), &li, NULL, &h->layout) != VK_SUCCESS) { h->layout = VK_NULL_HANDLE; return -1; }
    VkDescriptorPoolSize ps = {b.descriptorType, cap};
    VkDescriptorPoolCreateInfo pi; memset(&pi, 0, sizeof pi);
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO; pi.maxSets = 1; pi.poolSizeCount = 1; pi.pPoolSizes = &ps;
    if (g_cfg.uab) pi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT_EXT;
    VkDescriptorSetAllocateInfo ai; memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO; ai.descriptorSetCount = 1; ai.pSetLayouts = &h->layout;
    if (vkCreateDescriptorPool(dev(), &pi, NULL, &h->pool) != VK_SUCCESS) { h->pool = VK_NULL_HANDLE; goto fail; }
    ai.descriptorPool = h->pool;
    if (vkAllocateDescriptorSets(dev(), &ai, &h->set) != VK_SUCCESS) goto fail;
    h->cap = cap;
    return 0;
fail:
    if (h->pool) vkDestroyDescriptorPool(dev(), h->pool, NULL);
    vkDestroyDescriptorSetLayout(dev(), h->layout, NULL);
    h->pool = VK_NULL_HANDLE; h->layout = VK_NULL_HANDLE; h->set = VK_NULL_HANDLE;
    return -1;
}
vkn_heap *vkn_heap_create(int kind, uint32_t want, uint32_t max, const char **why) {
    if (why) *why = NULL;
    if (!g_init || !dev() || !want) { if (why) *why = !want ? "no entries" : "no device"; return NULL; }
    const vkn_dev *d = vkn_device();
    uint32_t lim = kind == VKN_HEAP_TEX ? d->props.limits.maxPerStageDescriptorSampledImages : d->props.limits.maxPerStageDescriptorSamplers;
    const uint32_t lim2 = kind == VKN_HEAP_TEX ? d->props.limits.maxDescriptorSetSampledImages : d->props.limits.maxDescriptorSetSamplers;
    if (lim2 && (!lim || lim2 < lim)) lim = lim2;
    if (g_cfg.uab) lim = 0;   // the update-after-bind limits are higher (Properties2, not queried): creation tells
    uint32_t cap = want;
    if (max && cap > max) cap = max;
    if (lim && cap > lim) cap = lim;
    vkn_heap *h = calloc(1, sizeof *h);
    if (!h) { if (why) *why = "no host memory"; return NULL; }
    h->kind = kind; pthread_mutex_init(&h->mu, NULL);
    while (heap_try(h, cap)) {
        if (cap <= 1024) { pthread_mutex_destroy(&h->mu); free(h); if (why) *why = "descriptor set creation failed"; return NULL; }
        cap /= 2;
    }
    h->mobj = calloc(h->cap, sizeof *h->mobj); h->mlay = calloc(h->cap, sizeof *h->mlay);   // [3.6б-2] (no memory: no mirror, vkn_heap_entry says -1)
    if (!h->mobj || !h->mlay) { free(h->mobj); free(h->mlay); h->mobj = NULL; h->mlay = NULL; }
    pthread_mutex_lock(&h->mu); heap_fill(h, 0, h->cap); pthread_mutex_unlock(&h->mu);
    atomic_fetch_add(&a_heaps, 1);
    vkn_logf("heap: %s heap of %u entries (wanted %u, cap %u, device limit %u%s)", kind == VKN_HEAP_TEX ? "texture" : "sampler", h->cap, want, max, lim, g_cfg.uab ? ", update-after-bind" : "");
    return h;
}
void vkn_heap_destroy(vkn_heap *h) {
    if (!h) return;
    vkDestroyDescriptorPool(dev(), h->pool, NULL); vkDestroyDescriptorSetLayout(dev(), h->layout, NULL);
    pthread_mutex_destroy(&h->mu); free(h->mobj); free(h->mlay); free(h); atomic_fetch_sub(&a_heaps, 1);
}
int vkn_heap_entry(const vkn_heap *h, uint32_t idx, uint64_t *obj, VkImageLayout *layout) {   // [3.6б-2]
    if (!h || !h->mobj || idx >= h->cap) return -1;
    *obj = (uint64_t)__atomic_load_n(&h->mobj[idx], __ATOMIC_ACQUIRE);
    if (layout) *layout = (VkImageLayout)__atomic_load_n(&h->mlay[idx], __ATOMIC_RELAXED);
    return 0;
}
uint32_t vkn_heap_cap(const vkn_heap *h) { return h ? h->cap : 0; }
uint64_t vkn_heap_gen(void) { return atomic_load_explicit(&a_hgen, memory_order_acquire); }   // [5.15г]
VkDescriptorSetLayout vkn_heap_layout(const vkn_heap *h) { return h ? h->layout : VK_NULL_HANDLE; }
VkDescriptorSet vkn_heap_set(const vkn_heap *h) { return h ? h->set : VK_NULL_HANDLE; }
static int heap_put(vkn_heap *h, uint32_t idx, VkImageView v, VkSampler s, VkImageLayout l) {
    if (!h || idx >= h->cap) { atomic_fetch_add(&a_hout, 1); return -1; }
    VkDescriptorImageInfo ii = {s ? s : g_samp_default, v ? v : g_ph_view, v ? l : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w; memset(&w, 0, sizeof w);
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w.dstSet = h->set; w.dstBinding = 0; w.dstArrayElement = idx; w.descriptorCount = 1;
    w.descriptorType = heap_type(h->kind); w.pImageInfo = &ii;
    pthread_mutex_lock(&h->mu); vkUpdateDescriptorSets(dev(), 1, &w, 0, NULL);
    if (h->mobj) {   // [3.6б-2] what the entry now holds
        __atomic_store_n(&h->mlay[idx], (uint32_t)ii.imageLayout, __ATOMIC_RELAXED);
        __atomic_store_n(&h->mobj[idx], h->kind == VKN_HEAP_TEX ? (uintptr_t)ii.imageView : (uintptr_t)ii.sampler, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&h->mu);
    atomic_fetch_add_explicit(&a_hgen, 1, memory_order_acq_rel);   // [5.15г] (after the mirror's store: a reader that saw the old count re-checks)
    atomic_fetch_add(&a_hwrites, 1);
    return 0;
}
int vkn_heap_put_view(vkn_heap *h, uint32_t idx, VkImageView v) { return h && h->kind == VKN_HEAP_TEX ? heap_put(h, idx, v, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) : -1; }
int vkn_heap_put_view_layout(vkn_heap *h, uint32_t idx, VkImageView v, VkImageLayout l) { return h && h->kind == VKN_HEAP_TEX ? heap_put(h, idx, v, VK_NULL_HANDLE, l) : -1; }   // [2.4]
int vkn_heap_put_sampler(vkn_heap *h, uint32_t idx, VkSampler s) { return h && h->kind == VKN_HEAP_SAMP ? heap_put(h, idx, VK_NULL_HANDLE, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) : -1; }

// ---------------------------------------------------------------- shader modules
// [ETERNAL 7.1/7.2 3.12] the port's last word on a module's SPIR-V before the driver (dm/host/hle_etr_vkn_gext.c: no ImageGatherExtended
// where the device lacks shaderImageGatherExtended); absent (DOS2, host tests) = the words as they are. n > 0 = *out (malloc'ed) to use.
size_t vkn_module_rewrite(const uint32_t *w, size_t n, uint32_t **out) __attribute__((weak));
VkShaderModule vkn_module_create(const uint32_t *words, size_t n) {
    if (!g_init || !words || n < 5 || words[0] != 0x07230203u) { atomic_fetch_add(&a_mod_ref, 1); return VK_NULL_HANDLE; }
    uint32_t *rw = NULL;   // [7.1/7.2 3.12]
    if (vkn_module_rewrite) { const size_t k = vkn_module_rewrite(words, n, &rw); if (k && rw) { words = rw; n = k; } else { free(rw); rw = NULL; } }
    VkShaderModuleCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO; ci.codeSize = n * 4; ci.pCode = words;
    VkShaderModule m = VK_NULL_HANDLE;
    const int lk = vkn_drvw_lock(); const VkResult r = vkCreateShaderModule(dev(), &ci, NULL, &m); vkn_drvw_unlock(lk);   // [4.3 27.11]
    if (r != VK_SUCCESS) { free(rw); atomic_fetch_add(&a_mod_ref, 1); return VK_NULL_HANDLE; }
    vkn_drvw_note(m, words, n);   // [4.3 27.11]
    if (vkn_smod_made) vkn_smod_made(m, words, n);   // [1.3 27.11]
    free(rw);
    atomic_fetch_add(&a_mod_live, 1); atomic_fetch_add(&a_mod_made, 1); atomic_fetch_add(&a_mod_bytes, n * 4);
    return m;
}
void vkn_module_destroy(VkShaderModule m) { if (m) { if (vkn_smod_destroying && vkn_smod_destroying(m)) return; vkn_drvw_forget(m); vkDestroyShaderModule(dev(), m, NULL); atomic_fetch_sub(&a_mod_live, 1); } }

// ---------------------------------------------------------------- init / stats
int vkn_heap_init(const vkn_heap_cfg *cfg) {
    if (g_init) return 0;
    const vkn_dev *d = vkn_device();
    if (!d || !cfg) { vkn_logf(RED "heap: no Vulkan device: route B resources off"); return -1; }
    g_cfg = *cfg; if (!g_cfg.chunk_mb) g_cfg.chunk_mb = 32;
    g_maxsamp = g_cfg.max_samplers;
    if (!g_maxsamp) { g_maxsamp = d->props.limits.maxSamplerAllocationCount / 2; if (!g_maxsamp || g_maxsamp > 2000) g_maxsamp = 2000; }
    g_init = 1;
    VkSamplerCreateInfo si; memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.maxLod = VK_LOD_CLAMP_NONE;
    g_samp_default = vkn_sampler_get(&si);
    if (!g_samp_default || placeholder_make()) { vkn_logf(RED "heap: no placeholder image / default sampler: route B resources off"); vkn_heap_shutdown(); return -1; }
    g_st.mem_cap = g_cfg.mem_cap;
    vkn_logf("heap: image memory cap %.0f MB in %u MB chunks, samplers up to %u, %s", g_cfg.mem_cap / 1048576.0, g_cfg.chunk_mb, g_maxsamp,
             g_cfg.uab ? "update-after-bind heaps" : "plain heaps (no descriptor indexing)");
    return 0;
}
void vkn_heap_shutdown(void) {
    if (!g_init) return;
    vkn_heap_collect(1);
    if (g_ph_view) vkDestroyImageView(dev(), g_ph_view, NULL);
    if (g_ph_img) vkDestroyImage(dev(), g_ph_img, NULL);
    if (g_ph_mem) vkFreeMemory(dev(), g_ph_mem, NULL);
    g_ph_view = VK_NULL_HANDLE; g_ph_img = VK_NULL_HANDLE; g_ph_mem = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_samp_mu);
    for (uint32_t i = 0; i < g_nsamp; i++) vkDestroySampler(dev(), g_samp[i].s, NULL);
    free(g_samp); g_samp = NULL; g_nsamp = g_capsamp = 0; g_samp_default = VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_samp_mu);
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < g_nch; i++) if (g_ch[i].live) chunk_free(i);
    free(g_ch); g_ch = NULL; g_nch = g_capch = 0;
    pthread_mutex_unlock(&g_mu);
    g_nfmt = 0; g_init = 0;
}
void vkn_heap_stats_get(vkn_heap_stats *s) {
    pthread_mutex_lock(&g_mu); *s = g_st;
    s->chunk_used = 0; for (uint32_t i = 0; i < g_nch; i++) if (g_ch[i].live && !g_ch[i].dedicated) s->chunk_used += g_ch[i].used;   // [5.5f.7]
    pthread_mutex_unlock(&g_mu);
    pthread_mutex_lock(&g_samp_mu); s->samplers = g_nsamp; pthread_mutex_unlock(&g_samp_mu);
    s->sampler_gets = atomic_load(&a_samp_gets); s->sampler_refused = atomic_load(&a_samp_ref);
    s->heaps = atomic_load(&a_heaps); s->heap_writes = atomic_load(&a_hwrites); s->heap_out = atomic_load(&a_hout);
    s->modules_live = atomic_load(&a_mod_live); s->modules_made = atomic_load(&a_mod_made); s->modules_refused = atomic_load(&a_mod_ref); s->module_bytes = atomic_load(&a_mod_bytes);
}
#endif
