// [ETERNAL route B] [С4/1 fast28 26.11] Host test of the first-level fixes: dm/host/hle_etr_vkn_view.c (storage views by the SPIR-V declaration,
// shapes, the zero images of a shape), dm/host/hle_etr_vkn_fault.c (crumbs, the first-failure report, the GPU-written refill rule) and the
// device-lost latch of dm/gfx/vkn/vkn_mtf.c, plus vkn_rpass.c's 3D-target refusal / GPU-written mark, on the mock Vulkan.
//   rules    the translator's storage_int_view / dim_check matrix: R32ui declared on B10G11R11 (fast28's green froxels) -> R32_UINT;
//            formatless uint on RGBA8 / R8 / RGBA16F -> R32 / R8 / R32G32 UINT; R32ui declared on an 8-byte image -> kept (counted);
//            Rgba32ui on RGBA32F -> R32G32B32A32_UINT; a float declaration -> own; an int scalar on RGBA8 without a declaration -> R32 rule;
//            swizzle dropped for storage only; a 3D image under a 2D registered view + 3D binding -> 3D view; 3D <-> 2D mismatch -> NULL;
//            not mutable -> kept; DM_VK_NATIVE_VIEWFIX=0 -> unchanged;
//   spv      the declared formats of set-0 storage images (plain, array, a set-1 one ignored, a sampled image ignored);
//   bind     etr_vkn_view_bind over a stub of hle_etr_vkn_tex.c's etr_vkn_tex_id_view_desc: the derived view is a real R32_UINT 3D view
//            of the image; the zero image of a 3D shape (is_null, GENERAL-ready, cleared once); a stub without a description: the heap view;
//   rpass    a 3D image as a target is refused (no invalid 2D view of it), a 2D target is marked GPU-written; refills of a GPU-written
//            image: range / census refused, an object signal allowed; FAULTCHECK=0: nothing refused;
//   lost     vkn_mtf: a failing vkQueueSubmit (mock DEVICE_LOST) calls the hook once with the VkResult and the contexts it carried (the
//            report prints the crumbs), the latch drops the next submits and presents (no endless failing frames); FAULTCHECK without
//            bit 4: no latch.
// Ends with "etr_vkn_level_test: N checks passed" (exit 0). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <stdarg.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../hle_etr_vkn_view.h"
#include "../hle_etr_vkn_fault.h"
#include "../hle_etr_vkn_stale.h"   // [pic29]

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the presenter (counts calls: none must come after the latch) ----
static int g_presents;
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; g_presents++; return 0;
}
// ---- a stub of hle_etr_vkn_tex.c's accessor: id 5 = the 3D B10G11R11 froxel volume under a 2D registered view, id 6 = no description ----
static vkn_img *g_vol; static VkImageView g_vol_view; static vkn_view_desc g_vol_reg;
int etr_vkn_tex_id_view_desc(uint32_t id, VkImageView *v, VkImageUsageFlags *u, uint64_t *gen, vkn_img **img, vkn_view_desc *reg) {
    if (id == 5 || id == 6) { *v = g_vol_view; *u = g_vol->d.usage; *gen = 42; *img = g_vol; if (id == 5) { *reg = g_vol_reg; return 2; } return 1; }
    return 0;
}

static vkn_img *mkimg(VkImageType type, VkFormat f, uint32_t w, uint32_t h, uint32_t d, VkImageUsageFlags u, VkImageCreateFlags fl) {
    vkn_img_desc x; memset(&x, 0, sizeof x);
    x.type = type; x.format = f; x.w = w; x.h = h; x.d = d; x.layers = 1; x.levels = 1; x.samples = VK_SAMPLE_COUNT_1_BIT; x.usage = u; x.flags = fl;
    vkn_img *im = vkn_img_create(&x, (uint64_t)w * 1000 + h, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
static vkn_img_desc idesc(VkImageType t, VkFormat f, int mut) {
    vkn_img_desc d; memset(&d, 0, sizeof d); d.type = t; d.format = f; d.w = d.h = 16; d.d = t == VK_IMAGE_TYPE_3D ? 8 : 1; d.layers = 1; d.levels = 1;
    d.flags = mut ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0; return d;
}
static vkn_view_desc vdesc(VkImageViewType t, VkFormat f) { vkn_view_desc v; memset(&v, 0, sizeof v); v.type = t; v.format = f; v.levels = 1; v.layers = 1; v.aspect = VK_IMAGE_ASPECT_COLOR_BIT; return v; }
// binding flags: bit 31 reflected shape, dim bits 8..10 (1 2D, 2 3D), scalar bits 16..17 (1 uint, 2 sint), bits 0..1 formatless write / read
static uint32_t fl(unsigned dim, unsigned scalar, unsigned fmtless) { return 0x80000000u | dim << 8 | scalar << 16 | fmtless; }

// ================================================================================================================ rules
static void test_rules(void) {
    unsetenv("DM_VK_NATIVE_VIEWFIX"); etr_vkn_view_test_reset();
    CHECK_EQ(etr_vkn_view_level(), 7);
    etr_vkn_need n; vkn_view_desc o;
    // fast28's froxels: 4b251970f0dd0f51 binding 47, R32ui (SPIR-V 33) 3D on B10G11R11 3D
    vkn_img_desc vol = idesc(VK_IMAGE_TYPE_3D, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1);
    vkn_view_desc reg = vdesc(VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    etr_vkn_need_of(fl(2, 1, 0), 1, 33, &n);
    CHECK(n.storage && n.has_dim && n.dim == 2 && n.scalar == 1 && !n.formatless && n.declared == 33);
    CHECK_EQ(etr_vkn_view_pick(&vol, &reg, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32_UINT); CHECK_EQ(o.type, VK_IMAGE_VIEW_TYPE_3D);
    CHECK_EQ(etr_vkn_view_stat("exact"), 1);
    // the same image, binding 35 (Unknown, formatless write, float): own format
    etr_vkn_need_of(fl(2, 0, 1), 1, 0, &n);
    CHECK_EQ(etr_vkn_view_pick(&vol, &reg, &n, &o), ETR_VP_SAME); CHECK_EQ(o.format, VK_FORMAT_B10G11R11_UFLOAT_PACK32); CHECK_EQ(etr_vkn_view_stat("own"), 1);
    // a 2D registered view of the 3D image (the engine's view names another target): a 3D view (dim_check force_target 2)
    vkn_view_desc reg2 = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    etr_vkn_need_of(fl(2, 1, 0), 1, 33, &n);
    CHECK_EQ(etr_vkn_view_pick(&vol, &reg2, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.type, VK_IMAGE_VIEW_TYPE_3D); CHECK_EQ(o.format, VK_FORMAT_R32_UINT); CHECK_EQ(etr_vkn_view_stat("force3d"), 1);
    // formatless integer read / write (fl3 scal1, the VRS masks): the integer view of the texel size
    vkn_img_desc rgba = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 1); vkn_view_desc rr = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM);
    etr_vkn_need_of(fl(1, 1, 3), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &rr, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32_UINT);
    vkn_img_desc r8 = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R8_UNORM, 1); vkn_view_desc r8v = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8_UNORM);
    CHECK_EQ(etr_vkn_view_pick(&r8, &r8v, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R8_UINT);
    vkn_img_desc h16 = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, 1); vkn_view_desc h16v = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT);
    CHECK_EQ(etr_vkn_view_pick(&h16, &h16v, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32G32_UINT);
    etr_vkn_need_of(fl(1, 2, 2), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &rr, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32_SINT);
    CHECK_EQ(etr_vkn_view_stat("formatless_int"), 4);
    // an integer image keeps its own view under a formatless integer access
    vkn_img_desc u32 = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R32_UINT, 1); vkn_view_desc u32v = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R32_UINT);
    etr_vkn_need_of(fl(1, 1, 3), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&u32, &u32v, &n, &o), ETR_VP_SAME);
    // R32ui declared on an 8-byte image: no compatible view, kept (the R32 rule needs 4 bytes: nothing)
    etr_vkn_need_of(fl(1, 1, 0), 1, 33, &n); CHECK_EQ(etr_vkn_view_pick(&h16, &h16v, &n, &o), ETR_VP_SAME); CHECK_EQ(o.format, VK_FORMAT_R16G16B16A16_SFLOAT); CHECK_EQ(etr_vkn_view_stat("size"), 1);
    // Rgba32ui (30) on RGBA32F
    vkn_img_desc f32 = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R32G32B32A32_SFLOAT, 1); vkn_view_desc f32v = vdesc(VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R32G32B32A32_SFLOAT);
    etr_vkn_need_of(fl(1, 1, 0), 1, 30, &n); CHECK_EQ(etr_vkn_view_pick(&f32, &f32v, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32G32B32A32_UINT);
    // R32ui on R32ui: nothing to change; a float declaration (Rgba16f = 2) on RGBA16F: own
    etr_vkn_need_of(fl(1, 1, 0), 1, 33, &n); CHECK_EQ(etr_vkn_view_pick(&u32, &u32v, &n, &o), ETR_VP_SAME);
    etr_vkn_need_of(fl(1, 0, 0), 1, 2, &n); CHECK_EQ(etr_vkn_view_pick(&h16, &h16v, &n, &o), ETR_VP_SAME);
    // an integer scalar without a declaration on RGBA8: the old R32 rule
    etr_vkn_need_of(fl(1, 1, 0), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &rr, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_R32_UINT); CHECK_EQ(etr_vkn_view_stat("r32"), 1);
    // not mutable: kept, counted
    vkn_img_desc imm = idesc(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 0);
    CHECK_EQ(etr_vkn_view_pick(&imm, &rr, &n, &o), ETR_VP_SAME); CHECK_EQ(etr_vkn_view_stat("nofeat"), 1);
    // the swizzle: dropped for storage, kept for sampling
    vkn_view_desc sw = rr; sw.swz.r = VK_COMPONENT_SWIZZLE_B; sw.swz.b = VK_COMPONENT_SWIZZLE_R;
    etr_vkn_need_of(fl(1, 0, 1), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &sw, &n, &o), ETR_VP_CHANGED); CHECK(o.swz.r == VK_COMPONENT_SWIZZLE_IDENTITY && o.swz.b == VK_COMPONENT_SWIZZLE_IDENTITY);
    etr_vkn_need_of(fl(1, 0, 0), 0, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &sw, &n, &o), ETR_VP_SAME); CHECK(o.swz.r == VK_COMPONENT_SWIZZLE_B);
    // shapes: 0201c738d3d5d31d samples RGBA8 2D textures at 3D samplers -> the zero image of a 3D shape; a 3D image at a 2D binding -> NULL too
    etr_vkn_need_of(fl(2, 0, 0) | 2u << 20, 0, 0, &n); CHECK_EQ(etr_vkn_view_pick(&rgba, &rr, &n, &o), ETR_VP_NULL); CHECK_EQ(etr_vkn_view_stat("null_sampled"), 1);
    etr_vkn_need_of(fl(1, 0, 1), 1, 0, &n); CHECK_EQ(etr_vkn_view_pick(&vol, &reg, &n, &o), ETR_VP_NULL); CHECK_EQ(etr_vkn_view_stat("null_storage"), 1);
    // a buffer dim (5) or no reflected shape: no shape rule
    etr_vkn_need_of(0x80000000u | 5u << 8, 0, 0, &n); CHECK_EQ(etr_vkn_view_pick(&vol, &reg, &n, &o), ETR_VP_SAME);
    etr_vkn_need_of(2u << 8, 0, 0, &n); CHECK(!n.has_dim); CHECK_EQ(etr_vkn_view_pick(&rgba, &rr, &n, &o), ETR_VP_SAME);
    // DM_VK_NATIVE_VIEWFIX=0: the fast28 views; =2: shapes only
    setenv("DM_VK_NATIVE_VIEWFIX", "0", 1); etr_vkn_view_test_reset();
    etr_vkn_need_of(fl(2, 1, 0), 1, 33, &n); CHECK_EQ(etr_vkn_view_pick(&vol, &reg2, &n, &o), ETR_VP_SAME); CHECK_EQ(o.format, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    setenv("DM_VK_NATIVE_VIEWFIX", "2", 1); etr_vkn_view_test_reset();
    CHECK_EQ(etr_vkn_view_pick(&vol, &reg2, &n, &o), ETR_VP_CHANGED); CHECK_EQ(o.format, VK_FORMAT_B10G11R11_UFLOAT_PACK32); CHECK_EQ(o.type, VK_IMAGE_VIEW_TYPE_3D);
    unsetenv("DM_VK_NATIVE_VIEWFIX"); etr_vkn_view_test_reset();
    // helpers
    unsigned b = 0; CHECK_EQ(etr_vkn_view_spirv_format(33, &b), VK_FORMAT_R32_UINT); CHECK_EQ(b, 4); CHECK_EQ(etr_vkn_view_spirv_format(8, &b), VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    CHECK_EQ(etr_vkn_view_spirv_format(30, &b), VK_FORMAT_R32G32B32A32_UINT); CHECK_EQ(b, 16); CHECK_EQ(etr_vkn_view_spirv_format(0, &b), VK_FORMAT_UNDEFINED); CHECK_EQ(etr_vkn_view_spirv_format(99, &b), VK_FORMAT_UNDEFINED);
    CHECK_EQ(etr_vkn_view_fmt_bytes(VK_FORMAT_B10G11R11_UFLOAT_PACK32), 4); CHECK_EQ(etr_vkn_view_fmt_bytes(VK_FORMAT_BC1_RGB_UNORM_BLOCK), 0);
    CHECK_EQ(etr_vkn_view_fmt_int(VK_FORMAT_R32_SINT), 2); CHECK_EQ(etr_vkn_view_fmt_int(VK_FORMAT_R8G8B8A8_UNORM), 0);
}

// ================================================================================================================ spv
static uint32_t g_w[256]; static size_t g_nw;
static void op(int n, ...) { va_list a; va_start(a, n); for (int i = 0; i < n; i++) g_w[g_nw++] = va_arg(a, uint32_t); va_end(a); }
static void test_spv(void) {
    g_nw = 0; op(5, 0x07230203u, 0x10000u, 0u, 100u, 0u);
    // decorations: %60 binding 47 set 0 (R32ui 3D), %70 binding 53 set 0 (array of R32ui 2D), %80 binding 11 set 1, %90 binding 23 set 0 (sampled image)
    op(4, 4u << 16 | 71, 60u, 33u, 47u); op(4, 4u << 16 | 71, 60u, 34u, 0u);
    op(4, 4u << 16 | 71, 70u, 33u, 53u); op(4, 4u << 16 | 71, 70u, 34u, 0u);
    op(4, 4u << 16 | 71, 80u, 33u, 11u); op(4, 4u << 16 | 71, 80u, 34u, 1u);
    op(4, 4u << 16 | 71, 90u, 33u, 23u); op(4, 4u << 16 | 71, 90u, 34u, 0u);
    op(4, 4u << 16 | 21, 61u, 32u, 0u);                                          // OpTypeInt 32 unsigned
    op(9, 9u << 16 | 25, 62u, 61u, 2u, 0u, 0u, 0u, 2u, 33u);                       // OpTypeImage 3D, sampled 2, R32ui
    op(9, 9u << 16 | 25, 72u, 61u, 1u, 0u, 0u, 0u, 2u, 33u);                       // 2D R32ui
    op(9, 9u << 16 | 25, 92u, 61u, 1u, 0u, 0u, 0u, 1u, 0u);                        // a sampled image (Sampled 1)
    op(4, 4u << 16 | 43, 74u, 61u, 4u);                                            // OpConstant 4
    op(4, 4u << 16 | 28, 73u, 72u, 74u);                                           // OpTypeArray %72 4
    op(4, 4u << 16 | 32, 63u, 0u, 62u); op(4, 4u << 16 | 32, 75u, 0u, 73u); op(4, 4u << 16 | 32, 93u, 0u, 92u);
    op(4, 4u << 16 | 59, 63u, 60u, 0u); op(4, 4u << 16 | 59, 75u, 70u, 0u); op(4, 4u << 16 | 59, 63u, 80u, 0u); op(4, 4u << 16 | 59, 93u, 90u, 0u);
    uint32_t b[8]; uint8_t f[8];
    const int n = etr_vkn_view_spv_formats(g_w, g_nw, b, f, 8);
    CHECK_EQ(n, 2);
    int s47 = 0, s53 = 0; for (int i = 0; i < n; i++) { if (b[i] == 47 && f[i] == 33) s47 = 1; if (b[i] == 53 && f[i] == 33) s53 = 1; }
    CHECK(s47 && s53);
    CHECK_EQ(etr_vkn_view_spv_formats(g_w, g_nw, b, f, 1), 1);   // capped
    g_w[0] = 0; CHECK_EQ(etr_vkn_view_spv_formats(g_w, g_nw, b, f, 8), 0);   // not SPIR-V
}

// ================================================================================================================ bind / null images
static void test_bind(void) {
    etr_vkn_view_test_reset();
    g_vol = mkimg(VK_IMAGE_TYPE_3D, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 32, 16, 8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    CHECK(g_vol && g_vol->bound);
    g_vol_reg = vdesc(VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_B10G11R11_UFLOAT_PACK32); g_vol_view = vkn_img_view(g_vol, &g_vol_reg); CHECK(g_vol_view != VK_NULL_HANDLE);
    etr_vkn_need n; VkImageView v; VkImageUsageFlags u; uint64_t gen; vkn_img *im; int isn;
    etr_vkn_need_of(fl(2, 1, 0), 1, 33, &n);
    CHECK_EQ(etr_vkn_view_bind(5, &n, &v, &u, &gen, &im, &isn), 1);
    CHECK(v && v != g_vol_view && im == g_vol && !isn && gen == 42);
    const mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)v);
    CHECK(o && o->vci.format == VK_FORMAT_R32_UINT && o->vci.viewType == VK_IMAGE_VIEW_TYPE_3D && o->vci.image == g_vol->img);
    VkImageView v2; CHECK_EQ(etr_vkn_view_bind(5, &n, &v2, &u, &gen, &im, &isn), 1); CHECK(v2 == v);   // cached on the image
    // a float formatless write: the heap's own view
    etr_vkn_need_of(fl(2, 0, 1), 1, 0, &n); CHECK_EQ(etr_vkn_view_bind(5, &n, &v, &u, &gen, &im, &isn), 1); CHECK(v == g_vol_view);
    // no description: the heap view as fast28
    etr_vkn_need_of(fl(2, 1, 0), 1, 33, &n); CHECK_EQ(etr_vkn_view_bind(6, &n, &v, &u, &gen, &im, &isn), 1); CHECK(v == g_vol_view);
    // unknown id: none
    CHECK_EQ(etr_vkn_view_bind(9, &n, &v, &u, &gen, &im, &isn), 0); CHECK(!v);
    // a 2D binding of the 3D image: the zero image of a 2D shape (cleared once into GENERAL), and its 3D twin for a 3D binding
    etr_vkn_need_of(fl(1, 1, 0), 1, 33, &n);
    CHECK_EQ(etr_vkn_view_bind(5, &n, &v, &u, &gen, &im, &isn), 1); CHECK(isn && v && !im && (u & VK_IMAGE_USAGE_STORAGE_BIT));
    o = mk_obj_of((uint64_t)(uintptr_t)v); CHECK(o && o->vci.format == VK_FORMAT_R32_UINT && o->vci.viewType == VK_IMAGE_VIEW_TYPE_2D);
    const mk_obj *oi = o ? mk_obj_of((uint64_t)(uintptr_t)o->vci.image) : NULL; CHECK(oi && oi->gpu_layout == VK_IMAGE_LAYOUT_GENERAL);
    etr_vkn_need n3; etr_vkn_need_of(fl(2, 0, 0), 0, 0, &n3);
    const VkImageView z3 = etr_vkn_view_null(&n3); o = mk_obj_of((uint64_t)(uintptr_t)z3); CHECK(o && o->vci.viewType == VK_IMAGE_VIEW_TYPE_3D && o->vci.format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(etr_vkn_view_null(&n3) == z3);   // made once
    etr_vkn_view_census();
    CHECK_EQ(mk_errors, 0);
}

// ================================================================================================================ rpass / refills
static void test_rpass(void) {
    unsetenv("DM_VK_NATIVE_FAULTCHECK"); etr_vkn_fault_test_reset();
    CHECK_EQ(etr_vkn_faultcheck(), 7);
    vkn_img *rt = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0);
    CHECK(rt && rt->bound && !rt->gpu_written);
    vkn_rp_rec *r = vkn_rp_rec_new(0);
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBuffer cb = vkn_mtf_begin(0, 0); CHECK(cb != VK_NULL_HANDLE); (void)bi;
    vkn_rp_rec_begin(r, cb, 0);
    vkn_rp_att a = {rt, 0, 0, 0}; vkn_rp_targets(r, 1, &a, NULL);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0); CHECK(rt->gpu_written);
    vkn_rp_outside(r);
    vkn_rp_att a3 = {g_vol, 0, 0, 0}; vkn_rp_targets(r, 1, &a3, NULL);
    CHECK_EQ(vkn_rp_inside(r, NULL), -1);   // a 3D target: refused, no invalid view
    vkn_rp_rec_close(r);
    CHECK_EQ(vkn_mtf_end(0), 0); CHECK(vkn_mtf_queue(0) > 0); CHECK_EQ(vkn_mtf_flush(), 0);
    // refills
    CHECK_EQ(etr_vkn_fault_refill_refused(rt, 1), 1); CHECK_EQ(etr_vkn_fault_refill_refused(rt, 0), 0); CHECK_EQ(etr_vkn_fault_stat("refused"), 1); CHECK_EQ(etr_vkn_fault_stat("allowed"), 1);
    vkn_img *fresh = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 8, 8, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0);
    CHECK_EQ(etr_vkn_fault_refill_refused(fresh, 1), 0);
    etr_vkn_fault_mark_written(fresh); CHECK(fresh->gpu_written); CHECK_EQ(etr_vkn_fault_stat("written"), 1);
    setenv("DM_VK_NATIVE_FAULTCHECK", "5", 1); etr_vkn_fault_test_reset();
    CHECK_EQ(etr_vkn_fault_refill_refused(rt, 1), 0);   // bit 2 off: allowed
    unsetenv("DM_VK_NATIVE_FAULTCHECK"); etr_vkn_fault_test_reset();
    vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX);
    CHECK_EQ(mk_errors, 0);
}

// ================================================================================================================ lost
static int g_hook_calls; static int g_hook_res; static uint32_t g_hook_mask;
static void count_hook(int r, uint32_t m, int what) { g_hook_calls++; g_hook_res = r; g_hook_mask = m; (void)what; etr_vkn_fault_report(r, m, what); }
static int frame_of(int ctxs) {   // contexts 0..ctxs-1 begin, end, queue; one flush
    for (int c = 0; c < ctxs; c++) { VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, 1); if (!cb) return -1; vkn_mtf_end((uint32_t)c); vkn_mtf_queue((uint32_t)c); }
    return vkn_mtf_flush();
}
static void test_lost(void) {
    etr_vkn_fault_test_reset();
    // crumbs of the recordings the failing submit carries
    etr_vkn_fault_dispatch(0, 11, 0x4b251970f0dd0f51ull, 0, 20, 12, 64); etr_vkn_fault_dispatch(0, 11, 0x13ab4a6da7444a9bull, 1, 0, 0, 0);
    etr_vkn_fault_draw(1, 12, 0x0201c738d3d5d31dull, 1, 0); etr_vkn_fault_draw(0, 11, 0x760d24bb78ae4283ull, 0, 36);
    CHECK_EQ(etr_vkn_fault_stat("ctx_draws_0"), 1);
    etr_vkn_fault_dispatch(0, 13, 0x1111ull, 0, 1, 1, 1);   // a new recording: the old one becomes "previous"
    CHECK_EQ(etr_vkn_fault_stat("ctx_draws_0"), 0);
    vkn_mtf_set_fail_hook(count_hook, 1);
    vkn_mtf_stats s0; vkn_mtf_stats_get(&s0);
    mk_fail_submit = 1;
    frame_of(2);
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK_EQ(g_hook_calls, 1); CHECK_EQ(g_hook_res, VK_ERROR_DEVICE_LOST); CHECK_EQ(g_hook_mask, 0x3u);
    CHECK_EQ(s.submit_fail - s0.submit_fail, 1); CHECK_EQ(s.submit_lost - s0.submit_lost, 1); CHECK_EQ(s.last_fail, VK_ERROR_DEVICE_LOST); CHECK_EQ(s.lost, 1); CHECK(vkn_mtf_lost());
    CHECK_EQ(etr_vkn_fault_stat("reports"), 1);
    // the next frame: recorded, nothing submitted, waits return, the present sleeps a frame instead of the presenter
    const uint64_t subs = s.submits;
    frame_of(2);
    vkn_mtf_stats_get(&s);
    CHECK_EQ(s.submits, subs); CHECK(s.lost_submits_dropped >= 1); CHECK_EQ(g_hook_calls, 1);
    CHECK_EQ(vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX), 1);
    const int p0 = g_presents;
    CHECK_EQ(vkn_mtf_present(g_vol->img, g_vol->d.format, 32, 16, 1, 1, VK_IMAGE_LAYOUT_GENERAL, NULL, 1), 0);
    vkn_mtf_stats_get(&s); CHECK_EQ(s.lost_presents_dropped, 1); CHECK_EQ(g_presents, p0);
    etr_vkn_fault_census();
}

static void run(void (*fn)(void), const char *name) { const int c0 = g_checks, f0 = g_fails; fn(); printf("%s: %d checks, %d failed\n", name, g_checks - c0, g_fails - f0); }
// ================================================================================================================ [pic29] stale sampled images
// The lobby ghost hunt: a render target written by a pass in frame 10 and sampled in frame 200 by POST_PROCESS_GUI is listed (red);
// written again (a pass, a remembered clear) - no longer stale; an image never GPU-written (a filled texture) never counts.
static void test_stale(void) {
    etr_vkn_stale_test_reset(1, 120);
    vkn_img *rt = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 64, 32, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0);
    vkn_img *tex = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0);
    CHECK(rt && tex);
    vkn_rp_rec *r = vkn_rp_rec_new(11);
    etr_vkn_stale_frame(10);
    VkCommandBuffer cb = vkn_mtf_begin(0, 0); CHECK(cb != VK_NULL_HANDLE);
    vkn_rp_rec_begin(r, cb, 0);
    vkn_rp_att a = {rt, 0, 0, 0}; vkn_rp_targets(r, 1, &a, NULL);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0);
    vkn_rp_outside(r);
    CHECK_EQ(rt->last_write, 11u);   // frame 10 + 1
    CHECK_EQ(tex->last_write, 0u);
    etr_vkn_stale_frame(100);
    CHECK_EQ(etr_vkn_stale_sampled(rt, 7, 11, 0), 0);    // 90 frames: not yet
    CHECK_EQ(etr_vkn_stale_sampled(tex, 8, 11, 0), 0);   // never GPU-written
    etr_vkn_stale_frame(200);
    CHECK_EQ(etr_vkn_stale_sampled(rt, 7, 11, 0), 1);
    CHECK_EQ(etr_vkn_stale_sampled(rt, 7, 12, 1), 1);
    CHECK_EQ(etr_vkn_stale_sampled(tex, 8, 11, 0), 0);
    CHECK_EQ(etr_vkn_stale_stat("draws"), 1); CHECK_EQ(etr_vkn_stale_stat("disp"), 1); CHECK_EQ(etr_vkn_stale_stat("images"), 1);
    CHECK_EQ(etr_vkn_stale_stat("ctxs0"), (1 << 11) | (1 << 12));
    etr_vkn_stale_census();
    // a remembered clear (no draw) writes it again: not stale
    vkn_rp_targets(r, 0, NULL, NULL);
    vkn_rp_targets(r, 1, &a, NULL);
    const VkClearColorValue z = {{0, 0, 0, 0}}; vkn_rp_clear_color(r, 0, &z, 0xf);
    vkn_rp_outside(r);   // no pass took it: an image clear
    CHECK_EQ(rt->last_write, 201u);
    CHECK_EQ(etr_vkn_stale_sampled(rt, 7, 11, 0), 0);
    // [fast31] who wrote it: the pass of context 11 (the remembered clear above ran as an image clear of context 11)
    CHECK_EQ(rt->wctx, 12); CHECK_EQ(rt->wkind, VKN_WK_CLEAR);
    // [fast31] carried stale content: a target a stale read drew into, sampled within 4 frames, is counted; later not
    vkn_img *car = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0);
    car->taint = vkn_img_frame() + 1; etr_vkn_stale_sampled(car, 9, 7, 0); CHECK_EQ(etr_vkn_stale_stat("carried"), 1); CHECK_EQ(etr_vkn_stale_stat("carried_imgs"), 1);
    etr_vkn_stale_frame(vkn_img_frame() + 10); etr_vkn_stale_sampled(car, 9, 7, 0); CHECK_EQ(etr_vkn_stale_stat("carried"), 1);
    etr_vkn_stale_census();
    // a storage bind stamps (vkn_img_stamp, as the draw / compute resolve do)
    etr_vkn_stale_frame(500); vkn_img_stamp(tex); CHECK_EQ(tex->last_write, 501u);
    // off: nothing counted
    etr_vkn_stale_test_reset(0, 120);
    etr_vkn_stale_frame(2000);
    CHECK_EQ(etr_vkn_stale_sampled(rt, 7, 11, 0), 0); CHECK_EQ(etr_vkn_stale_stat("draws"), 0);
    // a full table: counted, not listed
    etr_vkn_stale_test_reset(1, 1);
    vkn_img *many[20];
    for (int i = 0; i < 20; i++) { many[i] = mkimg(VK_IMAGE_TYPE_2D, VK_FORMAT_R8_UNORM, 4, 4, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 0);
        many[i]->gpu_written = 1; many[i]->last_write = 1; CHECK_EQ(etr_vkn_stale_sampled(many[i], (uint32_t)i, 9, 1), 1); }
    CHECK_EQ(etr_vkn_stale_stat("images"), 16); CHECK_EQ(etr_vkn_stale_stat("full"), 4); CHECK_EQ(etr_vkn_stale_stat("disp"), 20);
    etr_vkn_stale_census();
    vkn_rp_rec_close(r);
    CHECK_EQ(vkn_mtf_end(0), 0); CHECK_EQ(vkn_mtf_flush(), 0);
    vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX);
    etr_vkn_stale_test_reset(0, 120);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1;
    static const char *const names[2] = {"MAIN", "VIEW_MAIN"}; static const char *const kinds[2] = {"BeginRecording", "EndRecording"}; static const uint8_t kf[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = 2, .ctx_name = names, .nkind = 2, .kind_name = kinds, .kind_flags = kf};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = 2, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 64ull << 20, .chunk_mb = 8, .max_samplers = 8, .placeholder_clear = 1};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    run(test_rules, "rules");
    run(test_spv, "spv");
    run(test_bind, "bind");
    run(test_rpass, "rpass");
    run(test_lost, "lost");
    run(test_stale, "stale");   // [pic29]
    if (g_fails) { printf("etr_vkn_level_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_level_test: %d checks passed\n", g_checks);
    return 0;
}
