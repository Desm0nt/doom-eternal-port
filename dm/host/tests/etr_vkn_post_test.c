// [ETERNAL route B, roadmap 4.3 28.11] Host test of the driver side of "the reduction chains as compute" (dm/host/hle_etr_vkn_post.c with
// its SPIR-V side and the real core: vkn_rpass.c, vkn_heap.c, vkn_mtf.c) on the mock Vulkan's journal + validator (layouts, pass pairing,
// commands inside / outside a pass, the bound sets against the pipeline's layout):
//   programs  taken: the fixture fragment shader with the copying vertex stage, by key; refused with its reason: another key, a vertex
//             stage that is not a copy, a fragment module out of the class, other stages, push constants; the same program twice
//   =1        a full-target draw into a STORAGE target: one dispatch (ceil(w / 8) x ceil(h / 8)), no pass begun, the remembered full clear of
//             the target dropped, the next draw of the set begins its pass with LOAD; every reason a draw stays a pass
//   =2        the pass as recorded + the dispatch into a scratch image + the comparison after the draw; equal and differing results
//   =0        nothing; targets get no STORAGE usage
//   threads   two threads register programs while a third records (TSan)
// Ends with "etr_vkn_post_test: N checks, 0 failed" (exit 0). Build + run: etr_vkn_test.sh.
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
#include "../hle_etr_vkn_post.h"
#include "../hle_etr_vkn_post_spv.h"
#include "post/fixtures.inc"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)
#define FX(n) n, sizeof n / 4

int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
void vkn_dev_model_hook(vkn_dev *d) { d->feat.shaderStorageImageExtendedFormats = VK_TRUE; }   // (the mock reports none; every device of ours has it)
static int g_comp_resets;
void etr_vkn_comp_new_recording(int ctx) { (void)ctx; g_comp_resets++; }

enum { NCTX = 2, RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
static const char *const k_ctx[NCTX] = {"POST_PROCESS_GUI", "DEPTH_OCCLUSION"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
static vkn_img *mkimg(VkFormat f, uint32_t w, uint32_t h, uint64_t id, int ask) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = RT;
    if (f == VK_FORMAT_D16_UNORM) d.usage = (d.usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (ask && etr_vkn_post_want_storage((uint32_t)f, w, h, 1, 1, -1)) d.usage |= VK_IMAGE_USAGE_STORAGE_BIT;   // as hle_etr_vkn_tex.c
    vkn_img *im = vkn_img_create(&d, id, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
// the draw path's side: the program's bindings (the fixture down.frag: blocks 4 and 16, the texture 10) into a set of the layout asked for
static VkDescriptorPool g_pool; static vkn_block g_ubo; static vkn_img *g_src; static int g_set_calls, g_set_fail;
static int set_cb(void *u, VkDescriptorSetLayout l, VkDescriptorSet *set, uint32_t *ndyn, uint32_t *dyn) {
    (void)u; g_set_calls++;
    if (g_set_fail) return -1;
    const vkn_dev *d = vkn_device();
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_pool, .descriptorSetCount = 1, .pSetLayouts = &l};
    if (vkAllocateDescriptorSets(d->dev, &ai, set)) return -1;
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = g_src->d.format, .levels = 1, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
    const VkDescriptorBufferInfo b0 = {g_ubo.buf, g_ubo.off, 64}, b1 = {g_ubo.buf, g_ubo.off, 64};
    const VkDescriptorImageInfo ii = {vkn_sampler_default(), vkn_img_view(g_src, &vd), vkn_rp_rest(g_src)};
    const VkWriteDescriptorSet w[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &b0},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = 10, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set, .dstBinding = 16, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &b1}};
    vkUpdateDescriptorSets(d->dev, 3, w, 0, NULL);
    dyn[0] = 256; *ndyn = 1;
    return 0;
}
static const VkDescriptorSetLayoutBinding k_lb[3] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                                      {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                                      {16, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
static int prog(const void *p, uint64_t fk, const uint32_t *fs, size_t nfs, const uint32_t *vs, size_t nvs, int other, int push) {
    const etr_vkn_post_prog pp = {.prog = p, .fs_key = fk, .vs_key = 0x7777, .fs = fs, .vs = vs, .nfs = nfs, .nvs = nvs, .lb = k_lb, .nlb = 3, .other_stages = other, .fs_push = push, .vs_inputs = 1};
    return etr_vkn_post_program(&pp);
}
static const float k_full[3][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
static etr_vkn_post_draw mkdraw(vkn_rp_rec *rp, VkCommandBuffer cb, const void *p, uint32_t w, uint32_t h) {
    etr_vkn_post_draw d; memset(&d, 0, sizeof d);
    d.ctx = 0; d.rp = rp; d.cb = cb; d.prog = p; d.tri_list = 1; d.count = 3;
    d.vp[2] = (float)w; d.vp[3] = (float)h; d.sc[2] = (int32_t)w; d.sc[3] = (int32_t)h; d.ever = 3;
    d.state_word = 0;   // no blending, every channel written, back faces culled, CCW front, fill
    d.tri_ok = 1; memcpy(d.tri, k_full, sizeof k_full);
    d.set = set_cb;
    return d;
}
static uint32_t count_ev(uint64_t from, int op) { uint32_t n = 0; for (uint64_t s = from; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == op) n++; } return n; }
static const mk_ev *last_ev(uint64_t from, int op) { const mk_ev *r = NULL; for (uint64_t s = from; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == op) r = e; } return r; }

static vkn_rp_rec *g_rec[NCTX]; static uint64_t g_serial[NCTX][2]; static int g_frame;
static VkCommandBuffer frame_begin(void) {
    const uint32_t slot = (uint32_t)g_frame & 1; VkCommandBuffer cb0 = VK_NULL_HANDLE;
    for (int c = 0; c < NCTX; c++) {
        if (g_serial[c][slot]) CHECK(vkn_mtf_wait(g_serial[c][slot], UINT64_MAX));
        VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot); CHECK(cb != VK_NULL_HANDLE); if (!c) cb0 = cb;
        vkn_rp_rec_begin(g_rec[c], cb, slot);
    }
    return cb0;
}
static void frame_end(void) {
    const uint32_t slot = (uint32_t)g_frame & 1;
    for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(g_rec[c]); CHECK_EQ(vkn_mtf_end((uint32_t)c), 0); g_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
    const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
    vkn_frame_end(); g_frame++; vkn_img_frame_set((uint32_t)g_frame);
}
static void switches(const char *mode, const char *keys) {
    if (mode) setenv("DM_VK_NATIVE_POST", mode, 1); else unsetenv("DM_VK_NATIVE_POST");
    if (keys) setenv("DM_VK_NATIVE_POST_KEYS", keys, 1); else unsetenv("DM_VK_NATIVE_POST_KEYS");
    etr_vkn_post_test_reset();
}
static int P1, P2, P3, P4, P5, P6, P7;   // program identities (addresses)

static void test_programs(void) {
    switches(NULL, NULL);
    CHECK_EQ(etr_vkn_post_mode(), 1);
    CHECK(etr_vkn_post_key_wanted(0xda789995ff7ce10dull)); CHECK(etr_vkn_post_key_wanted(0x01a9480a8d782b1dull)); CHECK(!etr_vkn_post_key_wanted(0x4d47d50a08522a1cull)); CHECK(!etr_vkn_post_key_wanted(0));
    switches("1", "aaaa0001 aaaa0002,aaaa0003;aaaa0004 aaaa0005 aaaa0006");
    CHECK(etr_vkn_post_key_wanted(0xaaaa0001) && etr_vkn_post_key_wanted(0xaaaa0003) && !etr_vkn_post_key_wanted(0xda789995ff7ce10dull));
    const uint64_t pipes0 = etr_vkn_post_stat("pipes");
    CHECK_EQ(prog(&P1, 0xaaaa0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);
    CHECK_EQ(etr_vkn_post_stat("pipes") - pipes0, 3);                                              // R11G11B10F, R16F, R32F
    CHECK_EQ(prog(&P1, 0xaaaa0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);          // built again: the entry stands
    CHECK_EQ(etr_vkn_post_stat("pipes") - pipes0, 3);
    CHECK_EQ(prog(&P2, 0xbbbb0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 0);          // not in the list
    CHECK_EQ(prog(&P3, 0xaaaa0002, FX(k_post_down_frag), FX(k_post_n_scale_vert), 0, 0), 0); CHECK_EQ(etr_vkn_post_stat("p_vs"), 1);
    CHECK_EQ(prog(&P3, 0xaaaa0002, FX(k_post_down_frag), FX(k_post_pass2_vert), 0, 0), 0); CHECK_EQ(etr_vkn_post_stat("p_vs"), 2);   // a copy, but of location 3
    CHECK_EQ(prog(&P4, 0xaaaa0003, FX(k_post_n_discard_frag), FX(k_post_pass_vert), 0, 0), 0); CHECK_EQ(etr_vkn_post_stat("p_class"), 1);
    CHECK_EQ(prog(&P5, 0xaaaa0004, FX(k_post_down_frag), FX(k_post_pass_vert), 1, 0), 0); CHECK_EQ(etr_vkn_post_stat("p_stages"), 1);
    CHECK_EQ(prog(&P6, 0xaaaa0005, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 1), 0); CHECK_EQ(etr_vkn_post_stat("p_push"), 1);
    CHECK_EQ(prog(&P7, 0xaaaa0006, FX(k_post_nofc_frag), FX(k_post_pass_vert), 0, 0), 1);
    switches("1", "all");
    CHECK_EQ(prog(&P2, 0xbbbb0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);          // `all`: any fragment shader of the class
    CHECK_EQ(prog(&P1, 0xaaaa0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);
    CHECK_EQ(prog(&P7, 0xaaaa0006, FX(k_post_nofc_frag), FX(k_post_pass_vert), 0, 0), 1);   // (the reset forgot it)
    // the targets: small R11G11B10F / R16F / R32F only
    CHECK(etr_vkn_post_want_storage(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 640, 360, 1, 1, -1)); CHECK(etr_vkn_post_want_storage(VK_FORMAT_R16_SFLOAT, 2, 2, 1, 1, -1));
    CHECK(etr_vkn_post_want_storage(VK_FORMAT_R32_SFLOAT, 960, 540, 1, 1, -1));
    // [4.3 29.11] an RTALIAS group of the same format at its storage: its first row's decision holds (a small step of a big target: none)
    { const uint64_t g0 = etr_vkn_post_stat("storage_grp_off");
      CHECK(!etr_vkn_post_want_storage(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 896, 504, 1, 1, 0)); CHECK(etr_vkn_post_want_storage(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 632, 356, 1, 1, 1));
      CHECK(!etr_vkn_post_want_storage(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1280, 720, 1, 1, 1));   // (the size rule still holds: such an image does not fit its group anyway)
      CHECK_EQ(etr_vkn_post_stat("storage_grp_off") - g0, 1); }
    CHECK(!etr_vkn_post_want_storage(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1280, 720, 1, 1, -1)); CHECK(!etr_vkn_post_want_storage(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, -1));
    CHECK(!etr_vkn_post_want_storage(VK_FORMAT_R16_SFLOAT, 64, 64, 4, 1, -1)); CHECK(!etr_vkn_post_want_storage(VK_FORMAT_R16_SFLOAT, 64, 64, 1, 0, -1));
    printf("programs: taken %llu, pipelines %llu\n", (unsigned long long)etr_vkn_post_stat("candidates"), (unsigned long long)etr_vkn_post_stat("pipes"));
}

static void test_on(void) {
    vkn_img *a = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 320, 180, 0x100, 1), *b = mkimg(VK_FORMAT_R16_SFLOAT, 100, 50, 0x101, 1), *plain = mkimg(VK_FORMAT_R16_SFLOAT, 64, 64, 0x102, 0);
    vkn_img *rgba = mkimg(VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 0x103, 0), *dep = mkimg(VK_FORMAT_D16_UNORM, 320, 180, 0x104, 0);
    CHECK(a && b && plain && rgba && dep);
    CHECK(a->d.usage & VK_IMAGE_USAGE_STORAGE_BIT); CHECK(!(plain->d.usage & VK_IMAGE_USAGE_STORAGE_BIT)); CHECK_EQ(vkn_rp_rest(a), VK_IMAGE_LAYOUT_GENERAL);
    vkn_rp_rec *r = g_rec[0];
    // frame 1: a clear + the full-target draw into `a`: one dispatch, no pass; then `b` (100 x 50: 13 x 7 groups); then a second draw into `a`: a pass with LOAD
    VkCommandBuffer cb = frame_begin();
    const vkn_rp_att ca = {a, 0, 0, 0}, cbt = {b, 0, 0, 0}, cp = {plain, 0, 0, 0}, cr = {rgba, 0, 0, 0}, cd = {dep, 0, 0, 0};
    vkn_rp_stats s0, s1; vkn_rp_stats_get(&s0);
    uint64_t q = mk_seq; const int resets0 = g_comp_resets;
    vkn_rp_targets(r, 1, &ca, NULL);
    const VkClearColorValue cv = {{0, 0, 0, 0}}; vkn_rp_scissor_reset(r); vkn_rp_clear_color(r, 0, &cv, 0xf);
    etr_vkn_post_draw d = mkdraw(r, cb, &P1, 320, 180);
    CHECK_EQ(etr_vkn_post_try(&d), 1);
    vkn_rp_stats_get(&s1);
    CHECK_EQ(s1.begins - s0.begins, 0); CHECK_EQ(s1.clears_dropped_replace - s0.clears_dropped_replace, 1); CHECK_EQ(s1.clears_img - s0.clears_img, 0);
    CHECK_EQ(count_ev(q, MK_E_DISPATCH), 1); CHECK_EQ(count_ev(q, MK_E_BEGIN_RP), 0);   // (the journal's one image clear is the target's first-use zero fill of the prologue)
    { const mk_ev *e = last_ev(q, MK_E_DISPATCH); CHECK(e && e->u[0] == 40 && e->u[1] == 23 && e->u[2] == 1); }
    { const mk_ev *e = last_ev(q, MK_E_BIND_SETS); CHECK(e != NULL); if (e) CHECK_EQ(e->dyn[0], 256); }
    CHECK_EQ(g_comp_resets - resets0, 1); CHECK(!vkn_rp_is_open(r));
    CHECK(a->gpu_written); CHECK_EQ(a->wkind, VKN_WK_STORAGE_DISPATCH);
    q = mk_seq;
    vkn_rp_targets(r, 1, &cbt, NULL);
    d = mkdraw(r, cb, &P1, 100, 50); d.ever = 0; d.vp[2] = d.vp[3] = 0;   // viewport and scissor never set: the whole target
    CHECK_EQ(etr_vkn_post_try(&d), 1);
    { const mk_ev *e = last_ev(q, MK_E_DISPATCH); CHECK(e && e->u[0] == 13 && e->u[1] == 7); }
    q = mk_seq;
    vkn_rp_targets(r, 1, &ca, NULL);
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);                // an ordinary draw of the same set: its pass loads what the dispatch wrote
    { const mk_ev *e = last_ev(q, MK_E_BEGIN_RP); CHECK(e != NULL); }
    d = mkdraw(r, cb, &P1, 320, 180);
    const uint64_t open0 = etr_vkn_post_stat("k_open");
    CHECK_EQ(etr_vkn_post_try(&d), 0); CHECK_EQ(etr_vkn_post_stat("k_open") - open0, 1);   // its pass is open: the draw stays a draw
    vkn_rp_outside(r);
    CHECK_EQ(etr_vkn_post_stat("dispatches"), 2);
    // every other reason
#define KEEP(name, setup) do { const uint64_t k0_ = etr_vkn_post_stat(name), d0_ = etr_vkn_post_stat("dispatches"); d = mkdraw(r, cb, &P1, 320, 180); setup; CHECK_EQ(etr_vkn_post_try(&d), 0); \
        CHECK_EQ(etr_vkn_post_stat(name) - k0_, 1); CHECK_EQ(etr_vkn_post_stat("dispatches") - d0_, 0); } while (0)
    KEEP("k_draw", d.count = 6); KEEP("k_draw", d.tri_list = 0); KEEP("k_draw", d.indirect = 1);
    KEEP("k_tri", d.tri_ok = 0); KEEP("k_tri", d.tri[1][0] = 1.0f); KEEP("k_tri", d.state_word = 1ull << 16);   // (bit 16: front faces culled - this triangle)
    KEEP("k_state", d.state_word = 1); KEEP("k_state", d.state_word = 1ull << 7); KEEP("k_state", d.state_word = 1ull << 11);   // blending; red masked; line mode
    KEEP("k_viewport", d.vp[2] = 160); KEEP("k_viewport", d.vp[0] = 1); KEEP("k_scissor", d.sc[2] = 319); KEEP("k_scissor", d.sc[0] = 1);
    KEEP("k_set", g_set_fail = 1); g_set_fail = 0;
    vkn_rp_targets(r, 1, &ca, &cd); KEEP("k_targets", (void)0);                                    // a depth target bound
    { const vkn_rp_att two[2] = {ca, cbt}; vkn_rp_targets(r, 2, two, NULL); KEEP("k_targets", (void)0); }
    vkn_rp_targets(r, 1, &cp, NULL); KEEP("k_usage", (d.vp[2] = 64, d.vp[3] = 64, d.sc[2] = 64, d.sc[3] = 64));     // no STORAGE usage
    vkn_rp_targets(r, 1, &cr, NULL); KEEP("k_format", (d.vp[2] = 64, d.vp[3] = 64, d.sc[2] = 64, d.sc[3] = 64));    // RGBA8: not a chain format
    vkn_rp_targets(r, 1, &ca, NULL);
    { etr_vkn_post_draw x = mkdraw(r, cb, &P3, 320, 180); CHECK_EQ(etr_vkn_post_try(&x), 0); }      // not a candidate program: not counted, not ours
    { const uint64_t st0 = etr_vkn_post_stat("k_state"); d = mkdraw(r, cb, &P1, 320, 180); d.state_word = 1ull << 10; const int rr = etr_vkn_post_try(&d); CHECK_EQ(rr, 1); CHECK_EQ(etr_vkn_post_stat("k_state"), st0);
      if (rr != 1) printf("  kept: draw %llu tri %llu state %llu targets %llu usage %llu format %llu vp %llu sc %llu open %llu set %llu view %llu\n", (unsigned long long)etr_vkn_post_stat("k_draw"), (unsigned long long)etr_vkn_post_stat("k_tri"), (unsigned long long)etr_vkn_post_stat("k_state"), (unsigned long long)etr_vkn_post_stat("k_targets"), (unsigned long long)etr_vkn_post_stat("k_usage"), (unsigned long long)etr_vkn_post_stat("k_format"), (unsigned long long)etr_vkn_post_stat("k_viewport"), (unsigned long long)etr_vkn_post_stat("k_scissor"), (unsigned long long)etr_vkn_post_stat("k_open"), (unsigned long long)etr_vkn_post_stat("k_set"), (unsigned long long)etr_vkn_post_stat("k_view")); }   // alpha masked: R11G11B10F has none
    { d = mkdraw(r, cb, &P1, 320, 180); d.state_word = 1ull << 15; d.tri[1][0] = -1; d.tri[1][1] = 3; d.tri[2][0] = 3; d.tri[2][1] = -1; CHECK_EQ(etr_vkn_post_try(&d), 1); }   // no culling: the clockwise triangle too
    { d = mkdraw(r, cb, &P7, 320, 180); CHECK_EQ(etr_vkn_post_try(&d), 1); }                         // the shader without gl_FragCoord
    frame_end();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("on: dispatches %llu, kept as passes: draw %llu, triangle %llu, state %llu, targets %llu, usage %llu, format %llu, viewport %llu, scissor %llu, open %llu, set %llu\n",
           (unsigned long long)etr_vkn_post_stat("dispatches"), (unsigned long long)etr_vkn_post_stat("k_draw"), (unsigned long long)etr_vkn_post_stat("k_tri"), (unsigned long long)etr_vkn_post_stat("k_state"),
           (unsigned long long)etr_vkn_post_stat("k_targets"), (unsigned long long)etr_vkn_post_stat("k_usage"), (unsigned long long)etr_vkn_post_stat("k_format"), (unsigned long long)etr_vkn_post_stat("k_viewport"),
           (unsigned long long)etr_vkn_post_stat("k_scissor"), (unsigned long long)etr_vkn_post_stat("k_open"), (unsigned long long)etr_vkn_post_stat("k_set"));
    etr_vkn_post_census();
}

static void test_verify(void) {
    switches("2", "all");
    CHECK_EQ(etr_vkn_post_mode(), 2);
    CHECK_EQ(prog(&P1, 0xaaaa0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);
    vkn_img *a = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 320, 180, 0x200, 1); CHECK(a && (a->d.usage & VK_IMAGE_USAGE_STORAGE_BIT));
    vkn_rp_rec *r = g_rec[0]; const vkn_rp_att ca = {a, 0, 0, 0};
    static const uint32_t eq[8] = {0, 0, 0, 0, 0, 320 * 180, 0, 0}, ne[8] = {7, 0x3f000000, 0, 0x3e000000, 0, 320 * 180, 1, 0}, part[8] = {0, 0, 0, 0, 0, 100, 0, 0};
    const uint32_t *res[3] = {eq, ne, part}; const int draws[3] = {2, 1, 1};
    const uint64_t d0 = etr_vkn_post_stat("dispatches");
    for (int ph = 0; ph < 4; ph++) {   // three phases of results (read when the retirements run, three frames later), then the lost one
        if (ph < 3) etr_vkn_post_test_result(res[ph]);
        for (int f = 0; f < 6; f++) {
            VkCommandBuffer cb = frame_begin();
            if (ph < 3 && f < draws[ph]) {
                const uint64_t q = mk_seq;
                vkn_rp_targets(r, 1, &ca, NULL);
                etr_vkn_post_draw d = mkdraw(r, cb, &P1, 320, 180);
                CHECK_EQ(etr_vkn_post_try(&d), 2);                                   // the scratch dispatch, outside any pass
                CHECK_EQ(count_ev(q, MK_E_DISPATCH), 1); CHECK_EQ(count_ev(q, MK_E_BEGIN_RP), 0);
                vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);              // the draw as recorded
                etr_vkn_post_after(0, r, cb);                                         // the pass ends, the comparison
                CHECK(!vkn_rp_is_open(r)); CHECK_EQ(count_ev(q, MK_E_DISPATCH), 2); CHECK_EQ(count_ev(q, MK_E_BEGIN_RP), 1); CHECK_EQ(count_ev(q, MK_E_END_RP), 1);
                { const mk_ev *e = last_ev(q, MK_E_PUSH); CHECK(e != NULL); if (e) CHECK_EQ(e->pcx[0], 3); }   // three channels compared
                etr_vkn_post_after(0, r, cb);                                         // nothing armed: nothing
                CHECK_EQ(count_ev(q, MK_E_DISPATCH), 2);
            }
            if (ph == 3 && f == 0) {   // a verify whose draw never comes back: dropped at the next question, counted
                vkn_rp_targets(r, 1, &ca, NULL);
                etr_vkn_post_draw d = mkdraw(r, cb, &P1, 320, 180);
                CHECK_EQ(etr_vkn_post_try(&d), 2); CHECK_EQ(etr_vkn_post_try(&d), 2); CHECK_EQ(etr_vkn_post_stat("vf_lost"), 1);
                vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0); etr_vkn_post_after(0, r, cb);
            }
            frame_end();
        }
        if (ph == 0) { CHECK_EQ(etr_vkn_post_stat("vf_cmp"), 2); CHECK_EQ(etr_vkn_post_stat("vf_eq"), 2); CHECK_EQ(etr_vkn_post_stat("vf_ne"), 0); }
        if (ph == 1) { CHECK_EQ(etr_vkn_post_stat("vf_cmp"), 3); CHECK_EQ(etr_vkn_post_stat("vf_ne"), 1); }
        if (ph == 2) { CHECK_EQ(etr_vkn_post_stat("vf_cmp"), 4); CHECK_EQ(etr_vkn_post_stat("vf_ne"), 2); }   // 100 of 57600 texels compared: not equal
    }
    etr_vkn_post_test_result(NULL);
    CHECK_EQ(etr_vkn_post_stat("dispatches") - d0, 0);   // =2 replaces nothing
    CHECK_EQ(etr_vkn_post_stat("vf_cmp"), 5); CHECK_EQ(etr_vkn_post_stat("vf_ne"), 3);   // (the lost phase's own comparison read the last words: the partial ones)
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("verify: compared %llu, equal %llu, differ %llu, lost %llu\n", (unsigned long long)etr_vkn_post_stat("vf_cmp"), (unsigned long long)etr_vkn_post_stat("vf_eq"),
           (unsigned long long)etr_vkn_post_stat("vf_ne"), (unsigned long long)etr_vkn_post_stat("vf_lost"));
    etr_vkn_post_census();
}

static void test_off(void) {
    switches("0", NULL);
    CHECK_EQ(etr_vkn_post_mode(), 0);
    CHECK(!etr_vkn_post_want_storage(VK_FORMAT_R16_SFLOAT, 64, 64, 1, 1, -1)); CHECK(!etr_vkn_post_key_wanted(0xda789995ff7ce10dull));
    CHECK_EQ(prog(&P1, 0xda789995ff7ce10dull, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 0);
    vkn_img *a = mkimg(VK_FORMAT_R16_SFLOAT, 64, 64, 0x300, 1); CHECK(a && !(a->d.usage & VK_IMAGE_USAGE_STORAGE_BIT));
    VkCommandBuffer cb = frame_begin(); const vkn_rp_att ca = {a, 0, 0, 0}; vkn_rp_targets(g_rec[0], 1, &ca, NULL);
    etr_vkn_post_draw d = mkdraw(g_rec[0], cb, &P1, 64, 64); const uint64_t q = mk_seq;
    CHECK_EQ(etr_vkn_post_try(&d), 0); CHECK_EQ(count_ev(q, MK_E_DISPATCH), 0);
    frame_end();
}

static int g_tp[64];
static void *reg_thread(void *arg) {
    const int t = (int)(intptr_t)arg;
    for (int i = 0; i < 24; i++) prog(&g_tp[t * 24 + i], 0xcccc0000ull + (uint64_t)(t * 24 + i), FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0);
    return NULL;
}
static void test_threads(void) {
    switches("1", "all");
    CHECK_EQ(prog(&P1, 0xaaaa0001, FX(k_post_down_frag), FX(k_post_pass_vert), 0, 0), 1);
    vkn_img *a = mkimg(VK_FORMAT_R32_SFLOAT, 64, 64, 0x400, 1); CHECK(a != NULL);
    pthread_t th[2]; for (int t = 0; t < 2; t++) pthread_create(&th[t], NULL, reg_thread, (void *)(intptr_t)t);
    const uint64_t d0 = etr_vkn_post_stat("dispatches");
    for (int f = 0; f < 6; f++) {
        VkCommandBuffer cb = frame_begin(); const vkn_rp_att ca = {a, 0, 0, 0};
        for (int k = 0; k < 4; k++) { vkn_rp_targets(g_rec[0], 1, &ca, NULL); etr_vkn_post_draw d = mkdraw(g_rec[0], cb, &P1, 64, 64); CHECK_EQ(etr_vkn_post_try(&d), 1); }
        etr_vkn_post_census();
        frame_end();
    }
    for (int t = 0; t < 2; t++) pthread_join(th[t], NULL);
    CHECK_EQ(etr_vkn_post_stat("dispatches") - d0, 24);
    int taken = 0; for (int i = 0; i < 48; i++) { etr_vkn_post_draw d = mkdraw(g_rec[0], VK_NULL_HANDLE, &g_tp[i], 64, 64); (void)d; taken++; }
    CHECK(taken == 48); CHECK(etr_vkn_post_stat("candidates") >= 40);   // (the table holds 64 since the last reset; the rest are counted "table full")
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
    const VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1024}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024}};
    const VkDescriptorPoolSize ps2[4] = {ps[0], ps[1], ps[2], {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024}};
    const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = 4, .pPoolSizes = ps2};
    CHECK_EQ(vkCreateDescriptorPool(d->dev, &dci, NULL, &g_pool), VK_SUCCESS);
    CHECK_EQ(vkn_block_alloc(VKN_ARENA_STATIC, 4096, 256, &g_ubo), 0);
    for (int c = 0; c < NCTX; c++) { g_rec[c] = vkn_rp_rec_new((uint32_t)c); CHECK(g_rec[c] != NULL); }
    g_src = mkimg(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 640, 360, 0x10, 0); CHECK(g_src != NULL);
    { VkCommandBuffer cb = frame_begin(); (void)cb; const vkn_rp_att cs = {g_src, 0, 0, 0}; vkn_rp_targets(g_rec[0], 1, &cs, NULL); vkn_rp_info info; CHECK_EQ(vkn_rp_inside(g_rec[0], &info), 0); frame_end(); }   // the source was drawn once
    test_programs();
    test_on();
    test_verify();
    test_off();
    test_threads();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    printf("etr_vkn_post_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
