// [ETERNAL route B, roadmap 5.7 2.12] Host test of the driver side of DM_VK_NATIVE_TAALITE (dm/host/hle_etr_vkn_taalite.c with its SPIR-V
// side, the compute form of hle_etr_vkn_post_spv.c and the real core: vkn_rpass.c, vkn_heap.c, vkn_mtf.c) on the mock Vulkan's journal +
// validator (layouts, pass pairing, commands inside / outside a pass, the bound sets against the pipeline's layout):
//   swap      =1: a key of ours with a fitting binding table -> our words (the old freed), counted once (not again for a rebuilt
//             program); a table that does not fit / a key not ours / a pass masked off -> the bundle's words stay (counted); =0 nothing;
//             =2 the words stay and ours come beside them
//   =2        a program registers its verify form (a compute pipeline of our module on the program's bindings + a storage image);
//             a draw: the dispatch into a scratch image outside any pass, the draw as recorded, the comparison after it (push
//             constants: the kind, the channels); the results read three frames later into the census (largest, mean, over 1 / 4
//             steps, NaN); every reason a draw is not compared; a verify whose draw never came back
//   threads   two threads register programs while a third records (TSan)
// Ends with "etr_vkn_taalite_drv_test: N checks, 0 failed" (exit 0). Build + run: etr_vkn_taalite_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../../gfx/vkn/vkn_pso.h"
#include "../hle_etr_vkn_taalite.h"
#include "../hle_etr_vkn_taalite_spv.h"
#include "../hle_etr_vkn_post_spv.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
void vkn_dev_model_hook(vkn_dev *d) { d->feat.shaderStorageImageExtendedFormats = VK_TRUE; }
static int g_comp_resets;
void etr_vkn_comp_new_recording(int ctx) { (void)ctx; g_comp_resets++; }

enum { NCTX = 2, RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
static const char *const k_ctx[NCTX] = {"POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
static vkn_img *mkimg(VkFormat f, uint32_t w, uint32_t h, uint64_t id) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = RT;
    if (f == VK_FORMAT_D16_UNORM) d.usage = (d.usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    vkn_img *im = vkn_img_create(&d, id, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
// the bundles' binding tables (xbg_shader_binding: binding, type, count, bytes, source, slot, sampler slot, flags), as the packs hold them
static const uint32_t k_taa_binds[10][8] = {
    {4, 6, 1, 1392, 1, 0, 0xffffffffu, 0}, {10, 1, 1, 0, 9, 0x30009, 0x50396, 0x80200000u}, {16, 1, 1, 0, 9, 0x30009, 0x5033f, 0x80200000u},
    {22, 1, 1, 0, 9, 0x503fd, 0x50396, 0x80200000u}, {28, 1, 1, 0, 9, 0x30008, 0x50396, 0x80200000u}, {34, 1, 1, 0, 9, 0x503f6, 0x50396, 0x80200000u},
    {40, 1, 1, 0, 9, 0x3000a, 0x50384, 0x80200000u}, {46, 6, 1, 65536, 2, 2, 0xffffffffu, 0}, {52, 6, 1, 65536, 4, 0, 0xffffffffu, 0}, {58, 6, 1, 65536, 2, 0, 0xffffffffu, 0}};
static const uint32_t k_up_binds[5][8] = {
    {4, 6, 1, 1392, 1, 0, 0xffffffffu, 0}, {10, 1, 1, 0, 9, 0x30010, 0x50384, 0x80200000u}, {16, 1, 1, 0, 9, 0x30011, 0x50396, 0x80200000u},
    {22, 6, 1, 65536, 2, 0, 0xffffffffu, 0}, {28, 6, 1, 65536, 4, 0, 0xffffffffu, 0}};
// the program set as the draw path makes it from the table: blocks dynamic, textures combined
static VkDescriptorSetLayoutBinding g_lb[2][10]; static uint32_t g_nlb[2];
static void layouts(void) {
    for (uint32_t i = 0; i < 10; i++) g_lb[0][i] = (VkDescriptorSetLayoutBinding){k_taa_binds[i][0], k_taa_binds[i][1] == 6 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    for (uint32_t i = 0; i < 5; i++) g_lb[1][i] = (VkDescriptorSetLayoutBinding){k_up_binds[i][0], k_up_binds[i][1] == 6 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    g_nlb[0] = 10; g_nlb[1] = 5;
}
static VkDescriptorPool g_pool; static vkn_block g_ubo; static vkn_img *g_src; static int g_set_fail, g_set_kind;
static int set_cb(void *u, VkDescriptorSetLayout l, VkDescriptorSet *set, uint32_t *ndyn, uint32_t *dyn) {
    (void)u;
    if (g_set_fail) return -1;
    const vkn_dev *d = vkn_device();
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_pool, .descriptorSetCount = 1, .pSetLayouts = &l};
    if (vkAllocateDescriptorSets(d->dev, &ai, set)) return -1;
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = g_src->d.format, .levels = 1, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkDescriptorBufferInfo bb = {g_ubo.buf, g_ubo.off, 64};
    const VkDescriptorImageInfo ii = {vkn_sampler_default(), vkn_img_view(g_src, &vd), vkn_rp_rest(g_src)};
    VkWriteDescriptorSet w[10]; uint32_t n = 0, nd = 0;
    for (uint32_t i = 0; i < g_nlb[g_set_kind]; i++) {
        const VkDescriptorSetLayoutBinding *b = &g_lb[g_set_kind][i];
        w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = b->binding, .descriptorCount = 1, .descriptorType = b->descriptorType,
                                        .pBufferInfo = b->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ? &bb : NULL, .pImageInfo = b->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? &ii : NULL};
        if (b->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) dyn[nd++] = 256;
    }
    vkUpdateDescriptorSets(d->dev, n, w, 0, NULL);
    *ndyn = nd;
    return 0;
}
static int prog(const void *p, int kind, int other, int push) {
    size_t n = 0; const uint32_t *w = etr_vkn_taalite_words(kind, &n);
    const etr_vkn_post_prog pp = {.prog = p, .fs_key = etr_vkn_taalite_key(kind), .vs_key = 0x7777, .fs = w, .nfs = n, .lb = g_lb[kind], .nlb = g_nlb[kind], .other_stages = other, .fs_push = push, .vs_inputs = 1};
    return etr_vkn_taalite_program(&pp);
}
static const float k_full[3][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
static etr_vkn_post_draw mkdraw(vkn_rp_rec *rp, VkCommandBuffer cb, const void *p, uint32_t w, uint32_t h, int ctx) {
    etr_vkn_post_draw d; memset(&d, 0, sizeof d);
    d.ctx = ctx; d.rp = rp; d.cb = cb; d.prog = p; d.tri_list = 1; d.count = 3;
    d.vp[2] = (float)w; d.vp[3] = (float)h; d.sc[2] = (int32_t)w; d.sc[3] = (int32_t)h; d.ever = 3;
    d.state_word = 0; d.tri_ok = 1; memcpy(d.tri, k_full, sizeof k_full);
    d.set = set_cb;
    return d;
}
static uint32_t count_ev(uint64_t from, int op) { uint32_t n = 0; for (uint64_t s = from; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == op) n++; } return n; }
static const mk_ev *last_ev(uint64_t from, int op) { const mk_ev *r = NULL; for (uint64_t s = from; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == op) r = e; } return r; }

static vkn_rp_rec *g_rec[NCTX]; static uint64_t g_serial[NCTX][2]; static int g_frame;
static VkCommandBuffer g_cbs[NCTX];
static void frame_begin(void) {
    const uint32_t slot = (uint32_t)g_frame & 1;
    for (int c = 0; c < NCTX; c++) {
        if (g_serial[c][slot]) CHECK(vkn_mtf_wait(g_serial[c][slot], UINT64_MAX));
        g_cbs[c] = vkn_mtf_begin((uint32_t)c, slot); CHECK(g_cbs[c] != VK_NULL_HANDLE);
        vkn_rp_rec_begin(g_rec[c], g_cbs[c], slot);
    }
}
static void frame_end(void) {
    const uint32_t slot = (uint32_t)g_frame & 1;
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); CHECK_EQ(vkn_mtf_end((uint32_t)c), 0); g_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
    const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    vkn_frame_end(); g_frame++; vkn_img_frame_set((uint32_t)g_frame);
}
static void switches(const char *mode, const char *mask) {
    if (mode) setenv("DM_VK_NATIVE_TAALITE", mode, 1); else unsetenv("DM_VK_NATIVE_TAALITE");
    if (mask) setenv("DM_VK_NATIVE_TAALITE_MASK", mask, 1); else unsetenv("DM_VK_NATIVE_TAALITE_MASK");
    etr_vkn_taalite_test_reset();
}
static int P1, P2, P3, P4;   // program identities (addresses)

static uint32_t *words_of(size_t n, uint32_t tag) { uint32_t *w = malloc(n * 4); for (size_t i = 0; i < n; i++) w[i] = tag + (uint32_t)i; return w; }
static void test_swap(void) {
    switches(NULL, NULL);
    CHECK_EQ(etr_vkn_taalite_mode(), 1);
    size_t nt = 0, nu = 0; const uint32_t *ot = etr_vkn_taalite_words(ETR_TL_TAA, &nt), *ou = etr_vkn_taalite_words(ETR_TL_UP, &nu);
    uint32_t *w = words_of(40, 0x1000); size_t n = 40; uint32_t *alt = (uint32_t *)1; size_t na = 9;
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), k_taa_binds, 10, &w, &n, &alt, &na, 0), 1);
    CHECK_EQ(n, nt); CHECK(!memcmp(w, ot, nt * 4)); CHECK(alt == NULL); CHECK_EQ(na, 0);
    free(w); w = words_of(40, 0x2000); n = 40;
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_UP), k_up_binds, 5, &w, &n, &alt, &na, 1), 1);   // (a rebuilt program: not counted)
    CHECK_EQ(n, nu); CHECK(!memcmp(w, ou, nu * 4));
    CHECK_EQ(etr_vkn_taalite_stat("swap_taa"), 1); CHECK_EQ(etr_vkn_taalite_stat("swap_up"), 0);
    free(w); w = words_of(40, 0x3000); n = 40;
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), k_up_binds, 5, &w, &n, &alt, &na, 0), 0);   // the other's table: does not fit
    CHECK_EQ(n, 40); CHECK_EQ(w[0], 0x3000); CHECK_EQ(etr_vkn_taalite_stat("keep_iface_taa"), 1);
    { uint32_t b[10][8]; memcpy(b, k_taa_binds, sizeof b); b[3][5] = 0x503fe;   // the depth from another bank word
      CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), b, 10, &w, &n, &alt, &na, 0), 0); CHECK_EQ(etr_vkn_taalite_stat("keep_iface_taa"), 2); }
    CHECK_EQ(etr_vkn_taalite_swap(0x1234, k_taa_binds, 10, &w, &n, &alt, &na, 0), 0); CHECK_EQ(w[0], 0x3000);   // not ours
    switches("1", "2");   // the last pass only
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), k_taa_binds, 10, &w, &n, &alt, &na, 0), 0); CHECK_EQ(etr_vkn_taalite_stat("keep_mask_taa"), 1);
    CHECK_EQ(n, 40);
    switches("0", NULL);
    CHECK_EQ(etr_vkn_taalite_mode(), 0);
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), k_taa_binds, 10, &w, &n, &alt, &na, 0), 0); CHECK_EQ(n, 40);
    CHECK_EQ(prog(&P1, ETR_TL_TAA, 0, 0), 0);   // =0 / =1: no verify forms
    switches("2", NULL);
    CHECK_EQ(etr_vkn_taalite_swap(etr_vkn_taalite_key(ETR_TL_TAA), k_taa_binds, 10, &w, &n, &alt, &na, 0), 2);
    CHECK_EQ(n, 40); CHECK_EQ(w[0], 0x3000); CHECK(alt != NULL); CHECK_EQ(na, nt); if (alt) CHECK(!memcmp(alt, ot, nt * 4));
    CHECK_EQ(etr_vkn_taalite_stat("alt_taa"), 1);
    free(alt); free(w);
    etr_vkn_taalite_census();
}

static void test_verify(void) {
    switches("2", NULL);
    CHECK_EQ(prog(&P1, ETR_TL_TAA, 0, 0), 1); CHECK_EQ(prog(&P1, ETR_TL_TAA, 0, 0), 1);   // built again: the entry stands
    CHECK_EQ(prog(&P2, ETR_TL_UP, 0, 0), 1);
    CHECK_EQ(prog(&P3, ETR_TL_TAA, 1, 0), 0); CHECK_EQ(prog(&P4, ETR_TL_TAA, 0, 1), 0);   // other stages / push constants
    CHECK_EQ(etr_vkn_taalite_stat("vprog_taa"), 1); CHECK_EQ(etr_vkn_taalite_stat("vprog_no_taa"), 2);   // (built again: not counted again)
    vkn_img *a = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 320, 180, 0x200), *u = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 320, 180, 0x201), *dep = mkimg(VK_FORMAT_D16_UNORM, 320, 180, 0x202);
    vkn_img *wrong = mkimg(VK_FORMAT_R16_SFLOAT, 320, 180, 0x203);
    CHECK(a && u && dep && wrong); CHECK(!(a->d.usage & VK_IMAGE_USAGE_STORAGE_BIT));   // (the target itself needs no STORAGE usage: the scratch has it)
    const vkn_rp_att ca = {a, 0, 0, 0}, cu = {u, 0, 0, 0}, cd = {dep, 0, 0, 0}, cw = {wrong, 0, 0, 0};
    // results: TAA (3 channels) small differences; then over 4 steps + a NaN; the last pass equal
    static const uint32_t r1[8] = {57600, 40000, 2048, 57600 * 3, 9, 0, 0, 0}, r2[8] = {57600, 57600, 20 * 1024, 57600 * 8, 300, 12, 2, 0}, r3[8] = {57600, 0, 0, 0, 0, 0, 0, 0};
    const uint32_t *res[3] = {r1, r2, r3};
    for (int ph = 0; ph < 3; ph++) {
        etr_vkn_taalite_test_result(res[ph]);
        for (int f = 0; f < 5; f++) {
            frame_begin();
            if (f == 0) {
                const int c = ph == 2 ? 1 : 0; vkn_rp_rec *r = g_rec[c]; VkCommandBuffer cb = g_cbs[c];
                g_set_kind = ph == 2 ? ETR_TL_UP : ETR_TL_TAA;
                const uint64_t q = mk_seq; const int resets0 = g_comp_resets;
                vkn_rp_targets(r, 1, ph == 2 ? &cu : &ca, NULL);
                etr_vkn_post_draw d = mkdraw(r, cb, ph == 2 ? (const void *)&P2 : (const void *)&P1, 320, 180, c);
                CHECK_EQ(etr_vkn_taalite_try(&d), 2);                                       // the scratch dispatch, outside any pass
                CHECK_EQ(count_ev(q, MK_E_DISPATCH), 1); CHECK_EQ(count_ev(q, MK_E_BEGIN_RP), 0);
                { const mk_ev *e = last_ev(q, MK_E_DISPATCH); CHECK(e && e->u[0] == 40 && e->u[1] == 23 && e->u[2] == 1); }
                { const mk_ev *e = last_ev(q, MK_E_BIND_SETS); CHECK(e != NULL); if (e) CHECK_EQ(e->dyn[0], 256); }
                vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);                     // the draw as recorded
                etr_vkn_taalite_after(c, r, cb);                                             // the pass ends, the comparison
                CHECK(!vkn_rp_is_open(r)); CHECK_EQ(count_ev(q, MK_E_DISPATCH), 2); CHECK_EQ(count_ev(q, MK_E_BEGIN_RP), 1); CHECK_EQ(count_ev(q, MK_E_END_RP), 1);
                { const mk_ev *e = last_ev(q, MK_E_PUSH); CHECK(e != NULL); if (e) { CHECK_EQ(e->pcx[0], ph == 2 ? 1 : 0); CHECK_EQ(e->pcx[1], ph == 2 ? 4 : 3); } }
                CHECK_EQ(g_comp_resets - resets0, 2);
                etr_vkn_taalite_after(c, r, cb);                                             // nothing armed: nothing
                CHECK_EQ(count_ev(q, MK_E_DISPATCH), 2);
            }
            frame_end();
        }
        if (ph == 0) { CHECK_EQ(etr_vkn_taalite_stat("cmp_taa"), 1); CHECK_EQ(etr_vkn_taalite_stat("texels_taa"), 57600); CHECK_EQ(etr_vkn_taalite_stat("max1024_taa"), 2048);
                       CHECK_EQ(etr_vkn_taalite_stat("over1_taa"), 9); CHECK_EQ(etr_vkn_taalite_stat("over4_taa"), 0); }
        if (ph == 1) { CHECK_EQ(etr_vkn_taalite_stat("cmp_taa"), 2); CHECK_EQ(etr_vkn_taalite_stat("max1024_taa"), 20 * 1024); CHECK_EQ(etr_vkn_taalite_stat("over4_taa"), 12);
                       CHECK_EQ(etr_vkn_taalite_stat("nf_taa"), 2); CHECK_EQ(etr_vkn_taalite_stat("sum16_taa"), 57600 * 11); }
        if (ph == 2) { CHECK_EQ(etr_vkn_taalite_stat("cmp_up"), 1); CHECK_EQ(etr_vkn_taalite_stat("max1024_up"), 0); }
    }
    etr_vkn_taalite_test_result(NULL);
    CHECK_EQ(etr_vkn_taalite_stat("vdisp_taa"), 2); CHECK_EQ(etr_vkn_taalite_stat("vdisp_up"), 1);
    // every reason a draw is not compared
    frame_begin();
    vkn_rp_rec *r = g_rec[0]; VkCommandBuffer cb = g_cbs[0]; g_set_kind = ETR_TL_TAA;
    etr_vkn_post_draw d;
#define SKIP(name, setup) do { const uint64_t k0_ = etr_vkn_taalite_stat(name), d0_ = etr_vkn_taalite_stat("vdisp_taa"); vkn_rp_targets(r, 1, &ca, NULL); d = mkdraw(r, cb, &P1, 320, 180, 0); setup; \
        CHECK_EQ(etr_vkn_taalite_try(&d), 0); CHECK_EQ(etr_vkn_taalite_stat(name) - k0_, 1); CHECK_EQ(etr_vkn_taalite_stat("vdisp_taa") - d0_, 0); } while (0)
    SKIP("skip_draw", d.count = 6); SKIP("skip_draw", d.tri_list = 0); SKIP("skip_draw", d.indirect = 1); SKIP("skip_draw", d.tri_ok = 0); SKIP("skip_draw", d.tri[1][0] = 1.0f);
    SKIP("skip_state", d.state_word = 1); SKIP("skip_state", d.state_word = 1ull << 7);
    SKIP("skip_viewport", d.vp[2] = 160); SKIP("skip_viewport", d.sc[2] = 319);
    SKIP("skip_set", g_set_fail = 1); g_set_fail = 0;
    SKIP("skip_targets", vkn_rp_targets(r, 1, &ca, &cd));
    SKIP("skip_format", vkn_rp_targets(r, 1, &cw, NULL));
    { etr_vkn_post_draw x = mkdraw(r, cb, &P3, 320, 180, 0); CHECK_EQ(etr_vkn_taalite_try(&x), 0); }   // not a candidate: not counted
    // a verify whose draw never comes back: dropped at the next question, counted
    vkn_rp_targets(r, 1, &ca, NULL); d = mkdraw(r, cb, &P1, 320, 180, 0);
    CHECK_EQ(etr_vkn_taalite_try(&d), 2); CHECK_EQ(etr_vkn_taalite_try(&d), 2); CHECK_EQ(etr_vkn_taalite_stat("vlost"), 1);
    { vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0); } etr_vkn_taalite_after(0, r, cb);
    frame_end();
    for (int f = 0; f < 4; f++) { frame_begin(); frame_end(); }
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("verify: TAA compared %llu (largest %.2f steps, over 4 %llu), last pass %llu; skipped draw %llu state %llu viewport %llu set %llu targets %llu format %llu, lost %llu\n",
           (unsigned long long)etr_vkn_taalite_stat("cmp_taa"), (double)etr_vkn_taalite_stat("max1024_taa") / 1024.0, (unsigned long long)etr_vkn_taalite_stat("over4_taa"),
           (unsigned long long)etr_vkn_taalite_stat("cmp_up"), (unsigned long long)etr_vkn_taalite_stat("skip_draw"), (unsigned long long)etr_vkn_taalite_stat("skip_state"),
           (unsigned long long)etr_vkn_taalite_stat("skip_viewport"), (unsigned long long)etr_vkn_taalite_stat("skip_set"), (unsigned long long)etr_vkn_taalite_stat("skip_targets"),
           (unsigned long long)etr_vkn_taalite_stat("skip_format"), (unsigned long long)etr_vkn_taalite_stat("vlost"));
    etr_vkn_taalite_census();
}

static int g_tp[64];
static void *reg_thread(void *arg) {
    const int t = (int)(intptr_t)arg;
    for (int i = 0; i < 12; i++) prog(&g_tp[t * 12 + i], i & 1, 0, 0);
    return NULL;
}
static void test_threads(void) {
    switches("2", NULL);
    CHECK_EQ(prog(&P1, ETR_TL_TAA, 0, 0), 1);
    vkn_img *a = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, 0x400); CHECK(a != NULL);
    pthread_t th[2]; for (int t = 0; t < 2; t++) pthread_create(&th[t], NULL, reg_thread, (void *)(intptr_t)t);
    const uint64_t d0 = etr_vkn_taalite_stat("vdisp_taa");
    g_set_kind = ETR_TL_TAA;
    for (int f = 0; f < 6; f++) {
        frame_begin(); const vkn_rp_att ca = {a, 0, 0, 0};
        for (int k = 0; k < 2; k++) {
            vkn_rp_targets(g_rec[0], 1, &ca, NULL); etr_vkn_post_draw d = mkdraw(g_rec[0], g_cbs[0], &P1, 64, 64, 0); CHECK_EQ(etr_vkn_taalite_try(&d), 2);
            vkn_rp_info info; CHECK_EQ(vkn_rp_inside(g_rec[0], &info), 0); etr_vkn_taalite_after(0, g_rec[0], g_cbs[0]);
        }
        etr_vkn_taalite_census();
        frame_end();
    }
    for (int t = 0; t < 2; t++) pthread_join(th[t], NULL);
    for (int f = 0; f < 4; f++) { frame_begin(); frame_end(); }
    CHECK_EQ(etr_vkn_taalite_stat("vdisp_taa") - d0, 12);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1;
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    const vkn_dev *d = vkn_device(); CHECK(d != NULL);
    const VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1024}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024}};
    const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = 4, .pPoolSizes = ps};
    CHECK_EQ(vkCreateDescriptorPool(d->dev, &dci, NULL, &g_pool), VK_SUCCESS);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 4096, 256, &g_ubo), 0);
    for (int c = 0; c < NCTX; c++) { g_rec[c] = vkn_rp_rec_new((uint32_t)c); CHECK(g_rec[c] != NULL); }
    layouts();
    g_src = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 320, 180, 0x10); CHECK(g_src != NULL);
    { frame_begin(); const vkn_rp_att cs = {g_src, 0, 0, 0}; vkn_rp_targets(g_rec[0], 1, &cs, NULL); vkn_rp_info info; CHECK_EQ(vkn_rp_inside(g_rec[0], &info), 0); frame_end(); }   // the source was drawn once
    test_swap();
    test_verify();
    test_threads();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("etr_vkn_taalite_drv_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
