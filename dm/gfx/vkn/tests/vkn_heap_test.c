// [ETERNAL route B] Host test of dm/gfx/vkn/vkn_heap.c (package 1.5) against the mock of tests/vkn_mock_vk.h:
//   init      placeholder (cleared with a one-shot submit) + default sampler; formats (features, image-format query, depth / compressed);
//   images    create (no memory), bind under the cap (chunks shared, offsets aligned, a big one dedicated), over the cap = lazy with
//             the reason, cap 0 = every image lazy, a failed allocation = lazy (no memory), release + grace, every object gone after;
//   views     cached per key, ranges clamped, cube on a non-cube image demoted, the VKN_IMG_VIEWS limit, none on a lazy image;
//   samplers  deduplicated, the cap (refused -> NULL), the default;
//   heap      capacity = min(wanted, max, device limit), placeholder everywhere at creation, writes, out of range, update-after-bind flags;
//   modules   SPIR-V accepted, junk refused, counters;
//   threads   creators / binders / viewers / releasers at once (TSan build);
//   fence     [5.5f.8 2.12] a released image waits for the grace AND for the submits queued before its release (vkn_mtf, stubbed here):
//             past the grace with that serial unfinished it stays (counted), once it finished it goes exactly once.
//   oom       [5.5f.7 2.12] (review 25, 26; the failing allocator, vkn_fail_alloc.h) a chunk whose range list cannot be allocated: the bind
//             fails cleanly (lazy, no memory), no chunk and no Vulkan allocation left; a fragmented chunk (every other image released) with
//             every allocation failing: releasing all the rest gives every range back - bytes used 0, the chunk empty, freed as before.
// Ends with "vkn_heap_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vkn_fail_alloc.h"   // [5.5f.7] (linked with -Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc: vkn_host_test.sh; before the mock: its own allocations never fail)
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_heap.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

static vkn_img_desc d2(uint32_t w, uint32_t h, uint32_t levels) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = VK_FORMAT_R8G8B8A8_UNORM; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = levels;
    d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return d;
}
static vkn_view_desc vd(VkImageViewType t) { vkn_view_desc v; memset(&v, 0, sizeof v); v.type = t; return v; }
static const vkn_view_desc V2D = {.type = VK_IMAGE_VIEW_TYPE_2D};
static uint64_t need_of(uint32_t w, uint32_t h, uint32_t layers) { return ((uint64_t)w * h * layers * 32 + 4095) & ~4095ull; }   // the mock's requirement

static void test_formats(void) {
    CHECK(vkn_fmt_image_ok(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0));
    mk_bc = 0; CHECK(!vkn_fmt_image_ok(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT, 0));
    CHECK(!vkn_fmt_image_ok(VK_FORMAT_D32_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_STORAGE_BIT, 0));   // depth: no storage feature
    mk_img_props_fail = 1; CHECK(!vkn_fmt_image_ok(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT, 0)); mk_img_props_fail = 0;
    CHECK_EQ(vkn_fmt_is_depth(VK_FORMAT_D24_UNORM_S8_UINT), 3); CHECK_EQ(vkn_fmt_is_depth(VK_FORMAT_S8_UINT), 2); CHECK_EQ(vkn_fmt_is_depth(VK_FORMAT_R8_UNORM), 0);
    CHECK(vkn_fmt_is_compressed(VK_FORMAT_BC7_SRGB_BLOCK) && vkn_fmt_is_compressed(VK_FORMAT_ASTC_8x8_UNORM_BLOCK) && !vkn_fmt_is_compressed(VK_FORMAT_R16G16B16A16_SFLOAT));
}

static void test_images(void) {
    vkn_heap_stats s;
    const uint64_t mem0 = mk_live(MK_MEMORY), img0 = mk_live(MK_IMAGE);
    const char *why = NULL;
    vkn_img_desc d = d2(64, 64, 7);
    vkn_img *a = vkn_img_create(&d, 1, &why), *b = vkn_img_create(&d, 2, &why);
    CHECK(a && b && !why); CHECK(a && !a->bound && a->need == need_of(64, 64, 1));
    CHECK_EQ(mk_live(MK_IMAGE), img0 + 2); CHECK_EQ(mk_live(MK_MEMORY), mem0);   // images cost no memory yet
    vkn_heap_stats_get(&s); CHECK_EQ(s.lazy_live, 2); CHECK_EQ(s.need_bytes, 2 * need_of(64, 64, 1));
    CHECK(vkn_img_view(a, &V2D) == VK_NULL_HANDLE);   // no view without memory
    CHECK_EQ(vkn_img_bind(a), 1); CHECK_EQ(vkn_img_bind(b), 1); CHECK_EQ(vkn_img_bind(a), 1);
    CHECK(a->mem == b->mem && a->mem_off != b->mem_off && b->mem_off % 4096 == 0);   // one chunk, sub-allocated
    CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.bound_live, 2); CHECK_EQ(s.chunks, 1); CHECK_EQ(s.chunk_bytes, 4ull << 20);
    // a big image (> half a chunk): its own allocation
    vkn_img_desc bigd = d2(256, 256, 1); vkn_img *big = vkn_img_create(&bigd, 3, NULL);   // 2 MB = half a chunk: still in the chunk
    vkn_img_desc hd = d2(512, 256, 1); vkn_img *huge = vkn_img_create(&hd, 4, NULL);      // 4 MB: dedicated
    CHECK(big && huge); CHECK_EQ(vkn_img_bind(big), 1); CHECK_EQ(vkn_img_bind(huge), 1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.dedicated, 1); CHECK_EQ(s.dedicated_bytes, need_of(512, 256, 1));
    // over the cap (16 MB): lazy with the reason
    vkn_img_desc od = d2(1024, 512, 1); vkn_img *over = vkn_img_create(&od, 5, NULL);
    CHECK_EQ(vkn_img_bind(over), 0); CHECK_EQ(over->lazy_reason, VKN_LAZY_CAP);
    vkn_heap_stats_get(&s); CHECK_EQ(s.lazy_cap, 1); CHECK_EQ(s.lazy_live, 1); CHECK(s.bound_bytes <= 16ull << 20);
    // a failed allocation: lazy (no memory), nothing left
    vkn_img_desc fd = d2(128, 128, 1); vkn_img *f = vkn_img_create(&fd, 6, NULL);
    mk_fail_alloc = 1;   // the chunk has room: no allocation needed -> binds
    CHECK_EQ(vkn_img_bind(f), 1); mk_fail_alloc = 0;
    vkn_img_desc gd = d2(300, 300, 1); vkn_img *g = vkn_img_create(&gd, 7, NULL);   // > half a chunk: dedicated allocation, which fails
    mk_fail_alloc = 1; CHECK_EQ(vkn_img_bind(g), 0); CHECK_EQ(g->lazy_reason, VKN_LAZY_NOMEM); mk_fail_alloc = 0;
    // views
    vkn_view_desc v = vd(VK_IMAGE_VIEW_TYPE_2D);
    VkImageView v1 = vkn_img_view(a, &v), v2 = vkn_img_view(a, &v);
    CHECK(v1 && v1 == v2);
    vkn_view_desc v3 = v; v3.base_level = 2; v3.levels = 100;   // clamped to 5 levels
    VkImageView v4 = vkn_img_view(a, &v3); CHECK(v4 && v4 != v1);
    vkn_view_desc vc = vd(VK_IMAGE_VIEW_TYPE_CUBE); CHECK(vkn_img_view(a, &vc) != VK_NULL_HANDLE);   // demoted to 2D (mock: no error)
    for (int i = 0; i < VKN_IMG_VIEWS + 4; i++) { vkn_view_desc x = v; x.swz.r = (VkComponentSwizzle)(i % 7); x.base_level = (uint32_t)(i / 7); vkn_img_view(b, &x); }   // [С4/1 fast30] the limit is VKN_IMG_VIEWS (32)
    vkn_heap_stats_get(&s); CHECK_EQ(s.views_full, 4); CHECK(b->nviews == VKN_IMG_VIEWS);
    // release: gone after the grace
    vkn_heap_set_grace_ms(0);
    vkn_img_release(a); vkn_img_release(b); vkn_img_release(big); vkn_img_release(huge); vkn_img_release(over); vkn_img_release(f); vkn_img_release(g);
    vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_live, 0); CHECK_EQ(s.imgs_pending, 7); CHECK_EQ(s.bound_bytes, 0); CHECK_EQ(s.need_bytes, 0);
    vkn_heap_collect(0);
    vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_pending, 0); CHECK_EQ(s.views_live, 0); CHECK_EQ(s.dedicated, 0);
    CHECK_EQ(mk_live(MK_IMAGE), img0); CHECK_EQ(mk_live(MK_VIEW), 1);   // the placeholder's
    CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);   // the first chunk of the type stays
    vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
    vkn_img *late = vkn_img_create(&d, 8, NULL); vkn_img_bind(late); vkn_img_release(late);
    vkn_heap_collect(0); vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_pending, 1);   // inside the grace
    vkn_heap_collect(1); vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_pending, 0);
}

// [5.5f.8] route B's frame core as the heap sees it (vkn_mtf.c is not in this link): the newest serial queued / finished
static _Atomic uint64_t g_mtf_q, g_mtf_fin = UINT64_MAX;
uint64_t vkn_mtf_queued(void) { return atomic_load(&g_mtf_q); }
uint64_t vkn_mtf_completed(void) { return atomic_load(&g_mtf_fin); }
static void test_fence(void) {
    vkn_heap_stats s0, s; vkn_heap_stats_get(&s0);
    const int img0 = mk_live(MK_IMAGE), e0 = mk_errors;
    vkn_img_desc d = d2(16, 16, 1);
    vkn_img *im = vkn_img_create(&d, 77, NULL); CHECK(im && vkn_img_bind(im) == 1); CHECK(vkn_img_view(im, &V2D) != VK_NULL_HANDLE);
    CHECK_EQ(mk_live(MK_IMAGE), img0 + 1);
    atomic_store(&g_mtf_q, 40); atomic_store(&g_mtf_fin, 39);   // a submit queued before the release still runs on the GPU
    vkn_heap_set_grace_ms(0);                                   // the virtual clock is past the grace at once
    vkn_img_release(im);
    vkn_heap_collect(0); vkn_heap_collect(0);
    vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_pending - s0.imgs_pending, 1); CHECK(s.imgs_held_gpu - s0.imgs_held_gpu >= 2); CHECK_EQ(mk_live(MK_IMAGE), img0 + 1);
    atomic_store(&g_mtf_q, 45);                                 // later submits do not matter
    atomic_store(&g_mtf_fin, 40);                               // its submit finished
    vkn_heap_collect(0);
    vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_pending - s0.imgs_pending, 0); CHECK_EQ(s.imgs_freed - s0.imgs_freed, 1); CHECK_EQ(mk_live(MK_IMAGE), img0);
    vkn_heap_collect(0); vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_freed - s0.imgs_freed, 1);   // exactly once
    CHECK_EQ(mk_errors, e0);
    atomic_store(&g_mtf_q, 0); atomic_store(&g_mtf_fin, UINT64_MAX);
    vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
}

// [5.5f.7 2.12] review 25 / 26
static void test_oom(void) {
    vkn_heap_set_grace_ms(0);
    vkn_heap_collect(1);
    vkn_heap_stats s0, s; vkn_heap_stats_get(&s0);
    const uint64_t mem0 = mk_live(MK_MEMORY);
    // 25: the first chunk of a memory type is made inside the bind; its range list fails -> lazy (no memory), nothing left
    vkn_img_desc d = d2(16, 16, 1);
    vkn_img *a = vkn_img_create(&d, 600, NULL); CHECK(a != NULL); if (!a) return;
    int refused = 0;
    for (uint64_t k = 1; k <= 3; k++) {
        fa_arm(k, 1); const int r = vkn_img_bind(a); const uint64_t nf = fa_failed(); fa_disarm();
        if (r) { if (!nf) break; continue; }   // (bound: k past the bind's allocations)
        refused++; CHECK(nf == 1); CHECK_EQ(a->lazy_reason, VKN_LAZY_NOMEM);
        vkn_heap_stats_get(&s); CHECK_EQ(s.chunks, s0.chunks); CHECK_EQ(mk_live(MK_MEMORY), mem0);
    }
    CHECK(refused >= 1);
    if (!a->bound) CHECK_EQ(vkn_img_bind(a), 1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.chunks, s0.chunks + 1); CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    // 26: a fragmented chunk (32 images of 8 KB in the 4 MB chunk, every fourth one released: 8 free ranges between taken ones), then every
    // allocation fails and the images between them go: each of 2, 6, 10, .. is a new free range with taken neighbours (the list must grow -
    // it used to realloc there and lose the range on a failure), then the rest (merges)
    enum { NI = 32 };
    vkn_img *im[NI];
    for (int i = 0; i < NI; i++) { vkn_img_desc e = d2(16, 16, 1); im[i] = vkn_img_create(&e, 700 + (uint64_t)i, NULL); CHECK(im[i] && vkn_img_bind(im[i]) == 1); }
    for (int i = 0; i < NI; i += 4) vkn_img_release(im[i]);
    vkn_heap_collect(0);
    fa_arm(1, 0);   // from now on no allocation succeeds
    for (int i = 2; i < NI; i += 4) vkn_img_release(im[i]);
    vkn_heap_collect(0);
    for (int i = 1; i < NI; i += 2) vkn_img_release(im[i]);
    vkn_img_release(a);
    vkn_heap_collect(0);
    const uint64_t nf = fa_failed(); fa_disarm();
    vkn_heap_stats_get(&s);
    CHECK_EQ(s.imgs_pending, 0); CHECK_EQ(s.bound_bytes, s0.bound_bytes); CHECK_EQ(s.chunk_used, 0);   // every range back
    CHECK_EQ(s.chunks, s0.chunks + 1);   // the first chunk of the type stays (as before)
    // the chunk is whole again: an image of the whole chunk's half fits without a new allocation
    vkn_img_desc big = d2(256, 256, 1); vkn_img *b = vkn_img_create(&big, 800, NULL);
    CHECK(b && vkn_img_bind(b) == 1); CHECK_EQ(mk_live(MK_MEMORY), mem0 + 1);
    if (b) vkn_img_release(b);
    vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.chunk_used, 0); CHECK_EQ(mk_live(MK_MEMORY), mem0);
    printf("oom: bind refused cleanly %d time(s); a fragmented chunk freed with every allocation failing (%llu failed): bytes used %llu\n", refused,
           (unsigned long long)nf, (unsigned long long)s.chunk_used);
    vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
}

static void test_samplers(void) {
    VkSamplerCreateInfo a; memset(&a, 0, sizeof a); a.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; a.magFilter = VK_FILTER_LINEAR; a.maxLod = 13;
    VkSamplerCreateInfo b = a; b.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const uint64_t s0 = mk_live(MK_SAMPLER);
    VkSampler x = vkn_sampler_get(&a), y = vkn_sampler_get(&a), z = vkn_sampler_get(&b);
    CHECK(x && x == y && z && z != x); CHECK_EQ(mk_live(MK_SAMPLER), s0 + 2);
    // [ghostfix] reduction mode pNext deduplication and pass-through
    VkSamplerReductionModeCreateInfo rmin = {.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .reductionMode = VK_SAMPLER_REDUCTION_MODE_MIN};
    VkSamplerReductionModeCreateInfo rmax = {.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .reductionMode = VK_SAMPLER_REDUCTION_MODE_MAX};
    VkSamplerCreateInfo amin = a; amin.pNext = &rmin;
    VkSamplerCreateInfo amax = a; amax.pNext = &rmax;
    VkSampler smin1 = vkn_sampler_get(&amin), smin2 = vkn_sampler_get(&amin), smax = vkn_sampler_get(&amax);
    CHECK(smin1 && smin1 == smin2 && smax && smin1 != x && smax != x && smax != smin1);
    { mk_obj *o0 = mk_obj_of((uint64_t)(uintptr_t)x), *o1 = mk_obj_of((uint64_t)(uintptr_t)smin1), *o2 = mk_obj_of((uint64_t)(uintptr_t)smax);
      CHECK(o0 && o0->sred == VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);
      CHECK(o1 && o1->sred == VK_SAMPLER_REDUCTION_MODE_MIN);
      CHECK(o2 && o2->sred == VK_SAMPLER_REDUCTION_MODE_MAX); }
    CHECK_EQ(mk_live(MK_SAMPLER), s0 + 4);
    CHECK(vkn_sampler_default() != VK_NULL_HANDLE);
    int refused = 0; for (int i = 0; i < 40; i++) { VkSamplerCreateInfo c = a; c.mipLodBias = (float)i; if (!vkn_sampler_get(&c)) refused++; }
    CHECK_EQ(refused, 40 - 1 - (32 - 5));   // cap 32: default + x + z + smin + smax already; bias 0 is x itself
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK_EQ(s.samplers, 32); CHECK_EQ(s.sampler_refused, refused);
}

static void test_heap(void) {
    const char *why = NULL;
    vkn_heap *h = vkn_heap_create(VKN_HEAP_TEX, 1000, 64, &why);   // capped at 64
    CHECK(h && !why); CHECK_EQ(vkn_heap_cap(h), 64);
    CHECK(vkn_heap_set(h) && vkn_heap_layout(h));
    vkn_img_desc d = d2(16, 16, 1); vkn_img *im = vkn_img_create(&d, 9, NULL); vkn_img_bind(im);
    VkImageView v = vkn_img_view(im, &V2D);
    CHECK_EQ(vkn_heap_put_view(h, 5, v), 0); CHECK_EQ(vkn_heap_put_view(h, 63, VK_NULL_HANDLE), 0);
    CHECK_EQ(vkn_heap_put_view(h, 64, v), -1); CHECK_EQ(vkn_heap_put_sampler(h, 1, VK_NULL_HANDLE), -1);   // out of range; wrong kind
    vkn_heap *s = vkn_heap_create(VKN_HEAP_SAMP, 32, 0, &why);
    CHECK(s && vkn_heap_cap(s) == 32); CHECK_EQ(vkn_heap_put_sampler(s, 31, VK_NULL_HANDLE), 0);
    mk_sampled_limit = 40; { vkn_dev *dv = (vkn_dev *)vkn_device(); vkGetPhysicalDeviceProperties(dv->phys, &dv->props); }   // (vkn_device keeps what it read first)
    vkn_heap *l = vkn_heap_create(VKN_HEAP_TEX, 100, 0, &why); CHECK(l && vkn_heap_cap(l) == 40);   // the device limit
    mk_sampled_limit = 0; { vkn_dev *dv = (vkn_dev *)vkn_device(); vkGetPhysicalDeviceProperties(dv->phys, &dv->props); }
    CHECK(vkn_heap_create(VKN_HEAP_TEX, 0, 0, &why) == NULL && why);
    vkn_heap_stats st; vkn_heap_stats_get(&st); CHECK_EQ(st.heaps, 3); CHECK_EQ(st.heap_out, 1);
    vkn_heap_destroy(h); vkn_heap_destroy(s); vkn_heap_destroy(l);
    vkn_img_release(im); vkn_heap_collect(1);
}

static void test_modules(void) {
    uint32_t spv[8] = {0x07230203u, 0x10000, 0, 8, 0, 0, 0, 0}, junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    VkShaderModule m = vkn_module_create(spv, 8);
    CHECK(m != VK_NULL_HANDLE); CHECK(vkn_module_create(junk, 8) == VK_NULL_HANDLE); CHECK(vkn_module_create(spv, 3) == VK_NULL_HANDLE);
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK_EQ(s.modules_live, 1); CHECK_EQ(s.module_bytes, 32); CHECK_EQ(s.modules_refused, 2);
    vkn_module_destroy(m); vkn_heap_stats_get(&s); CHECK_EQ(s.modules_live, 0);
}

static void *thr(void *arg) {
    const int t = (int)(intptr_t)arg;
    for (int i = 0; i < 200; i++) {
        vkn_img_desc d = d2(8u + (uint32_t)(i % 5) * 8, 8, 1);
        vkn_img *im = vkn_img_create(&d, (uint64_t)t << 32 | (uint64_t)i, NULL);
        if (!im) continue;
        if (i % 3) { vkn_img_bind(im); vkn_view_desc v = vd(VK_IMAGE_VIEW_TYPE_2D); v.swz.g = (VkComponentSwizzle)(i % 4); vkn_img_view(im, &v); vkn_img_view(im, &v); }
        vkn_img_release(im);
        if (!(i % 16)) vkn_heap_collect(0);
        VkSamplerCreateInfo c; memset(&c, 0, sizeof c); c.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; c.maxLod = (float)(i % 3); vkn_sampler_get(&c);
    }
    return NULL;
}
static void test_threads(void) {
    vkn_heap_set_grace_ms(0);
    pthread_t th[6]; for (int i = 0; i < 6; i++) pthread_create(&th[i], NULL, thr, (void *)(intptr_t)i);
    for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
    vkn_heap_collect(1);
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_live, 0); CHECK_EQ(s.imgs_pending, 0); CHECK_EQ(s.views_live, 0); CHECK_EQ(s.bound_bytes, 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_ALONGSIDE);
    mk_exec_xfer = 1;
    CHECK(vkn_heap_create(VKN_HEAP_TEX, 8, 0, NULL) == NULL);   // before init
    const vkn_heap_cfg cfg = {.mem_cap = 16ull << 20, .chunk_mb = 4, .uab = 0, .max_samplers = 32, .placeholder_clear = 1};
    CHECK_EQ(vkn_heap_init(&cfg), 0);
    CHECK_EQ(mk_live(MK_VIEW), 1); CHECK_EQ(mk_live(MK_SAMPLER), 1);
    test_formats();
    test_images();
    test_fence();   // [5.5f.8]
    test_oom();     // [5.5f.7]
    test_samplers();
    test_heap();
    test_modules();
    test_threads();
    vkn_heap_shutdown();
    // cap 0: every image lazy; update-after-bind heaps
    const vkn_heap_cfg c0 = {.mem_cap = 0, .uab = 1, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&c0), 0);
    vkn_img_desc d = d2(8, 8, 1); vkn_img *im = vkn_img_create(&d, 1, NULL);
    CHECK(im && vkn_img_bind(im) == 0 && im->lazy_reason == VKN_LAZY_CAP);
    vkn_heap *h = vkn_heap_create(VKN_HEAP_TEX, 50, 0, NULL); CHECK(h && vkn_heap_cap(h) == 50);
    vkn_heap_destroy(h); vkn_img_release(im);
    vkn_heap_shutdown();
    CHECK_EQ(mk_live(MK_IMAGE), 0); CHECK_EQ(mk_live(MK_VIEW), 0); CHECK_EQ(mk_live(MK_SAMPLER), 0); CHECK_EQ(mk_live(MK_DPOOL), 0); CHECK_EQ(mk_live(MK_DSL), 0);
    vkn_retire_all();
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("vkn_heap_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_heap_test: %d checks passed\n", g_checks);
    return 0;
}
