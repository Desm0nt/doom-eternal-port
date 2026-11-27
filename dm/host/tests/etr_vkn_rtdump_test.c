// [ETERNAL route B, ghost 27.11] Host test of dm/host/hle_etr_vkn_rtdump.c (DM_VK_NATIVE_DRAWDUMP_RT) with the real pass recorder
// (dm/gfx/vkn/vkn_rpass.c) on the mock Vulkan (validator on): off = no line, no picture; on = the window arms for the NEXT frame,
// only events touching a listed image make lines (pass begin with its load ops / area, remembered clear, a REPLACED remembered clear,
// image clear, pass end), draws into a listed set are wanted, the line budget holds; the picture before END_FRAME's first draw ends the
// open pass, blits + copies the listed image (validator: legal outside a pass, layouts back to rest), and 8 presents later writes the
// .ppm / _a.pgm pair (sizes checked); a second snapshot in the same window takes nothing.
// Ends with "etr_vkn_rtdump_test: N checks passed" (exit 0). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include "../hle.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../hle_etr_vkn_rec.h"
#include "../hle_etr_vkn_rtdump.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
// the recorder of the test: an etr_vkn_rec is the pass recorder itself here
static VkCommandBuffer g_cb;
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r) { return (vkn_rp_rec *)r; }
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { (void)r; return g_cb; }
void etr_vkn_rec_outside_pass(etr_vkn_rec *r) { vkn_rp_outside((vkn_rp_rec *)r); }

enum { NCTX = 13 };
static const char *const k_ctx[NCTX] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
enum { RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
static vkn_img *mkimg(VkFormat f, uint32_t w, uint32_t h, uint64_t tag) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = RT;
    vkn_img *im = vkn_img_create(&d, tag, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
static vkn_rp_rec *g_rec, *g_recs[13]; static uint64_t g_serial[2]; static uint32_t g_slot;
static uint32_t g_ctx = 11;
static void rec_begin(uint32_t ctx) {
    g_ctx = ctx; g_slot ^= 1; if (g_serial[g_slot]) vkn_mtf_wait(g_serial[g_slot], UINT64_MAX);
    g_cb = vkn_mtf_begin(ctx, g_slot); if (!g_recs[ctx]) g_recs[ctx] = vkn_rp_rec_new(ctx); g_rec = g_recs[ctx]; vkn_rp_rec_begin(g_rec, g_cb, g_slot);
}
static void rec_end(void) {
    vkn_rp_rec_close(g_rec); vkn_mtf_end(g_ctx); g_serial[g_slot] = vkn_mtf_queue(g_ctx); vkn_mtf_flush();
    CHECK(vkn_mtf_wait(g_serial[g_slot], UINT64_MAX)); g_rec = NULL;
}
static long fsize(const char *p) { struct stat st; return stat(p, &st) ? -1 : (long)st.st_size; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); (void)mk_live;
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1; mk_blit = 1;   // (the picture needs BLIT_SRC: every real GPU has it for these formats)
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    char dir[] = "/tmp/rtdumpXXXXXX"; CHECK(mkdtemp(dir) != NULL);
    vkn_img *a = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 36, 0x2c1), *b = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 36, 0x270), *o = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 36, 0x99);
    CHECK(a && b && o);
    const VkClearColorValue z = {{0, 0, 0, 0}};
    vkn_rp_att aa = {a, 0, 0, 0}, ao = {o, 0, 0, 0};
    // (1) off: nothing
    etr_vkn_rtdump_test_reset("0", dir);
    CHECK(!etr_vkn_rtdump_on());
    vkn_img_frame_set(10);
    rec_begin(11); vkn_rp_targets(g_rec, 1, &aa, NULL); vkn_rp_clear_color(g_rec, 0, &z, 0xf); CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0); rec_end();
    CHECK_EQ(etr_vkn_rtdump_lines(), 0);
    // (2) on: the first event arms the window for the next frame; nothing in this one
    etr_vkn_rtdump_test_reset("2c1,#270", dir);
    CHECK(etr_vkn_rtdump_on()); CHECK(etr_vkn_rtdump_listed(a)); CHECK(etr_vkn_rtdump_listed(b)); CHECK(!etr_vkn_rtdump_listed(o));
    rec_begin(11); vkn_rp_targets(g_rec, 1, &aa, NULL); vkn_rp_clear_color(g_rec, 0, &z, 0xf); CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0); rec_end();
    CHECK_EQ(etr_vkn_rtdump_lines(), 0);
    vkn_img_frame_set(11);   // the dumped frame
    rec_begin(11);
    vkn_rp_targets(g_rec, 1, &ao, NULL); vkn_rp_clear_color(g_rec, 0, &z, 0xf); CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0);   // not listed: no line
    CHECK_EQ(etr_vkn_rtdump_draw_want((etr_vkn_rec *)g_rec), 0);
    CHECK_EQ(etr_vkn_rtdump_lines(), 0);
    vkn_rp_targets(g_rec, 1, &aa, NULL);                                    // pass end of #99 (not listed)
    vkn_rp_scissor(g_rec, 0, 0, 8, 8); vkn_rp_clear_color(g_rec, 0, &z, 0xf);   // remembered (1 line)
    vkn_rp_scissor(g_rec, 16, 16, 8, 8); vkn_rp_clear_color(g_rec, 0, &z, 0xf); // replaced (1) + its clear-only pass begin / clear in it / end (3) + remembered (1)
    vkn_rp_scissor_reset(g_rec);
    CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0);                                 // begin (1) + the folded partial clear (1)
    CHECK_EQ(etr_vkn_rtdump_draw_want((etr_vkn_rec *)g_rec), 1);            // a draw line (1, counted by want)
    const uint64_t before = etr_vkn_rtdump_lines();
    CHECK_EQ(before, 9);
    rec_end();                                                               // end (1)
    CHECK_EQ(etr_vkn_rtdump_lines(), 10);
    // (3) the picture: END_FRAME, a pass open on another target, the snapshot ends it and copies #2c1 (seen this frame); #270 not seen
    rec_begin(12);
    vkn_rp_targets(g_rec, 1, &ao, NULL); CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0); CHECK(vkn_rp_is_open(g_rec));
    etr_vkn_rtdump_snapshot((etr_vkn_rec *)g_rec, 12);
    CHECK(!vkn_rp_is_open(g_rec));
    etr_vkn_rtdump_snapshot((etr_vkn_rec *)g_rec, 12);   // once a window
    CHECK_EQ(vkn_rp_inside(g_rec, NULL), 0);             // the draw's pass begins again
    rec_end();
    etr_vkn_rtdump_frame(12); CHECK_EQ(etr_vkn_rtdump_pictures(), 0);   // not yet (8 presents)
    etr_vkn_rtdump_frame(19); CHECK_EQ(etr_vkn_rtdump_pictures(), 1);
    char p[300];
    snprintf(p, sizeof p, "%s/vkn_ghost_1_2c1_64x36_f%d.ppm", dir, (int)VK_FORMAT_R8G8B8A8_UNORM); CHECK_EQ(fsize(p), 15 + 320 * 180 * 3); unlink(p);
    snprintf(p, sizeof p, "%s/vkn_ghost_1_2c1_64x36_f%d_a.pgm", dir, (int)VK_FORMAT_R8G8B8A8_UNORM); CHECK_EQ(fsize(p), 15 + 320 * 180); unlink(p);
    etr_vkn_rtdump_frame(30); CHECK_EQ(etr_vkn_rtdump_pictures(), 1);
    rmdir(dir);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    etr_vkn_rtdump_test_reset("0", dir);
    vkn_mtf_fini();
    if (g_fails) { printf("etr_vkn_rtdump_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_rtdump_test: %d checks passed\n", g_checks);
    return 0;
}
