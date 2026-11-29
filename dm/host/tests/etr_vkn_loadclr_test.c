// [ETERNAL route B, ghost6 29.11] Host test of dm/host/hle_etr_vkn_loadclr.c (DM_VK_NATIVE_LOADCLEAR) with the real pass recorder
// (dm/gfx/vkn/vkn_rpass.c) and frame queue (vkn_mtf.c) on the mock Vulkan (validator on): SetRenderTargets in scene contexts 5..11 marks
// colour targets, OPAQUE's first one gives the scene's size; no anchor = nothing; a new "load" anchor clears, in the prologue of the next
// submit (before the context buffers), exactly the marked colour images of the scene's size not written in the last 4 frames and in
// their resting layout (history / scene target), and NOT: the loading screen's GUI target (written last frame), a small marked image,
// a depth image, a marked image never used (no resting layout yet), an image of a non-scene context; layouts back to rest (validator);
// the cleared images are stamped (a second anchor right after clears nothing); the same anchor never fires twice; =0 never clears.
// [ghost6b] =1 wide: the first anchor is a baseline; then every GPU-written colour image written since the previous anchor (any size, a cube
// with all its layers, any context) except recent / depth / boot's; the readers watch counts texture bindings of cleared images and ends.
// Ends with "etr_vkn_loadclr_test: N checks passed" (exit 0). Build + run: work/ghost6_test.sh (or dm/host/tests/etr_vkn_test.sh).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include "../hle.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../hle_etr_vkn_loadclr.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
// the game side the module asks: the "load" anchor count and the texture registry's marked images
static long long g_anchor;
long long dm_anchor_get(int kind, int n) { return kind == 1 && n == 0 ? g_anchor : -1; }
static vkn_img *g_all[16]; static uint32_t g_nall;
uint32_t etr_vkn_tex_lclr_imgs(vkn_img **out, uint32_t cap, int wide) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_nall && n < cap; i++) if (__atomic_load_n(wide ? &g_all[i]->gpu_written : &g_all[i]->lclr, __ATOMIC_RELAXED)) out[n++] = g_all[i];
    return n;
}

enum { NCTX = 13 };
static const char *const k_ctx[NCTX] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
enum { RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
       DS = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
static vkn_img *mkimg2(VkFormat f, uint32_t w, uint32_t h, uint64_t tag, VkImageUsageFlags u, uint32_t layers, VkImageCreateFlags fl) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = w; d.h = h; d.d = 1; d.layers = layers; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = u; d.flags = fl;
    vkn_img *im = vkn_img_create(&d, tag, NULL);
    if (im) { vkn_img_bind(im); g_all[g_nall++] = im; }
    return im;
}
static vkn_img *mkimg(VkFormat f, uint32_t w, uint32_t h, uint64_t tag, VkImageUsageFlags u) { return mkimg2(f, w, h, tag, u, 1, 0); }
static VkCommandBuffer g_cb; static vkn_rp_rec *g_rec, *g_recs[NCTX]; static uint64_t g_serial[2]; static uint32_t g_slot, g_ctx;
static void rec_begin(uint32_t ctx) {
    g_ctx = ctx; g_slot ^= 1; if (g_serial[g_slot]) vkn_mtf_wait(g_serial[g_slot], UINT64_MAX);
    g_cb = vkn_mtf_begin(ctx, g_slot); if (!g_recs[ctx]) g_recs[ctx] = vkn_rp_rec_new(ctx); g_rec = g_recs[ctx]; vkn_rp_rec_begin(g_rec, g_cb, g_slot);
}
static void rec_end(void) {
    vkn_rp_rec_close(g_rec); vkn_mtf_end(g_ctx); g_serial[g_slot] = vkn_mtf_queue(g_ctx); vkn_mtf_flush();
    CHECK(vkn_mtf_wait(g_serial[g_slot], UINT64_MAX)); g_rec = NULL;
}
// a pass in context ctx on one colour (or depth) target that clears it - the target is written now (stamp) and in its resting layout
static void write_target(uint32_t ctx, vkn_img *c, vkn_img *d) {
    const VkClearColorValue z = {{0.5f, 0, 0, 1}};
    vkn_rp_att ca = {c, 0, 0, 0}, da = {d, 0, 0, 0};
    rec_begin(ctx); vkn_rp_targets(g_rec, c ? 1 : 0, c ? &ca : NULL, d ? &da : NULL);
    if (c) vkn_rp_clear_color(g_rec, 0, &z, 0xf); else vkn_rp_clear_ds(g_rec, 1, 1.0f, 0, 0);
    CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0); rec_end();
    if (c) { etr_vkn_loadclr_target(c, (int)ctx, 0); c->gpu_written = 1; }
    if (d) d->gpu_written = 1;   // what n_setrt does for the colour targets
}
static uint32_t clears_of(uint64_t from, VkImage img) {   // vkCmdClearColorImage on img in the log since from
    uint32_t n = 0;
    for (uint64_t s = from; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_CLEAR_COLOR_IMG && e->a[0] == MK_H(img)) n++; }
    return n;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); (void)mk_live;
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1;
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    const VkFormat F = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    vkn_img *gbuf = mkimg(F, 64, 36, 0x270, RT), *hist = mkimg(F, 64, 36, 0x1e16, RT), *hist2 = mkimg(F, 64, 36, 0x1e67, RT),
            *gui = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 36, 0x2c1, RT), *small = mkimg(F, 8, 8, 0x1a42, RT), *depth = mkimg(VK_FORMAT_D32_SFLOAT, 64, 36, 0x1768, DS),
            *unused = mkimg(F, 64, 36, 0x99, RT), *other = mkimg(F, 64, 36, 0x77, RT);
    CHECK(gbuf && hist && hist2 && gui && small && depth && unused && other);

    // (1) =0: marks nothing, never clears
    etr_vkn_loadclr_test_reset(0);
    vkn_img_frame_set(100);
    write_target(7, gbuf, NULL);
    CHECK_EQ(__atomic_load_n(&gbuf->lclr, __ATOMIC_RELAXED), 0); CHECK_EQ(etr_vkn_loadclr_stat("scene_w"), 0);
    g_anchor = 1; etr_vkn_loadclr_frame(2000); CHECK_EQ(etr_vkn_loadclr_stat("events"), 0);
    g_anchor = 0;

    // (2) =2 (the ghost6 rule, scene size): the menu frame writes the scene's targets (frame 100); the loading screen writes only its GUI target (frame 1999)
    etr_vkn_loadclr_test_reset(2);
    vkn_img_frame_set(100);
    write_target(7, gbuf, NULL); write_target(11, hist, NULL); write_target(11, hist2, NULL); write_target(11, small, NULL);
    write_target(5, NULL, depth); etr_vkn_loadclr_target(depth, 5, 0);   // (a depth image marked anyway: never cleared)
    etr_vkn_loadclr_target(unused, 10, 0);                                 // marked, never in a pass: no resting layout yet
    write_target(2, other, NULL);                                          // MVP_CULLING: not a scene context, not marked
    CHECK_EQ(__atomic_load_n(&gbuf->lclr, __ATOMIC_RELAXED), 1); CHECK_EQ(__atomic_load_n(&other->lclr, __ATOMIC_RELAXED), 0);
    CHECK_EQ(etr_vkn_loadclr_stat("scene_w"), 64); CHECK_EQ(etr_vkn_loadclr_stat("scene_h"), 36);
    vkn_img_frame_set(1998); write_target(11, gui, NULL);
    vkn_img_frame_set(1999);
    etr_vkn_loadclr_frame(1999); CHECK_EQ(etr_vkn_loadclr_stat("events"), 0);   // no anchor yet
    g_anchor = 1;   // LevelLoadCompleted
    const uint64_t s0 = mk_seq;
    etr_vkn_loadclr_frame(1999);
    CHECK_EQ(etr_vkn_loadclr_stat("events"), 1);
    CHECK_EQ(etr_vkn_loadclr_stat("cleared"), 3);    // #270, #1e16, #1e67
    CHECK_EQ(etr_vkn_loadclr_stat("recent"), 1);     // #2c1
    CHECK_EQ(etr_vkn_loadclr_stat("size"), 1);       // #1a42 8x8
    CHECK_EQ(etr_vkn_loadclr_stat("notready"), 1);   // #99
    CHECK_EQ(__atomic_load_n(&hist->last_write, __ATOMIC_RELAXED), 2000u);   // stamped by the clear
    // the next submit carries the prologue first: the clears are in the log after it
    vkn_img_frame_set(2000); write_target(9, NULL, depth);
    CHECK_EQ(clears_of(s0, gbuf->img), 1); CHECK_EQ(clears_of(s0, hist->img), 1); CHECK_EQ(clears_of(s0, hist2->img), 1);
    CHECK_EQ(clears_of(s0, gui->img), 0); CHECK_EQ(clears_of(s0, small->img), 0); CHECK_EQ(clears_of(s0, unused->img), 0); CHECK_EQ(clears_of(s0, other->img), 0);
    { uint64_t first = 0, firstctx = 0;   // the prologue's clear precedes the context buffer's commands
      for (uint64_t s = s0; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (!e) continue;
          if (!first && e->op == MK_E_CLEAR_COLOR_IMG && e->a[0] == MK_H(hist->img)) first = s + 1;
          if (!firstctx && e->op == MK_E_BEGIN_RP) firstctx = s + 1; }
      CHECK(first && firstctx && first < firstctx); }
    // (3) the same anchor never fires again; a second load right away finds the targets just written (by the clear)
    etr_vkn_loadclr_frame(2000); CHECK_EQ(etr_vkn_loadclr_stat("events"), 1);
    g_anchor = 2; etr_vkn_loadclr_frame(2001); CHECK_EQ(etr_vkn_loadclr_stat("events"), 2); CHECK_EQ(etr_vkn_loadclr_stat("cleared"), 3);
    // (4) a later load clears them again (2000 frames on)
    vkn_img_frame_set(3999); write_target(11, gui, NULL);   // the loading screen again
    vkn_img_frame_set(4000); g_anchor = 3; const uint64_t s1 = mk_seq; etr_vkn_loadclr_frame(4000);
    CHECK_EQ(etr_vkn_loadclr_stat("cleared"), 6);
    vkn_img_frame_set(4001); write_target(11, gui, NULL);
    CHECK_EQ(clears_of(s1, hist->img), 1); CHECK_EQ(clears_of(s1, gui->img), 0);
    // (5) =1 WIDE (ghost6b): any GPU-written colour image the previous map wrote - other sizes, a cube; not boot's, not depth, not recent
    etr_vkn_loadclr_test_reset(1);
    vkn_img *cube = mkimg2(F, 16, 16, 0x5c, RT, 6, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT), *lut = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 32, 32, 0x10, RT);
    CHECK(cube && lut);
    vkn_img_frame_set(4990); write_target(0, lut, NULL);                       // made at boot (MAIN)
    vkn_img_frame_set(5000); g_anchor = 4; etr_vkn_loadclr_frame(5000);       // boot -> shell: the baseline only
    CHECK_EQ(etr_vkn_loadclr_stat("events"), 1); CHECK_EQ(etr_vkn_loadclr_stat("cleared"), 0);
    vkn_img_frame_set(5100);                                                    // the menu
    write_target(7, gbuf, NULL); write_target(11, hist, NULL); write_target(11, small, NULL); write_target(2, other, NULL); write_target(9, cube, NULL);
    write_target(5, NULL, depth);
    vkn_img_frame_set(7000); write_target(11, gui, NULL);                      // the loading screen
    vkn_img_frame_set(7001); g_anchor = 5; const uint64_t s2 = mk_seq; etr_vkn_loadclr_frame(7001);
    CHECK_EQ(etr_vkn_loadclr_stat("events"), 2);
    CHECK_EQ(etr_vkn_loadclr_stat("cleared"), 5);   // #270, #1e16, #1a42 8x8, #77 (any context), the cube
    CHECK_EQ(etr_vkn_loadclr_stat("old"), 2);       // the boot LUT, #1e67 (last written by the clear of (4), before the shell load)
    CHECK_EQ(etr_vkn_loadclr_stat("recent"), 1);    // #2c1
    CHECK_EQ(etr_vkn_loadclr_stat("watch"), 1);
    vkn_img_frame_set(7002); write_target(11, gui, NULL);
    CHECK_EQ(clears_of(s2, cube->img), 1); CHECK_EQ(clears_of(s2, small->img), 1); CHECK_EQ(clears_of(s2, other->img), 1);
    CHECK_EQ(clears_of(s2, lut->img), 0); CHECK_EQ(clears_of(s2, hist2->img), 0); CHECK_EQ(clears_of(s2, gui->img), 0); CHECK_EQ(clears_of(s2, depth->img), 0);
    { const mk_ev *ce = NULL; for (uint64_t s = s2; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_CLEAR_COLOR_IMG && e->a[0] == MK_H(cube->img)) ce = e; }
      CHECK(ce && ce->r.layerCount == 6 && ce->r.levelCount == 1); }
    // the readers watch: the glass samples #1e16 twice, a dispatch samples #1a42; the LUT (not cleared) is not watched
    etr_vkn_loadclr_read(hist, 10, 0, 0xcb7e869856ee86afull); etr_vkn_loadclr_read(hist, 10, 0, 0xcb7e869856ee86afull);
    etr_vkn_loadclr_read(small, 9, 1, 0); etr_vkn_loadclr_read(lut, 10, 0, 1);
    CHECK_EQ(etr_vkn_loadclr_stat("reads"), 3);
    CHECK_EQ(etr_vkn_loadclr_reader(1, 0), 2); CHECK_EQ(etr_vkn_loadclr_reader(1, 3), 0xcb7e869856ee86afull); CHECK_EQ(etr_vkn_loadclr_reader(1, 2), 1u << 10);
    CHECK_EQ(etr_vkn_loadclr_reader(2, 1), 1);
    etr_vkn_loadclr_frame(7300); CHECK_EQ(etr_vkn_loadclr_stat("watch"), 1);
    etr_vkn_loadclr_frame(7601); CHECK_EQ(etr_vkn_loadclr_stat("watch"), 0);   // the report, the watch over
    etr_vkn_loadclr_read(hist, 10, 0, 7); CHECK_EQ(etr_vkn_loadclr_stat("reads"), 3);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("loadclr: events %llu cleared %llu recent %llu size %llu notready %llu\n", (unsigned long long)etr_vkn_loadclr_stat("events"), (unsigned long long)etr_vkn_loadclr_stat("cleared"),
           (unsigned long long)etr_vkn_loadclr_stat("recent"), (unsigned long long)etr_vkn_loadclr_stat("size"), (unsigned long long)etr_vkn_loadclr_stat("notready"));
    etr_vkn_loadclr_test_reset(0);
    vkn_mtf_fini();
    if (g_fails) { printf("etr_vkn_loadclr_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_loadclr_test: %d checks passed\n", g_checks);
    return 0;
}
