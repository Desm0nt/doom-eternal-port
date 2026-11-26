// [ETERNAL route B] [С4/1 fast28 26.11] The view a shader binding needs: storage formats by the SPIR-V declaration, shapes by the reflected
// Dim, the zero images of a shape. The rules and why: hle_etr_vkn_view.h. Users: hle_etr_vkn_comp.c (compute bindings, source 10), hle_etr_vkn_draw.c
// (graphics bindings, sources 7 / 9 / 10), hle_etr_vkn_tex.c (heap views: 3D for a 3D image, RGBX alpha).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "hle_etr_vkn_view.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
// hle_etr_vkn_tex.c: the id's heap view, its image and the description it was made from: 2 = all, 1 = the view only (weak: tests without the texture module)
int etr_vkn_tex_id_view_desc(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img, vkn_view_desc *reg) __attribute__((weak));
int etr_vkn_tex_id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img) __attribute__((weak));

static int g_level = -1;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_view_install(void) {
    pthread_mutex_lock(&g_mu);
    if (g_level < 0) {
        g_level = env_int("DM_VK_NATIVE_VIEWFIX", ETR_VF_ALL) & ETR_VF_ALL;
        LOG("[vkn] views [С4/1 fast28]: DM_VK_NATIVE_VIEWFIX=%d (bit 1 storage images in the format the SPIR-V declares + identity swizzle - R32ui on R11G11B10F was the green "
            "world, KB SH-08: %s; bit 2 the shader's shape, 3D: %s; bit 4 RGBX alpha one: %s) - the old path's storage_int_view / dim_check", g_level,
            g_level & ETR_VF_STORAGE ? "on" : "OFF", g_level & ETR_VF_SHAPE ? "on" : "OFF", g_level & ETR_VF_RGBX ? "on" : "OFF");
    }
    pthread_mutex_unlock(&g_mu);
}
int etr_vkn_view_level(void) { if (__atomic_load_n(&g_level, __ATOMIC_ACQUIRE) < 0) etr_vkn_view_install(); return __atomic_load_n(&g_level, __ATOMIC_ACQUIRE); }

// ---------------------------------------------------------------- counters
enum { C_OWN, C_EXACT, C_FMLINT, C_R32, C_SIZE, C_NOFEAT, C_SWZ, C_3D, C_NULL_ST, C_NULL_SA, C_OTHER, C_REFUSED, C_NULL_FAIL, C_HEAP3D, C_RGBX, C_N };
static const char *const k_cn[C_N] = {"own", "exact", "formatless_int", "r32", "size", "nofeat", "swz", "force3d", "null_storage", "null_sampled", "other", "refused",
                                      "null_fail", "heap3d", "rgbx"};
static _Atomic uint64_t c[C_N]; static uint64_t g_told_total;
uint64_t etr_vkn_view_stat(const char *name) { for (int i = 0; i < C_N; i++) if (!strcmp(name, k_cn[i])) return atomic_load(&c[i]); return ~0ull; }
void etr_vkn_view_note_heap(int forced3d, int rgbx) { if (forced3d) atomic_fetch_add_explicit(&c[C_HEAP3D], 1, RLX); if (rgbx) atomic_fetch_add_explicit(&c[C_RGBX], 1, RLX); }
// the first distinct (class, own, want) pairs: one line each
enum { TOLD = 32 };
static struct { int cls; VkFormat own, want; uint8_t decl, dim; } g_told[TOLD]; static int g_ntold;
static void tell(int cls, VkFormat own, VkFormat want, const etr_vkn_need *n) {
    pthread_mutex_lock(&g_mu);
    int seen = 0; for (int i = 0; i < g_ntold && !seen; i++) seen = g_told[i].cls == cls && g_told[i].own == own && g_told[i].want == want && g_told[i].decl == n->declared && g_told[i].dim == n->dim;
    const int say = !seen && g_ntold < TOLD;
    if (say) { g_told[g_ntold].cls = cls; g_told[g_ntold].own = own; g_told[g_ntold].want = want; g_told[g_ntold].decl = n->declared; g_told[g_ntold].dim = n->dim; g_ntold++; }
    pthread_mutex_unlock(&g_mu);
    if (!say) return;
    static const char *const what[C_N] = {"", "declared format: view", "formatless integer read / write: integer view", "integer scalar on a 4-byte image: R32 view",
                                          "declared format of another texel size: NO compatible view, kept", "the wanted format has no storage feature / the image is not mutable: kept"};
    LOG("%s[vkn] views: storage image (%s scalar, SPIR-V format %u, dim %u) on view format %d: %s %d", cls == C_SIZE || cls == C_NOFEAT ? RED : "", n->scalar == 1 ? "uint" : n->scalar == 2 ? "sint" : "float",
        n->declared, n->dim, (int)own, cls < C_N && cls <= C_NOFEAT ? what[cls] : "?", (int)want);
}

// ---------------------------------------------------------------- formats
void etr_vkn_need_of(uint32_t flags, int storage, uint32_t declared, etr_vkn_need *n) {
    memset(n, 0, sizeof *n);
    n->storage = (uint8_t)(storage != 0); n->has_dim = (uint8_t)(flags >> 31); n->dim = (uint8_t)((flags >> 8) & 7); n->arrayed = (uint8_t)((flags >> 12) & 1);
    n->scalar = (uint8_t)((flags >> 16) & 3); n->formatless = (uint8_t)(storage ? flags & 3 : 0); n->declared = (uint8_t)(declared < 256 ? declared : 0);
}
VkFormat etr_vkn_view_spirv_format(uint32_t f, unsigned *bytes) {   // xbg_game.cpp spirv_image_format / _bytes
    static const VkFormat t[42] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM,
        VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        VK_FORMAT_R16G16_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R16_UNORM, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R8G8_SNORM,
        VK_FORMAT_R16_SNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R32G32B32A32_SINT, VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R16G16_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R8_SINT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R8G8B8A8_UINT,
        VK_FORMAT_R32_UINT, VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_R32G32_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R8_UINT, VK_FORMAT_R64_UINT, VK_FORMAT_R64_SINT};
    static const uint8_t b[42] = {0, 16, 8, 4, 4, 4, 8, 4, 4, 2, 8, 4, 4, 2, 2, 1, 8, 4, 2, 2, 1, 16, 8, 4, 4, 8, 4, 2, 2, 1, 16, 8, 4, 4, 4, 8, 4, 2, 2, 1, 8, 8};
    if (bytes) *bytes = f < 42 ? b[f] : 0;
    return f < 42 ? t[f] : VK_FORMAT_UNDEFINED;
}
unsigned etr_vkn_view_fmt_bytes(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R8_SRGB: return 1;
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM:
        case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16:
        case VK_FORMAT_R5G5B5A1_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16: case VK_FORMAT_R4G4B4A4_UNORM_PACK16: case VK_FORMAT_B4G4R4A4_UNORM_PACK16: return 2;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: case VK_FORMAT_R16G16_UNORM:
        case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT:
        case VK_FORMAT_R32_SFLOAT: return 4;
        case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT: return 8;
        case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
        default: return 0;
    }
}
int etr_vkn_view_fmt_int(VkFormat f) {   // xbg_game.cpp vk_format_is_integer (+ which kind)
    switch (f) {
        case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32A32_UINT: return 1;
        case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32A32_SINT: return 2;
        default: return 0;
    }
}
static VkFormat int_of(unsigned bytes, int sint) {
    switch (bytes) {
        case 1: return sint ? VK_FORMAT_R8_SINT : VK_FORMAT_R8_UINT;
        case 2: return sint ? VK_FORMAT_R16_SINT : VK_FORMAT_R16_UINT;
        case 4: return sint ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT;
        case 8: return sint ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT;
        case 16: return sint ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;
        default: return VK_FORMAT_UNDEFINED;
    }
}
// OpDecorate Binding / DescriptorSet, OpTypePointer, OpTypeArray / RuntimeArray, OpTypeImage (Sampled 2), UniformConstant OpVariable
int etr_vkn_view_spv_formats(const uint32_t *w, size_t n, uint32_t *bind, uint8_t *fmt, int cap) {
    if (!w || n < 5 || w[0] != 0x07230203u || cap <= 0) return 0;
    const uint32_t bound = w[3]; if (!bound || bound > (1u << 22)) return 0;
    uint32_t *binding = calloc(bound, 4), *set = calloc(bound, 4), *ptr = calloc(bound, 4), *elem = calloc(bound, 4), *img = calloc(bound, 4);
    uint8_t *has = calloc(bound, 1);   // 1 binding, 2 set (non-zero), 4 image, 8 variable
    int k = 0;
    if (!binding || !set || !ptr || !elem || !img || !has) goto out;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        if (op == 71 && wc >= 4 && w[i + 1] < bound) { if (w[i + 2] == 33) { binding[w[i + 1]] = w[i + 3]; has[w[i + 1]] |= 1; } else if (w[i + 2] == 34 && w[i + 3]) has[w[i + 1]] |= 2; }
        else if (op == 32 && wc >= 4 && w[i + 1] < bound) ptr[w[i + 1]] = w[i + 3];
        else if ((op == 28 || op == 29) && wc >= 3 && w[i + 1] < bound) elem[w[i + 1]] = w[i + 2];
        else if (op == 25 && wc >= 9 && w[i + 1] < bound && w[i + 7] == 2) { img[w[i + 1]] = w[i + 8]; has[w[i + 1]] |= 4; }
        i += wc;
    }
    for (size_t i = 5; i < n && k < cap;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        if (op == 59 && wc >= 4 && w[i + 3] == 0 && w[i + 1] < bound && w[i + 2] < bound) {   // a UniformConstant variable
            const uint32_t v = w[i + 2]; uint32_t t = ptr[w[i + 1]];
            for (int d = 0; d < 4 && t && t < bound && elem[t]; d++) t = elem[t];
            if (t && t < bound && (has[t] & 4) && (has[v] & 1) && !(has[v] & 2)) { bind[k] = binding[v]; fmt[k] = (uint8_t)(img[t] < 256 ? img[t] : 0); k++; }
        }
        i += wc;
    }
out:
    free(binding); free(set); free(ptr); free(elem); free(img); free(has);
    return k;
}

// ---------------------------------------------------------------- the rule
static int swz_identity(const VkComponentMapping *m) {
    return (m->r == VK_COMPONENT_SWIZZLE_IDENTITY || m->r == VK_COMPONENT_SWIZZLE_R) && (m->g == VK_COMPONENT_SWIZZLE_IDENTITY || m->g == VK_COMPONENT_SWIZZLE_G) &&
           (m->b == VK_COMPONENT_SWIZZLE_IDENTITY || m->b == VK_COMPONENT_SWIZZLE_B) && (m->a == VK_COMPONENT_SWIZZLE_IDENTITY || m->a == VK_COMPONENT_SWIZZLE_A);
}
int etr_vkn_view_pick(const vkn_img_desc *img, const vkn_view_desc *reg, const etr_vkn_need *n, vkn_view_desc *out) {
    *out = *reg;
    const int lv = etr_vkn_view_level();
    if (!lv || !img || !n) return ETR_VP_SAME;
    int changed = 0;
    if ((lv & ETR_VF_SHAPE) && n->has_dim && n->dim != 5) {   // xbg_game.cpp dim_check
        const int want3 = n->dim == 2, is3 = img->type == VK_IMAGE_TYPE_3D;
        if (want3 != is3) { atomic_fetch_add_explicit(&c[n->storage ? C_NULL_ST : C_NULL_SA], 1, RLX); return ETR_VP_NULL; }
        if (is3 && out->type != VK_IMAGE_VIEW_TYPE_3D) { out->type = VK_IMAGE_VIEW_TYPE_3D; out->base_layer = 0; out->layers = 1; changed = 1; atomic_fetch_add_explicit(&c[C_3D], 1, RLX); }
        else if (!is3) {
            const int cube = out->type == VK_IMAGE_VIEW_TYPE_CUBE || out->type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
            if ((n->dim == 3) != cube) atomic_fetch_add_explicit(&c[C_OTHER], 1, RLX);   // (2D against cube: only counted, as the translator)
        }
    }
    if (n->storage && (lv & ETR_VF_STORAGE)) {   // xbg_game.cpp storage_int_view
        if (!swz_identity(&out->swz)) { memset(&out->swz, 0, sizeof out->swz); changed = 1; atomic_fetch_add_explicit(&c[C_SWZ], 1, RLX); }
        out->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        const VkFormat own = out->format != VK_FORMAT_UNDEFINED ? out->format : img->format;
        const unsigned bpp = etr_vkn_view_fmt_bytes(own);
        VkFormat want = VK_FORMAT_UNDEFINED; int cls = C_OWN;
        if (n->formatless && (n->scalar == 1 || n->scalar == 2)) {
            if (bpp && !etr_vkn_view_fmt_int(own)) { want = int_of(bpp, n->scalar == 2); cls = C_FMLINT; }
        } else {
            int exact = 0;
            if (n->declared && n->scalar) {
                unsigned wb = 0; const VkFormat w = etr_vkn_view_spirv_format(n->declared, &wb);
                if (w != VK_FORMAT_UNDEFINED && wb == bpp) { exact = 1; if (w != own) { want = w; cls = C_EXACT; } }
                else { atomic_fetch_add_explicit(&c[C_SIZE], 1, RLX); tell(C_SIZE, own, w, n); }
            }
            if (!exact && want == VK_FORMAT_UNDEFINED && n->scalar && bpp == 4 && own != VK_FORMAT_R32_UINT && own != VK_FORMAT_R32_SINT) {
                want = n->scalar == 2 ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT; cls = C_R32;
            }
        }
        if (want != VK_FORMAT_UNDEFINED) {
            if ((want != img->format && !(img->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) || !(vkn_fmt_features(want) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
                atomic_fetch_add_explicit(&c[C_NOFEAT], 1, RLX); tell(C_NOFEAT, own, want, n);
            } else { out->format = want; changed = 1; atomic_fetch_add_explicit(&c[cls], 1, RLX); tell(cls, own, want, n); }
        } else atomic_fetch_add_explicit(&c[C_OWN], 1, RLX);
    }
    return changed ? ETR_VP_CHANGED : ETR_VP_SAME;
}

// ---------------------------------------------------------------- the zero images of a shape (made once each: one-shot clear to GENERAL)
enum { NULLS = 16 };
static struct { VkImageViewType type; VkFormat fmt; vkn_img *im; VkImageView v; int state; } g_null[NULLS]; static int g_nnull;
static pthread_mutex_t g_null_mu = PTHREAD_MUTEX_INITIALIZER;
static VkImageView null_make(VkImageViewType type, VkFormat f) {   // under g_null_mu
    const int is3 = type == VK_IMAGE_VIEW_TYPE_3D;
    const vkn_img_desc d = {.type = is3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = f, .w = 1, .h = 1, .d = 1, .layers = 1, .levels = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    const char *why = NULL; vkn_img *im = vkn_img_create(&d, 0x4e554c4c, &why);
    if (!im) return VK_NULL_HANDLE;
    if (!vkn_img_bind(im)) { vkn_img_release(im); return VK_NULL_HANDLE; }
    const vkn_view_desc vd = {.type = type, .format = f, .levels = 1, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkImageView v = vkn_img_view(im, &vd);
    VkCommandBuffer cb = v ? vkn_once_begin() : VK_NULL_HANDLE;
    if (!cb) { vkn_img_release(im); return VK_NULL_HANDLE; }
    const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img, .subresourceRange = r};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    const VkClearColorValue zero = {{0, 0, 0, 0}};
    vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &r);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT; b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    if (vkn_once_end(cb)) { vkn_img_release(im); return VK_NULL_HANDLE; }
    g_null[g_nnull].im = im;
    return v;
}
VkImageView etr_vkn_view_null(const etr_vkn_need *n) {
    const VkImageViewType type = n->dim == 2 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    VkFormat f = n->scalar == 1 ? VK_FORMAT_R32_UINT : n->scalar == 2 ? VK_FORMAT_R32_SINT : VK_FORMAT_R8G8B8A8_UNORM;
    if (n->storage && n->declared) {   // a typed storage image: the declared format where the device stores it
        const VkFormat w = etr_vkn_view_spirv_format(n->declared, NULL);
        if (w != VK_FORMAT_UNDEFINED && (vkn_fmt_features(w) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) f = w;
    }
    pthread_mutex_lock(&g_null_mu);
    VkImageView v = VK_NULL_HANDLE; int i = 0;
    for (; i < g_nnull; i++) if (g_null[i].type == type && g_null[i].fmt == f) break;
    if (i < g_nnull) v = g_null[i].state == 1 ? g_null[i].v : VK_NULL_HANDLE;
    else if (g_nnull < NULLS) {
        g_null[g_nnull].type = type; g_null[g_nnull].fmt = f;
        v = null_make(type, f);
        g_null[g_nnull].v = v; g_null[g_nnull].state = v ? 1 : 2; g_nnull++;
        if (!v) LOG(RED "[vkn] views: the zero image of shape %s format %d refused: such bindings keep the registered view", type == VK_IMAGE_VIEW_TYPE_3D ? "3D" : "2D", (int)f);
    }
    pthread_mutex_unlock(&g_null_mu);
    if (!v) atomic_fetch_add_explicit(&c[C_NULL_FAIL], 1, RLX);
    return v;
}

// ---------------------------------------------------------------- the binding
int etr_vkn_view_bind(uint32_t id, const etr_vkn_need *n, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, int *is_null) {
    *is_null = 0; *v = VK_NULL_HANDLE; *img = NULL;
    vkn_view_desc reg; int have = 0, ok = 0;
    if (etr_vkn_tex_id_view_desc) { ok = etr_vkn_tex_id_view_desc(id, v, u, gen, img, &reg); have = ok == 2 && *img; }
    else if (etr_vkn_tex_id_view) ok = etr_vkn_tex_id_view(id, v, u, gen, img);
    if (!ok || !*v) { *v = VK_NULL_HANDLE; return 0; }
    if (!have || !etr_vkn_view_level()) return 1;
    vkn_view_desc out;
    const int p = etr_vkn_view_pick(&(*img)->d, &reg, n, &out);
    if (p == ETR_VP_NULL) {
        const VkImageView nv = etr_vkn_view_null(n);
        if (nv) { *v = nv; *img = NULL; *gen = 0; *u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT; *is_null = 1; }
        return 1;
    }
    if (p == ETR_VP_CHANGED) {
        const VkImageView nv = vkn_img_view(*img, &out);
        if (nv) *v = nv; else atomic_fetch_add_explicit(&c[C_REFUSED], 1, RLX);
    }
    return 1;
}

// ---------------------------------------------------------------- census
void etr_vkn_view_census(void) {
    if (etr_vkn_view_level() < 0) return;
    uint64_t v[C_N], tot = 0; for (int i = 0; i < C_N; i++) { v[i] = atomic_load(&c[i]); tot += v[i]; }
    if (tot == g_told_total) return;
    g_told_total = tot;
    const int red = v[C_SIZE] || v[C_NOFEAT] || v[C_REFUSED] || v[C_NULL_FAIL];
    LOG("%s[vkn] views [С4/1 fast28] (DM_VK_NATIVE_VIEWFIX=%d) since start: storage image binds by format class: own format %llu, exact declared %llu, integer view of a formatless "
        "integer access %llu, R32 rule %llu, declared format of another texel size kept %llu, no storage feature / immutable kept %llu; swizzle dropped %llu; shapes: 3D view "
        "forced %llu, zero image of the shader's shape storage %llu / sampled %llu (refused %llu), cube / 2D mismatch kept %llu; views refused %llu; heap views: 3D forced %llu, "
        "RGBX alpha one %llu", red ? RED : "", etr_vkn_view_level(), (unsigned long long)v[C_OWN], (unsigned long long)v[C_EXACT], (unsigned long long)v[C_FMLINT],
        (unsigned long long)v[C_R32], (unsigned long long)v[C_SIZE], (unsigned long long)v[C_NOFEAT], (unsigned long long)v[C_SWZ], (unsigned long long)v[C_3D],
        (unsigned long long)v[C_NULL_ST], (unsigned long long)v[C_NULL_SA], (unsigned long long)v[C_NULL_FAIL], (unsigned long long)v[C_OTHER], (unsigned long long)v[C_REFUSED],
        (unsigned long long)v[C_HEAP3D], (unsigned long long)v[C_RGBX]);
}
void etr_vkn_view_test_reset(void) {
    pthread_mutex_lock(&g_mu); g_level = -1; g_ntold = 0; g_told_total = 0; pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < C_N; i++) atomic_store(&c[i], 0);
    pthread_mutex_lock(&g_null_mu); memset(g_null, 0, sizeof g_null); g_nnull = 0; pthread_mutex_unlock(&g_null_mu);
}
#endif
