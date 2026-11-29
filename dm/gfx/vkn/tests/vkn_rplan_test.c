// [ETERNAL route B] [4.2 27.11] Host test of the pass plan of dm/gfx/vkn/vkn_rpass.c (DM_VK_NATIVE_PLAN, vkn_rpass.h "the pass plan")
// against the mock Vulkan of tests/vkn_mock_vk.h: its validator replays every submit in queue order (layouts, pass pairing, commands
// legal inside / outside a pass, clear rectangles inside the render area) and its DEPTH CONTENT MODEL (mk_depth_on) executes the
// replay on the D16 texels: load ops over the render area, clear rectangles, and every draw as one z over a rectangle inside its
// viewport, cut by its scissor AND THE RENDER AREA - so a render area that misses a draw changes the texels.
//   The scenario (24 frames, one context, a 512x256 D16 "shadow atlas" of 8 pages of 128x128 and a 128x128 D16 target drawn whole):
//   pass A: draws into pages {0, 1} (frames 8, 9: {0, 6} - the second draw lies outside the prediction: a grow; frames 12..: {0, f % 8});
//   with the grow of frame 6 that is two grows in 16 begins: pass A backs off (the whole atlas from frame 9 on); frame 6: a scissored depth clear of page 7 inside the open pass (a grow by a clear);
//   a barrier ends A, the same set reopens (pass B: pages {2, 3}; frame 5 a partial clear of page 4 waits for B's begin - B's area
//   takes it); frames 0 and 3: a full depth clear (loadOp CLEAR: the whole target, never narrowed);
//   pass C: the 128x128 target, draws without a rectangle (the whole target).
//   Runs: DM_VK_NATIVE_PLAN = 0, 1, 2 with fresh images; the texels of both images after every frame must be EQUAL in all three runs;
//   =0: no narrowing, the model's bytes = the whole targets; =1: narrowed, grows, a back-off, bytes saved; =2: nothing narrowed (the
//   picture = 0) but would-narrow / would-grow / would-save counted; the census of ends by why (set change, barrier, grow, end of
//   recording) and reopens after a barrier.
// Ends with "vkn_rplan_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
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
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_mt.h"
#include "../vkn_mtf.h"
#include "../vkn_rpass.h"
#include "../vkn_heap.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); g_checks++; \
    if (a_ != b_) { g_fails++; printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
enum { NCTX = 2, FRAMES = 24, AW = 512, AH = 256, PG = 128 };
static const char *const k_ctx[NCTX] = {"CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
enum { DS = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };

static vkn_img *mkimg(uint32_t w, uint32_t h, uint64_t id) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = VK_FORMAT_D16_UNORM; d.w = w; d.h = h; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = DS;
    vkn_img *im = vkn_img_create(&d, id, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
static VkPipeline g_pipe; static VkPipelineLayout g_pl;
static void make_pipe(void) {
    const vkn_dev *d = vkn_device();
    const VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &lci, NULL, &g_pl), VK_SUCCESS);
    static const uint32_t code[8] = {0x07230203, 0x00010000, 0, 1, 0, 0, 0, 0};
    const VkShaderModuleCreateInfo mci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof code, .pCode = code};
    VkShaderModule vs = VK_NULL_HANDLE; CHECK_EQ(vkCreateShaderModule(d->dev, &mci, NULL, &vs), VK_SUCCESS);
    vkn_rp_info in; memset(&in, 0, sizeof in); in.depth = VK_FORMAT_D16_UNORM; in.samples = VK_SAMPLE_COUNT_1_BIT;
    const VkRenderPass rp = vkn_rp_compatible(&in); CHECK(rp != VK_NULL_HANDLE);
    const VkPipelineShaderStageCreateInfo st = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"};
    const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                      .depthCompareOp = VK_COMPARE_OP_LESS};
    const VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dyn = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
    const VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                             .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                             .pDynamicState = &dyn, .layout = g_pl, .renderPass = rp};
    CHECK_EQ(vkCreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe), VK_SUCCESS);
}
static VkRect2D page(int p) { const VkRect2D r = {{(p % 4) * PG, (p / 4) * PG}, {PG, PG}}; return r; }
// one engine draw: the rectangle it touches goes to the pass (as hle_etr_vkn_draw.c does), then viewport (the page), scissor (inset 8),
// pipeline, draw (the vertex count varies its z in the model)
static int g_lie;   // the negative control: draws claim a 2x2 rectangle (the model must see the cut)
static void draw(vkn_rp_rec *r, VkCommandBuffer cb, const VkRect2D *pg, uint32_t salt) {
    VkRect2D sc = {{0, 0}, {0, 0}};
    if (pg) sc = *pg;
    if (pg) { sc.offset.x += 8; sc.offset.y += 8; sc.extent.width -= 16; sc.extent.height -= 16; }
    vkn_rp_info info;
    const VkRect2D lie = {sc.offset, {2, 2}};
    CHECK_EQ(vkn_rp_inside_rect(r, &info, pg ? (g_lie ? &lie : &sc) : NULL), 0);
    const VkViewport v = pg ? (VkViewport){(float)pg->offset.x, (float)pg->offset.y, (float)pg->extent.width, (float)pg->extent.height, 0, 1}
                            : (VkViewport){0, 0, (float)info.w, (float)info.h, 0, 1};
    const VkRect2D s = pg ? sc : (VkRect2D){{0, 0}, {info.w, info.h}};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe);
    vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &s);
    vkCmdDraw(cb, 3 + salt % 97, 1, 0, 0);
}
static void record(vkn_rp_rec *r, VkCommandBuffer cb, int f, vkn_img *atlas, vkn_img *small) {
    const vkn_rp_att a = {atlas, 0, 0, 0}, sm = {small, 0, 0, 0};
    vkn_rp_targets(r, 0, NULL, &a);
    if (f == 0 || f == 3) { vkn_rp_scissor_reset(r); vkn_rp_clear_ds(r, 1, 1.0f, 0, 0); }   // a full clear: loadOp CLEAR
    // pass A
    int pa[2] = {0, 1};
    if (f == 8 || f == 9) pa[1] = 6;
    if (f >= 12) pa[1] = f % 8;
    for (int k = 0; k < 2; k++) { const VkRect2D pg = page(pa[k]); draw(r, cb, &pg, (uint32_t)(f * 31 + k)); }
    if (f == 6) { const VkRect2D p7 = page(7); vkn_rp_scissor(r, p7.offset.x, p7.offset.y, (int)p7.extent.width, (int)p7.extent.height); vkn_rp_clear_ds(r, 1, 0.75f, 0, 0); vkn_rp_scissor_reset(r); }
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);   // the engine's barrier: the same set reopens
    if (f == 5) { const VkRect2D p4 = page(4); vkn_rp_scissor(r, p4.offset.x, p4.offset.y, (int)p4.extent.width, (int)p4.extent.height); vkn_rp_clear_ds(r, 1, 0.5f, 0, 0); vkn_rp_scissor_reset(r); }
    // pass B
    for (int k = 2; k < 4; k++) { const VkRect2D pg = page(k); draw(r, cb, &pg, (uint32_t)(f * 17 + k)); }
    // pass C: the small target, whole
    vkn_rp_targets(r, 0, NULL, &sm);
    if (f == 0) vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);
    draw(r, cb, NULL, (uint32_t)f);
}
static uint64_t texels(vkn_img *im) {
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img);
    if (!o || !o->dpx) return 0;
    uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)o->dpx;
    for (size_t i = 0; i < (size_t)im->d.w * im->d.h * 2; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static uint64_t g_hash[4][FRAMES][2]; static uint64_t g_serial[NCTX][2];
static vkn_rp_stats run(int mode) {
    vkn_rp_plan_set(mode); CHECK_EQ(vkn_rp_plan(), mode);
    vkn_rp_rec *rec = vkn_rp_rec_new(0), *idle = vkn_rp_rec_new(1);
    vkn_img *atlas = mkimg(AW, AH, 900 + (uint64_t)mode * 2), *small = mkimg(PG, PG, 901 + (uint64_t)mode * 2);
    CHECK(rec && idle && atlas && small);
    vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    for (int f = 0; f < FRAMES; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        VkCommandBuffer cb0 = VK_NULL_HANDLE;
        for (int c = 0; c < NCTX; c++) {
            if (g_serial[c][slot]) CHECK(vkn_mtf_wait(g_serial[c][slot], UINT64_MAX));
            VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot); CHECK(cb != VK_NULL_HANDLE); if (!c) cb0 = cb;
            vkn_rp_rec_begin(c ? idle : rec, cb, slot);
        }
        record(rec, cb0, f, atlas, small);
        for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(c ? idle : rec); CHECK_EQ(vkn_mtf_end((uint32_t)c), 0); g_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
        const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
        g_hash[mode][f][0] = texels(atlas); g_hash[mode][f][1] = texels(small);
        CHECK(g_hash[mode][f][0] && g_hash[mode][f][1]);
    }
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    vkn_rp_stats d; uint64_t *pd = (uint64_t *)&d; const uint64_t *p1 = (const uint64_t *)&s1, *p0 = (const uint64_t *)&s0;
    for (size_t i = 0; i < sizeof d / 8; i++) pd[i] = p1[i] - p0[i];
    printf("plan=%d: begins %llu, narrowed %llu (clear-only %llu), grows %llu, backoff %llu, would %llu / would-grow %llu / would-save %.2f MB; model load %.2f + store %.2f MB (whole %.2f + %.2f); "
           "ends: set %llu, barrier %llu, grow %llu, close %llu; reopens after a barrier %llu\n", mode, (unsigned long long)d.begins, (unsigned long long)d.plan_narrowed,
           (unsigned long long)d.plan_clear_only_narrowed, (unsigned long long)d.plan_grows, (unsigned long long)d.plan_backoff, (unsigned long long)d.plan_would,
           (unsigned long long)d.plan_would_grow, d.model_would_saved / 1048576.0, d.model_load / 1048576.0, d.model_store / 1048576.0, d.model_full_load / 1048576.0,
           d.model_full_store / 1048576.0, (unsigned long long)d.ends_why[VKN_RP_WHY_SET], (unsigned long long)d.ends_why[VKN_RP_WHY_BARRIER],
           (unsigned long long)d.ends_why[VKN_RP_WHY_GROW], (unsigned long long)d.ends_why[VKN_RP_WHY_CLOSE], (unsigned long long)d.reopen_why[VKN_RP_WHY_BARRIER]);
    return d;
}
// ---- [4.1 29.11] the atlas rule (DM_VK_NATIVE_SHADOWAREA, vkn_rpass.h "the area of an ATLAS pass") ----
// The same 512x256 atlas counts as an atlas here (min texels 512x256). Per frame: frame 0 a full clear and page 3 drawn (page 3 is then
// never drawn again: the engine's cached page - its texels must stay those of frame 0 in every run); frames 1, 4, 7, ...: a scissored
// clear of page 4 waits for pass A; pass A: pages 0 and 7 (opposite corners: the box of 4.2 is the whole atlas, the rule splits once),
// frame 5 also a draw with no rectangle (the whole atlas); pass B: pages 2 and 5 with the shadow cache's hint (their union: no split);
// frames 12..: pass C alternates pages 1 and 6 ten times (splits past the cap); the small target last (a set change).
static void record_sa(vkn_rp_rec *r, VkCommandBuffer cb, int f, vkn_img *atlas, vkn_img *small) {
    const vkn_rp_att a = {atlas, 0, 0, 0}, sm = {small, 0, 0, 0};
    vkn_rp_targets(r, 0, NULL, &a);
    if (f == 0) { vkn_rp_scissor_reset(r); vkn_rp_clear_ds(r, 1, 1.0f, 0, 0); }
    if (f % 3 == 1) { const VkRect2D p4 = page(4); vkn_rp_scissor(r, p4.offset.x, p4.offset.y, (int)p4.extent.width, (int)p4.extent.height); vkn_rp_clear_ds(r, 1, 0.25f + 0.01f * (float)f, 0, 0); vkn_rp_scissor_reset(r); }
    { const VkRect2D p0 = page(0), p7 = page(7); draw(r, cb, &p0, (uint32_t)(f * 13 + 1)); draw(r, cb, &p7, (uint32_t)(f * 13 + 2)); }
    if (f == 0) { const VkRect2D p3 = page(3); draw(r, cb, &p3, 77); }
    if (f == 5) draw(r, cb, NULL, 55);
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);
    { const VkRect2D p5 = page(5), p2 = page(2);   // the union of pages 2 (256,0) and 5 (128,128): 128,0 256x256
      const VkRect2D u = {{p5.offset.x, p2.offset.y}, {(uint32_t)(p2.offset.x + (int32_t)p2.extent.width - p5.offset.x), (uint32_t)(p5.offset.y + (int32_t)p5.extent.height - p2.offset.y)}};
      vkn_rp_area_hint(r, &u); draw(r, cb, &p2, (uint32_t)(f * 7 + 3)); draw(r, cb, &p5, (uint32_t)(f * 7 + 4)); vkn_rp_area_hint(r, NULL); }
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);
    if (f >= 12) for (int k = 0; k < 10; k++) { const VkRect2D pg = page(k & 1 ? 6 : 1); draw(r, cb, &pg, (uint32_t)(f * 5 + k)); }
    vkn_rp_targets(r, 0, NULL, &sm);
    draw(r, cb, NULL, (uint32_t)f + 100);
}
static uint64_t page_texels(vkn_img *im, int p) {   // the texels of one page
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img);
    if (!o || !o->dpx) return 0;
    const VkRect2D pg = page(p); const uint16_t *d = (const uint16_t *)o->dpx;
    uint64_t h = 1469598103934665603ull;
    for (uint32_t y = 0; y < pg.extent.height; y++)
        for (uint32_t x = 0; x < pg.extent.width; x++) h = (h ^ d[(size_t)(pg.offset.y + (int32_t)y) * im->d.w + (size_t)pg.offset.x + x]) * 1099511628211ull;
    return h;
}
enum { SA_RUNS = 4 };
static uint64_t g_sh[SA_RUNS][FRAMES][3];
static vkn_rp_stats run_sa(int k, int plan, int sa) {
    vkn_rp_plan_set(plan); vkn_rp_shadowarea_set(sa, (uint64_t)AW * AH); CHECK_EQ(vkn_rp_shadowarea(), sa);
    vkn_rp_rec *rec = vkn_rp_rec_new(0), *idle = vkn_rp_rec_new(1);
    vkn_img *atlas = mkimg(AW, AH, 950 + (uint64_t)k * 2), *small = mkimg(PG, PG, 951 + (uint64_t)k * 2);
    CHECK(rec && idle && atlas && small);
    vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    for (int f = 0; f < FRAMES; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        VkCommandBuffer cb0 = VK_NULL_HANDLE;
        for (int c = 0; c < NCTX; c++) {
            if (g_serial[c][slot]) CHECK(vkn_mtf_wait(g_serial[c][slot], UINT64_MAX));
            VkCommandBuffer cb = vkn_mtf_begin((uint32_t)c, slot); CHECK(cb != VK_NULL_HANDLE); if (!c) cb0 = cb;
            vkn_rp_rec_begin(c ? idle : rec, cb, slot);
        }
        record_sa(rec, cb0, f, atlas, small);
        for (int c = 0; c < NCTX; c++) { vkn_rp_rec_close(c ? idle : rec); CHECK_EQ(vkn_mtf_end((uint32_t)c), 0); g_serial[c][slot] = vkn_mtf_queue((uint32_t)c); }
        const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
        g_sh[k][f][0] = texels(atlas); g_sh[k][f][1] = texels(small); g_sh[k][f][2] = page_texels(atlas, 3);
        CHECK(g_sh[k][f][0] && g_sh[k][f][1] && g_sh[k][f][2]);
    }
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    vkn_rp_stats d; uint64_t *pd = (uint64_t *)&d; const uint64_t *p1 = (const uint64_t *)&s1, *p0 = (const uint64_t *)&s0;
    for (size_t i = 0; i < sizeof d / 8; i++) pd[i] = p1[i] - p0[i];
    char last[640]; vkn_rp_sa_last(last, sizeof last);
    printf("plan=%d shadowarea=%d: begins %llu, narrowed %llu, grows %llu; atlas: instances %llu, begins %llu, splits %llu (over the cap %llu), whole %llu, hints %llu, "
           "draws %llu (no rectangle %llu); MB ran %.3f, the other rule %.3f, whole %.3f; model load %.3f + store %.3f MB; last: %s\n", plan, sa,
           (unsigned long long)d.begins, (unsigned long long)d.plan_narrowed, (unsigned long long)d.plan_grows, (unsigned long long)d.sa_inst, (unsigned long long)d.sa_begins,
           (unsigned long long)d.sa_splits, (unsigned long long)d.sa_split_cap, (unsigned long long)d.sa_whole, (unsigned long long)d.sa_hint,
           (unsigned long long)d.sa_draws, (unsigned long long)d.sa_draw_norect, d.sa_bytes / 1048576.0, d.sa_alt_bytes / 1048576.0, d.sa_full_bytes / 1048576.0,
           d.model_load / 1048576.0, d.model_store / 1048576.0, last);
    return d;
}
static void test_sa(void) {
    const vkn_rp_stats p0 = run_sa(0, VKN_RP_PLAN_OFF, VKN_RP_SA_ON);   // PLAN=0: the rule does nothing (whole targets)
    const vkn_rp_stats a0 = run_sa(1, VKN_RP_PLAN_ON, VKN_RP_SA_OFF), a1 = run_sa(2, VKN_RP_PLAN_ON, VKN_RP_SA_ON), a2 = run_sa(3, VKN_RP_PLAN_ON, VKN_RP_SA_VERIFY);
    vkn_rp_shadowarea_set(VKN_RP_SA_OFF, 1ull << 20);
    int diff = 0;
    for (int f = 0; f < FRAMES; f++) for (int k = 1; k < SA_RUNS; k++) for (int j = 0; j < 3; j++)
        if (g_sh[k][f][j] != g_sh[0][f][j]) { if (diff++ < 8) printf("FAIL shadowarea texels (image %d) after frame %d: run %d %016llx vs PLAN=0 %016llx\n", j, f, k,
                                                                     (unsigned long long)g_sh[k][f][j], (unsigned long long)g_sh[0][f][j]); }
    CHECK_EQ(diff, 0);
    for (int f = 1; f < FRAMES; f++) CHECK_EQ(g_sh[2][f][2], g_sh[2][0][2]);   // the cached page 3: as frame 0 left it, in every later frame
    for (int f = 1; f < FRAMES; f++) CHECK(g_sh[0][f][0] != g_sh[0][f - 1][0]);   // (the scenario changes the atlas every frame)
    // PLAN=0 / SHADOWAREA=0: no atlas census
    CHECK_EQ(p0.sa_inst, 0); CHECK_EQ(a0.sa_inst, 0); CHECK_EQ(p0.plan_narrowed, 0);
    // =1: atlas passes A, B a frame + C from frame 12; splits: A one a frame (page 7) + frame 5's whole draw; C past the cap
    CHECK_EQ(a1.sa_inst, 2 * FRAMES + (FRAMES - 12)); CHECK_EQ(a2.sa_inst, a1.sa_inst);
    CHECK(a1.sa_splits >= (uint64_t)FRAMES); CHECK(a1.sa_split_cap > 0); CHECK_EQ(a1.sa_hint, FRAMES); CHECK_EQ(a1.plan_grows, 0);
    CHECK_EQ(a1.sa_draw_norect, 1);
    CHECK(a1.sa_bytes < a1.sa_alt_bytes); CHECK(a1.sa_alt_bytes <= 2 * a1.sa_full_bytes);
    // the rules run alongside agree: the "4.2 would be" of =1 = the real 4.2 bytes of =2, the "pages would be" of =2 = the real bytes of =1
    CHECK_EQ(a1.sa_bytes, a2.sa_alt_bytes); CHECK_EQ(a1.sa_alt_bytes, a2.sa_bytes); CHECK_EQ(a1.sa_full_bytes, a2.sa_full_bytes);
    CHECK_EQ(a2.sa_splits, 0); CHECK_EQ(a2.begins, a0.begins); CHECK_EQ(a2.plan_grows, a0.plan_grows);
    CHECK((a1.model_load + a1.model_store) < (a0.model_load + a0.model_store));
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1; mk_depth_on = 1;
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    make_pipe();
    vkn_rp_shadowarea_set(VKN_RP_SA_OFF, 1ull << 20);   // [4.1] (the 4.2 scenario: as it was)
    const vkn_rp_stats d0 = run(VKN_RP_PLAN_OFF), d1 = run(VKN_RP_PLAN_ON), d2 = run(VKN_RP_PLAN_VERIFY);
    // the negative control: =1 with draws that lie about their rectangle - the narrowed area cuts them and the texels differ
    CHECK_EQ(mk_val_errors, 0);
    const int ve0 = mk_val_errors;
    g_lie = 1; memcpy(g_hash[3], g_hash[1], sizeof g_hash[1]); run(VKN_RP_PLAN_ON); g_lie = 0;
    CHECK(mk_val_errors > ve0); printf("negative control: the validator names %d commands outside the render area\n", mk_val_errors - ve0); mk_val_errors = ve0;   // (the mock's own check sees it too)
    { int lied = 0; for (int f = 0; f < FRAMES; f++) if (g_hash[1][f][0] != g_hash[0][f][0]) lied++; CHECK(lied > 0); printf("negative control: %d of %d frames differ\n", lied, FRAMES);
      memcpy(g_hash[1], g_hash[3], sizeof g_hash[1]); }
    int diff = 0;
    for (int f = 0; f < FRAMES; f++) for (int k = 0; k < 2; k++) {
        if (g_hash[1][f][k] != g_hash[0][f][k] || g_hash[2][f][k] != g_hash[0][f][k]) { if (diff++ < 8) printf("FAIL texels of image %d after frame %d: =0 %016llx =1 %016llx =2 %016llx\n", k, f,
                                                                            (unsigned long long)g_hash[0][f][k], (unsigned long long)g_hash[1][f][k], (unsigned long long)g_hash[2][f][k]); }
        if (f && k == 0) CHECK(g_hash[0][f][0] != g_hash[0][f - 1][0] || f >= 12);   // (the scenario changes the atlas every frame until the pages repeat)
    }
    CHECK_EQ(diff, 0);
    // =0: as package 2.4
    CHECK_EQ(d0.plan_narrowed, 0); CHECK_EQ(d0.plan_would, 0); CHECK_EQ(d0.plan_grows, 0);
    CHECK_EQ(d0.model_load, d0.model_full_load); CHECK_EQ(d0.model_store, d0.model_full_store);
    // =1: narrowed, grows (frames 6, 8, 9, 12..), backing off, bytes saved; one begin more per grow
    CHECK(d1.plan_narrowed >= 30); CHECK_EQ(d1.plan_grows, 2);   // frame 6 (the clear), frame 8: two in 16 begins - pass A backs off (frames 9, 12.. on the whole atlas)
    CHECK(d1.plan_backoff >= 1); CHECK_EQ(d1.plan_would, 0);
    CHECK(10 * (d1.model_load + d1.model_store) < 7 * (d1.model_full_load + d1.model_full_store));
    CHECK_EQ(d1.begins, d0.begins + d1.plan_grows); CHECK_EQ(d1.ends_why[VKN_RP_WHY_GROW], d1.plan_grows);
    CHECK(d1.plan_clear_only_narrowed == 0);
    // =2: the picture of 0, the prediction counted
    CHECK_EQ(d2.plan_narrowed, 0); CHECK_EQ(d2.plan_grows, 0); CHECK(d2.plan_would >= 30); CHECK(d2.plan_would_grow >= 3); CHECK(d2.model_would_saved > 0);
    CHECK_EQ(d2.begins, d0.begins); CHECK_EQ(d2.model_load, d2.model_full_load);
    // the census: three passes a frame (A, B, C) + grows; A ends by a barrier, B by a set change, C at the end of the recording
    CHECK_EQ(d0.begins, 3 * FRAMES); CHECK_EQ(d0.ends_why[VKN_RP_WHY_BARRIER], FRAMES); CHECK_EQ(d0.ends_why[VKN_RP_WHY_SET], FRAMES);
    CHECK_EQ(d0.ends_why[VKN_RP_WHY_CLOSE], FRAMES); CHECK_EQ(d0.reopen_why[VKN_RP_WHY_BARRIER], FRAMES); CHECK_EQ(d1.reopen_why[VKN_RP_WHY_BARRIER], FRAMES);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    test_sa();   // [4.1 29.11]
    vkn_mtf_fini();
    if (g_fails) { printf("vkn_rplan_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_rplan_test: %d checks passed\n", g_checks);
    return 0;
}
