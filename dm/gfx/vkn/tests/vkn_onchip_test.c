// [ETERNAL route B] [5.3а 30.11] Host test of DM_VK_NATIVE_ONCHIP's store rule (dm/gfx/vkn/vkn_rpass.h "store part": an attachment a pass never
// writes begins STORE_OP_NONE; a write of it splits the pass first) against the mock Vulkan of tests/vkn_mock_vk.h: its validator replays every
// submit in queue order and since 5.3а names an attachment begun STORE_OP_NONE that a command of its pass writes (a draw with a colour write
// mask / depth or stencil writes, a clear, a CLEAR load); its DEPTH CONTENT MODEL executes the draws on the D16 texels and leaves garbage
// (0x5a5a) where a store is undefined (DONT_CARE, or NONE over a write); its READER JOURNAL records what every depth-sampling draw sees as a
// tile GPU shows it.
//   The frame (one context, 64x64; c0 c1 c2 RGBA8, d D16; 12 frames, the 4.2 history on):
//   pass A {c0, c1, d}: a full depth clear (CLEAR load) + W W W (depth writers that write c0 only - c1 is "the motion-vector target" of
//     an OPAQUE chunk without a moving object); frame 6: W V W (V writes c1 too: the rule splits the pass at V);
//   an engine barrier;
//   pass B {c2, d}: N T T N (N: depth test only; T: + samples the depth in place - 5.17 keeps it in the pass); frame 3: N W N N (W writes
//     the depth: split); frame 8: N, a partial depth clear inside the pass (split), N N;
//   a clear-only pass {c2, d}: a partial clear of c2 (the depth bound, untouched: NONE with no history);
//   frame 2 of the NEGATIVE CONTROL: pass B = N L T N (L writes the depth but says "neither").
// Runs on fresh images: ONCHIP = 0, 1, 2, 1 without the device's op (acts as 2), the negative control (=1).
// Checks: the depth texels after every frame and the reader journal EQUAL in every run but the control; the validator clean; =1: the pieces,
// attachments, splits, back-off and model bytes worked out in the comments below, the render pass objects' store ops; =2 / no op: no NONE
// store, the same predictions counted; the control: the validator names the write, the depth differs (the model's garbage).
// Ends with "vkn_onchip_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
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
enum { NCTX = 1, FRAMES = 12, W = 64, H = 64 };
static const char *const k_ctx[NCTX] = {"OPAQUE"};
static const char *const k_kind[2] = {"BeginRecording", "EndRecording"};
enum { RT = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
       DS = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };

static vkn_img *mkimg(VkFormat f, VkImageUsageFlags u, uint64_t id) {
    vkn_img_desc d; memset(&d, 0, sizeof d);
    d.type = VK_IMAGE_TYPE_2D; d.format = f; d.w = W; d.h = H; d.d = 1; d.layers = 1; d.levels = 1; d.samples = VK_SAMPLE_COUNT_1_BIT; d.usage = u;
    vkn_img *im = vkn_img_create(&d, id, NULL);
    if (im) vkn_img_bind(im);
    return im;
}
// The pipelines. Pass A (2 colour + depth): AW writes depth and c0 (c1's write mask 0 = "no output at location 1"), AV writes depth, c0 and c1.
// Pass B (1 colour + depth): BN depth test only, BT the same + samples the depth (set 0 binding 0), BW writes depth.
enum { P_AW, P_AV, P_BN, P_BT, P_BW, P_NUM };
static VkPipeline g_pipe[P_NUM]; static VkPipelineLayout g_pl0, g_plt; static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool; static VkSampler g_smp;
static void make_pipes(void) {
    const vkn_dev *d = vkn_device();
    const VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &lci, NULL, &g_pl0), VK_SUCCESS);
    const VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
    CHECK_EQ(vkCreateDescriptorSetLayout(d->dev, &dci, NULL, &g_dsl), VK_SUCCESS);
    const VkPipelineLayoutCreateInfo tci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &tci, NULL, &g_plt), VK_SUCCESS);
    const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16};
    const VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 16, .poolSizeCount = 1, .pPoolSizes = &ps};
    CHECK_EQ(vkCreateDescriptorPool(d->dev, &pci, NULL, &g_dpool), VK_SUCCESS);
    const VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    CHECK_EQ(vkCreateSampler(d->dev, &sci, NULL, &g_smp), VK_SUCCESS);
    static const uint32_t code[8] = {0x07230203, 0x00010000, 0, 1, 0, 0, 0, 0};
    const VkShaderModuleCreateInfo mci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof code, .pCode = code};
    VkShaderModule vs = VK_NULL_HANDLE; CHECK_EQ(vkCreateShaderModule(d->dev, &mci, NULL, &vs), VK_SUCCESS);
    vkn_rp_info ia_; memset(&ia_, 0, sizeof ia_); ia_.ncolor = 2; ia_.color[0] = ia_.color[1] = VK_FORMAT_R8G8B8A8_UNORM; ia_.depth = VK_FORMAT_D16_UNORM; ia_.samples = VK_SAMPLE_COUNT_1_BIT;
    vkn_rp_info ib_ = ia_; ib_.ncolor = 1; ib_.color[1] = VK_FORMAT_UNDEFINED;
    const VkRenderPass rpa = vkn_rp_compatible(&ia_), rpb = vkn_rp_compatible(&ib_); CHECK(rpa != VK_NULL_HANDLE && rpb != VK_NULL_HANDLE);
    const VkPipelineShaderStageCreateInfo st = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"};
    const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo iasm = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dyn = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
    for (int k = 0; k < P_NUM; k++) {
        const int a = k == P_AW || k == P_AV, dw = k == P_AW || k == P_AV || k == P_BW;
        const VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE,
                                                          .depthWriteEnable = (VkBool32)dw, .depthCompareOp = VK_COMPARE_OP_LESS};
        const VkPipelineColorBlendAttachmentState cba[2] = {{.colorWriteMask = 0xf}, {.colorWriteMask = k == P_AV ? 0xfu : 0u}};
        const VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = a ? 2u : 1u, .pAttachments = cba};
        const VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &iasm,
                                                 .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                                 .pDynamicState = &dyn, .layout = k == P_BT ? g_plt : g_pl0, .renderPass = a ? rpa : rpb};
        CHECK_EQ(vkCreateGraphicsPipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe[k]), VK_SUCCESS);
    }
}
static VkDescriptorSet depth_set(vkn_img *dep) {   // set 0 of T: the depth as a texture, in its resting layout (as the heap's descriptors)
    const vkn_dev *d = vkn_device();
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dpool, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
    VkDescriptorSet s = VK_NULL_HANDLE; CHECK_EQ(vkAllocateDescriptorSets(d->dev, &ai, &s), VK_SUCCESS);
    const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_D16_UNORM, .base_level = 0, .levels = 1, .base_layer = 0, .layers = 1, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT};
    const VkImageView v = vkn_img_view(dep, &vd); CHECK(v != VK_NULL_HANDLE);
    const VkDescriptorImageInfo ii = {g_smp, v, vkn_rp_rest(dep)};
    const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(d->dev, 1, &w, 0, NULL);
    return s;
}
// One engine draw as hle_etr_vkn_draw.c makes it: the feedback of what it samples, what it writes said to the pass (depth / stencil:
// vkn_rp_draw_ds, colour: vkn_rp_draw_cw), the pass, the note of a depth write, then the commands. 'L': writes depth, says "neither".
static VkRenderPass g_rp_seen[2][FRAMES]; static int g_frame;   // the pass object of pass A / B's first piece (frame f)
static void draw(vkn_rp_rec *r, VkCommandBuffer cb, char kind, int pass_a, vkn_img *dep, VkDescriptorSet set, uint32_t salt) {
    const int writes = kind == 'W' || kind == 'V' || kind == 'L', reads = kind == 'T';
    if (reads) vkn_rp_feedback(r, dep);
    vkn_rp_draw_ds(r, kind == 'L' ? 0 : writes);
    vkn_rp_draw_cw(r, kind == 'V' ? 0x3u : 0x1u);
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);
    if (writes && kind != 'L') vkn_rp_note_depth_write(r);
    if (!g_rp_seen[!pass_a][g_frame]) g_rp_seen[!pass_a][g_frame] = info.rp;
    const VkViewport v = {0, 0, (float)info.w, (float)info.h, 0, 1}; const VkRect2D s = {{0, 0}, {info.w, info.h}};
    const int p = pass_a ? (kind == 'V' ? P_AV : P_AW) : writes ? P_BW : reads ? P_BT : P_BN;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe[p]);
    if (reads) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_plt, 0, 1, &set, 0, NULL);
    vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &s);
    vkCmdDraw(cb, 3 + salt % 89, 1, 0, 0);
}
static int g_lie;
static void record(vkn_rp_rec *r, VkCommandBuffer cb, int f, vkn_img *const *col, vkn_img *dep, VkDescriptorSet set) {
    g_frame = f;
    const vkn_rp_att ca[2] = {{col[0], 0, 0, 0}, {col[1], 0, 0, 0}}, cbb = {col[2], 0, 0, 0}, z = {dep, 0, 0, 0};
    vkn_rp_targets(r, 2, ca, &z);   // pass A
    vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);
    const char *a = f == 6 ? "WVW" : "WWW";
    for (int k = 0; a[k]; k++) draw(r, cb, a[k], 1, dep, set, (uint32_t)(f * 7 + k));
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);   // the engine's barrier
    vkn_rp_targets(r, 1, &cbb, &z);   // pass B
    const char *b = g_lie && f == 2 ? "NLTN" : f == 3 ? "NWNN" : f == 8 ? "N*NN" : "NTTN";
    for (int k = 0; b[k]; k++) {
        if (b[k] == '*') { vkn_rp_scissor(r, 8, 8, 24, 24); vkn_rp_clear_ds(r, 1, 0.75f, 0, 0); vkn_rp_scissor_reset(r); continue; }   // a partial depth clear in the open pass
        draw(r, cb, b[k], 0, dep, set, (uint32_t)(f * 13 + k + 3));
    }
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);
    vkn_rp_scissor(r, 4, 4, 16, 16); const VkClearColorValue cv = {{0.25f, 0.5f, 0.75f, 1.0f}}; vkn_rp_clear_color(r, 0, &cv, 0xf); vkn_rp_scissor_reset(r);
    vkn_rp_outside_why(r, VKN_RP_WHY_OTHER);   // the partial clear runs as a clear-only pass: {c2, d}, the depth untouched
}
static uint64_t texels(vkn_img *im) {
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img);
    if (!o || !o->dpx) return 0;
    uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)o->dpx;
    for (size_t i = 0; i < (size_t)im->d.w * im->d.h * 2; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static VkAttachmentStoreOp store_of(VkRenderPass rp, uint32_t att) { mk_obj *o = rp ? mk_obj_of((uint64_t)(uintptr_t)rp) : NULL; return o && att < o->rp.natt ? o->rp.att[att].storeOp : VK_ATTACHMENT_STORE_OP_MAX_ENUM; }
static VkAttachmentStoreOp sstore_of(VkRenderPass rp, uint32_t att) { mk_obj *o = rp ? mk_obj_of((uint64_t)(uintptr_t)rp) : NULL; return o && att < o->rp.natt ? o->rp.att[att].stencilStoreOp : VK_ATTACHMENT_STORE_OP_MAX_ENUM; }
enum { RUNS = 5 };   // =0, =1, =2, =1 without the op, the liar (=1)
static uint64_t g_hash[RUNS][FRAMES], g_jr[RUNS][512]; static uint32_t g_njr[RUNS]; static uint64_t g_serial[2]; static int g_verr[RUNS]; static uint64_t g_none_seen[RUNS];
static VkRenderPass g_rps[RUNS][2][FRAMES];
static vkn_rp_stats run(int k, int mode, int have) {
    vkn_rp_wstore_set(mode, have); CHECK_EQ(vkn_rp_wstore(), mode); CHECK_EQ(vkn_rp_wstore_acts(), mode == 1 && have);
    memset(g_rp_seen, 0, sizeof g_rp_seen);
    vkn_rp_rec *rec = vkn_rp_rec_new(0);
    vkn_img *col[3], *dep;
    for (int i = 0; i < 3; i++) col[i] = mkimg(VK_FORMAT_R8G8B8A8_UNORM, RT, 900 + (uint64_t)k * 4 + (uint64_t)i);
    dep = mkimg(VK_FORMAT_D16_UNORM, DS, 903 + (uint64_t)k * 4);
    CHECK(rec && col[0] && col[1] && col[2] && dep);
    const VkDescriptorSet set = depth_set(dep);
    vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    const int ve0 = mk_val_errors; const uint64_t sn0 = mk_store_none; mk_rdj_n = 0;
    for (int f = 0; f < FRAMES; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        if (g_serial[slot]) CHECK(vkn_mtf_wait(g_serial[slot], UINT64_MAX));
        VkCommandBuffer cb = vkn_mtf_begin(0, slot); CHECK(cb != VK_NULL_HANDLE);
        vkn_rp_rec_begin(rec, cb, slot);
        record(rec, cb, f, col, dep, set);
        vkn_rp_rec_close(rec); CHECK_EQ(vkn_mtf_end(0), 0); g_serial[slot] = vkn_mtf_queue(0);
        const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
        g_hash[k][f] = texels(dep); CHECK(g_hash[k][f] != 0);
    }
    memcpy(g_rps[k], g_rp_seen, sizeof g_rp_seen);
    g_njr[k] = mk_rdj_n < 512 ? mk_rdj_n : 512; memcpy(g_jr[k], mk_rdj, sizeof(uint64_t) * g_njr[k]);
    g_verr[k] = mk_val_errors - ve0; mk_val_errors = ve0; g_none_seen[k] = mk_store_none - sn0;
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    vkn_rp_stats d; uint64_t *pd = (uint64_t *)&d; const uint64_t *p1 = (const uint64_t *)&s1, *p0 = (const uint64_t *)&s0;
    for (size_t i = 0; i < sizeof d / 8; i++) pd[i] = p1[i] - p0[i];
    printf("ONCHIP=%d%s%s: begins %llu, NONE pieces %llu (colour %llu, depth %llu), saved %llu B, splits %llu, back-off begins %llu; =2 would: pieces %llu, %llu B, splits %llu; "
           "model load %llu + store %llu B; colour said %llu / not %llu; late %llu; NONE attachments the validator saw %llu, validator errors %d\n",
           mode, have ? "" : " (no op)", k == 4 ? " (the liar)" : "", (unsigned long long)d.begins, (unsigned long long)d.ws_pieces, (unsigned long long)d.ws_none_col,
           (unsigned long long)d.ws_none_ds, (unsigned long long)d.ws_saved_bytes, (unsigned long long)d.ws_splits, (unsigned long long)d.ws_backoff,
           (unsigned long long)d.ws_would_pieces, (unsigned long long)d.ws_would_bytes, (unsigned long long)d.ws_would_splits, (unsigned long long)d.model_load,
           (unsigned long long)d.model_store, (unsigned long long)d.ws_cw_said, (unsigned long long)d.ws_cw_unsaid, (unsigned long long)d.ws_late,
           (unsigned long long)g_none_seen[k], g_verr[k]);
    return d;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1; mk_fence_hold = 1; mk_depth_on = 1; mk_rdj_on = 1;
    const uint8_t fl[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = NCTX, .ctx_name = k_ctx, .nkind = 2, .kind_name = k_kind, .kind_flags = fl};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = NCTX, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 256ull << 20, .chunk_mb = 32, .max_samplers = 8};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    CHECK_EQ(vkn_rp_wstore(), 0); CHECK_EQ(vkn_rp_wstore_acts(), 0);   // the core's default: off (the game side sets it)
    vkn_rp_plan_set(VKN_RP_PLAN_ON);   // the history (the game's default)
    CHECK_EQ(vkn_rp_rodepth_acts(), 1);
    make_pipes();
    const vkn_rp_stats d0 = run(0, 0, 1), d1 = run(1, 1, 1), d2 = run(2, 2, 1), dn = run(3, 1, 0);
    g_lie = 1; const vkn_rp_stats dl = run(4, 1, 1); g_lie = 0;
    vkn_rp_wstore_set(0, 0);
    // the picture: the depth after every frame and what every reader saw equal in =0 / =1 / =2 / no op
    int diff = 0;
    for (int f = 0; f < FRAMES; f++) for (int k = 1; k < 4; k++) if (g_hash[k][f] != g_hash[0][f]) { if (diff++ < 4) printf("FAIL depth after frame %d: run %d %016llx, =0 %016llx\n", f, k,
                                                                                                   (unsigned long long)g_hash[k][f], (unsigned long long)g_hash[0][f]); }
    CHECK_EQ(diff, 0);
    for (int f = 1; f < FRAMES; f++) CHECK(g_hash[0][f] != g_hash[0][f - 1]);   // (the scenario changes the depth every frame)
    CHECK(g_njr[0] > 0);
    for (int k = 1; k < 4; k++) { CHECK_EQ(g_njr[k], g_njr[0]); int jd = 0; for (uint32_t i = 0; i < g_njr[0] && i < g_njr[k]; i++) if (g_jr[k][i] != g_jr[0][i]) jd++; CHECK_EQ(jd, 0); }
    // the validator: clean in every exact run
    for (int k = 0; k < 4; k++) CHECK_EQ(g_verr[k], 0);
    // =0: nothing; =2 / no op: no NONE store (the pass objects, the validator), the predictions counted
    CHECK_EQ(d0.ws_pieces + d0.ws_would_pieces + d0.ws_splits + d0.ws_would_splits + d0.ws_cw_said, 0);
    CHECK_EQ(g_none_seen[0], 0); CHECK_EQ(g_none_seen[2], 0); CHECK_EQ(g_none_seen[3], 0);
    CHECK_EQ(d2.ws_pieces + d2.ws_splits + d2.ws_saved_bytes, 0); CHECK_EQ(dn.ws_pieces + dn.ws_splits + dn.ws_saved_bytes, 0);
    // =1, worked out: pass A's c1 is NONE where its last instances did not write it and 2 are known - frames 2..5, frame 6 (its first piece:
    // V splits it), frame 11 (frames 7..10 remember frame 6's write) = 6 colour attachments; pass B's depth: frames 2, 3 (W splits), 8 (the
    // clear splits; frames 4..7 remember frame 3's write) = 3; the 2 splits of pass B in 16 instances = back-off: frames 9..11 = 3 begins;
    // the clear-only pass: the depth NONE every frame (no history: it writes its clears and nothing else) = 12
    CHECK_EQ(d1.ws_none_col, 6); CHECK_EQ(d1.ws_none_ds, 3 + FRAMES); CHECK_EQ(d1.ws_pieces, 6 + 3 + FRAMES);
    CHECK_EQ(d1.ws_splits, 3); CHECK_EQ(d1.ws_backoff, 3); CHECK_EQ(d1.ws_late, 0);
    CHECK_EQ(d1.begins, d0.begins + 3);   // (each split = one begin more)
    // bytes: c1 4 B x 64 x 64 x 6 + pass B depth 2 B x 64 x 64 x 3 + the clear-only pass's depth 2 B x its area (the 16x16 clear on the 32 grid: 32 x 32) x 12
    CHECK_EQ(d1.ws_saved_bytes, 4 * W * H * 6 + 2 * W * H * 3 + 2 * 32 * 32 * FRAMES);
    // the model's stores: =0's, less what NONE saved, plus every store of the pieces a split opened (frame 6: c0 + c1 + depth 10 B a texel;
    // frames 3, 8: c2 + depth 6 B)
    CHECK_EQ(d1.model_store, d0.model_store - d1.ws_saved_bytes + (10 + 6 + 6) * W * H); CHECK(d1.model_store < d0.model_store);
    CHECK_EQ(g_none_seen[1], d1.ws_none_col + d1.ws_none_ds);   // every NONE attachment reached the GPU's replay
    // =2 counts the same predictions without acting: the same pieces and splits; its bytes leave out the predictions a write dropped
    CHECK_EQ(d2.ws_would_pieces, d1.ws_pieces); CHECK_EQ(d2.ws_would_splits, d1.ws_splits);
    CHECK_EQ(d2.ws_would_bytes, 4 * W * H * 5 + 2 * W * H * 1 + 2 * 32 * 32 * FRAMES);
    CHECK_EQ(dn.ws_would_pieces, d2.ws_would_pieces); CHECK_EQ(dn.ws_would_bytes, d2.ws_would_bytes);
    CHECK_EQ(d2.model_store, d0.model_store);
    // the colour writes were said by every draw (3 + 4 a frame) in the acting runs
    CHECK_EQ(d1.ws_cw_said, FRAMES * 7 - 1); CHECK_EQ(d1.ws_cw_unsaid, 0);   // (frame 8's pass B has 3 draws + the clear)
    // the pass objects: pass A of frame 2 stores c1 NONE (c0, depth STORE); pass B of frame 2 stores the depth NONE (both aspects of the
    // description: D16 has no stencil - its stencil op is DONT_CARE); frame 0 learns (STORE everywhere); frames 9..11 of pass B: back-off
    CHECK_EQ(store_of(g_rps[1][0][2], 1), VK_ATTACHMENT_STORE_OP_NONE); CHECK_EQ(store_of(g_rps[1][0][2], 0), VK_ATTACHMENT_STORE_OP_STORE);
    CHECK_EQ(store_of(g_rps[1][0][2], 2), VK_ATTACHMENT_STORE_OP_STORE);
    CHECK_EQ(store_of(g_rps[1][1][2], 1), VK_ATTACHMENT_STORE_OP_NONE); CHECK_EQ(sstore_of(g_rps[1][1][2], 1), VK_ATTACHMENT_STORE_OP_DONT_CARE);
    CHECK_EQ(store_of(g_rps[1][1][2], 0), VK_ATTACHMENT_STORE_OP_STORE);
    CHECK_EQ(store_of(g_rps[1][0][0], 1), VK_ATTACHMENT_STORE_OP_STORE); CHECK_EQ(store_of(g_rps[1][1][0], 1), VK_ATTACHMENT_STORE_OP_STORE);
    CHECK_EQ(store_of(g_rps[1][1][10], 1), VK_ATTACHMENT_STORE_OP_STORE);
    CHECK_EQ(store_of(g_rps[2][0][2], 1), VK_ATTACHMENT_STORE_OP_STORE); CHECK_EQ(store_of(g_rps[3][1][2], 1), VK_ATTACHMENT_STORE_OP_STORE);
    // the negative control: L writes the depth in a pass begun NONE - the validator names it, the depth after the frame is undefined (garbage)
    CHECK(g_verr[4] > 0); CHECK(g_hash[4][2] != g_hash[0][2]);
    printf("negative control: the validator names %d commands, depth after frame 2 %016llx (=0 %016llx)\n", g_verr[4], (unsigned long long)g_hash[4][2], (unsigned long long)g_hash[0][2]);
    (void)dl;
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_mtf_fini();
    if (g_fails) { printf("vkn_onchip_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_onchip_test: %d checks passed\n", g_checks);
    return 0;
}
