// [ETERNAL route B] [5.17 30.11] Host test of DM_VK_NATIVE_RODEPTH (dm/gfx/vkn/vkn_rpass.h "the depth of a pass nobody writes is a READ-ONLY
// depth") against the mock Vulkan of tests/vkn_mock_vk.h: its validator replays every submit in queue order (layouts, pass pairing, and
// since 5.17 the feedback rule of Vulkan - the depth attachment of a subpass may be sampled in GENERAL only when no command of the subpass
// writes it), its DEPTH CONTENT MODEL executes the draws on the D16 texels, and its READER JOURNAL (mk_rdj_on) records, for every draw
// that samples the depth, the texels it sees as a TILE GPU shows them (an attachment of the open pass as memory held it at the begin).
//   The frame (one context, a 64x64 RGBA8 colour target + a 64x64 D16 depth, both drawn and the depth sampled as a texture):
//   opaque: a full depth clear (CLEAR load) and 3 depth writers W; an engine barrier; the transparent stream on the same targets:
//     N T T N T N N T  (N: depth test, no write, no sampling - an additive particle; T: depth test, no write, samples the depth - soft
//                       particles, glass); FBDEPTH (=0) ends the pass at the 1st, 3rd and 5th T (a non-reader before them);
//     W                (a decal writing depth after in-place reads: =1 ends the pass first; =0 leaves it - the validator names it);
//     T N T            (T after W: FBBREAK ends the pass as before; the second T: FBDEPTH ends at =0, kept at =1);
//     U T              (U: a depth writer that does not say - the shadow cache's kind: =1 ends the pass before it, its T then ends by
//                       FBDEPTH in every mode, the validator names U at =0);
//   then the next frame. Runs: RODEPTH = 0, 1, 2 on fresh images + a NEGATIVE CONTROL (=1 with a W that says "neither": the validator names
//   the write in the subpass, the reader journal differs from =0 and a tile GPU would see stale texels).
// Checks: the depth texels after every frame and the reader journal EQUAL in =0 / =1 / =2; passes a frame 8 / 6 / 8; ro_kept (=1) = the
// FBDEPTH ends it saved = ro_would (=2), the same model bytes; =1: no validator error, no read where a tile GPU and a sysmem GPU differ; =0
// and =2: 2 errors a frame (the old rules' sampled-and-written subpasses); layouts: the depth attachment GENERAL in the pass, at rest after.
// Ends with "vkn_rodepth_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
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
enum { NCTX = 1, FRAMES = 6, W = 64, H = 64 };
static const char *const k_ctx[NCTX] = {"EMISSIVE_BLEND"};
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
// the pipelines: W writes depth (test LESS), N tests only, T tests only and samples set 0 binding 0
enum { P_W, P_N, P_T, P_NUM };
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
    vkn_rp_info in; memset(&in, 0, sizeof in); in.ncolor = 1; in.color[0] = VK_FORMAT_R8G8B8A8_UNORM; in.depth = VK_FORMAT_D16_UNORM; in.samples = VK_SAMPLE_COUNT_1_BIT;
    const VkRenderPass rp = vkn_rp_compatible(&in); CHECK(rp != VK_NULL_HANDLE);
    const VkPipelineShaderStageCreateInfo st = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"};
    const VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    const VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dyn = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
    for (int k = 0; k < P_NUM; k++) {
        const VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE,
                                                          .depthWriteEnable = k == P_W, .depthCompareOp = VK_COMPARE_OP_LESS};
        const VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                                 .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                                 .pDynamicState = &dyn, .layout = k == P_T ? g_plt : g_pl0, .renderPass = rp};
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
// One engine draw as hle_etr_vkn_draw.c makes it: the feedback of what it samples (FBBREAK / FBDEPTH), what it writes said to the pass
// (vkn_rp_draw_ds - unless kind 'U'), the pass, the note of a depth write, then the commands. 'L': a liar (writes depth, says "neither").
static int g_lie;
static void draw(vkn_rp_rec *r, VkCommandBuffer cb, char kind, vkn_img *dep, VkDescriptorSet set, uint32_t salt) {
    const int writes = kind == 'W' || kind == 'U' || kind == 'L', reads = kind == 'T';
    if (reads) vkn_rp_feedback(r, dep);
    if (kind != 'U') vkn_rp_draw_ds(r, kind == 'L' ? 0 : writes);
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0);
    if (kind == 'W') vkn_rp_note_depth_write(r);   // (U: an unnoticed write - the ghost5 case; L: its word says no write)
    const VkViewport v = {0, 0, (float)info.w, (float)info.h, 0, 1}; const VkRect2D s = {{0, 0}, {info.w, info.h}};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe[writes ? P_W : reads ? P_T : P_N]);
    if (reads) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_plt, 0, 1, &set, 0, NULL);
    vkCmdSetViewport(cb, 0, 1, &v); vkCmdSetScissor(cb, 0, 1, &s);
    vkCmdDraw(cb, 3 + salt % 89, 1, 0, 0);
}
static void record(vkn_rp_rec *r, VkCommandBuffer cb, int f, vkn_img *col, vkn_img *dep, VkDescriptorSet set) {
    const vkn_rp_att c = {col, 0, 0, 0}, z = {dep, 0, 0, 0};
    vkn_rp_targets(r, 1, &c, &z);
    vkn_rp_clear_ds(r, 1, 1.0f, 0, 0);
    for (int k = 0; k < 3; k++) draw(r, cb, 'W', dep, set, (uint32_t)(f * 7 + k));
    vkn_rp_outside_why(r, VKN_RP_WHY_BARRIER);   // the engine's barrier between the opaque and the transparent part
    const char *seq = g_lie ? "NTTNTNNTLTNTUT" : "NTTNTNNTWTNTUT";
    for (int k = 0; seq[k]; k++) draw(r, cb, seq[k], dep, set, (uint32_t)(f * 13 + k + 3));
}
static uint64_t texels(vkn_img *im) {
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img);
    if (!o || !o->dpx) return 0;
    uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)o->dpx;
    for (size_t i = 0; i < (size_t)im->d.w * im->d.h * 2; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static VkImageLayout layout_of(VkImage img) { mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)img); pthread_mutex_lock(&mk_mu); const VkImageLayout l = o ? o->gpu_layout : VK_IMAGE_LAYOUT_MAX_ENUM; pthread_mutex_unlock(&mk_mu); return l; }
enum { RUNS = 4 };   // =0, =1, =2, the liar (=1)
static uint64_t g_hash[RUNS][FRAMES], g_jr[RUNS][512]; static uint32_t g_njr[RUNS]; static uint64_t g_serial[2]; static int g_verr[RUNS]; static uint64_t g_split[RUNS];
static vkn_rp_stats run(int k, int mode) {
    vkn_rp_rodepth_set(mode); CHECK_EQ(vkn_rp_rodepth(), mode);
    vkn_rp_rec *rec = vkn_rp_rec_new(0);
    vkn_img *col = mkimg(VK_FORMAT_R8G8B8A8_UNORM, RT, 800 + (uint64_t)k * 2), *dep = mkimg(VK_FORMAT_D16_UNORM, DS, 801 + (uint64_t)k * 2);
    CHECK(rec && col && dep);
    const VkDescriptorSet set = depth_set(dep);
    vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    const int ve0 = mk_val_errors; const uint64_t sp0 = mk_rd_split; mk_rdj_n = 0;
    for (int f = 0; f < FRAMES; f++) {
        const uint32_t slot = (uint32_t)f & 1;
        if (g_serial[slot]) CHECK(vkn_mtf_wait(g_serial[slot], UINT64_MAX));
        VkCommandBuffer cb = vkn_mtf_begin(0, slot); CHECK(cb != VK_NULL_HANDLE);
        vkn_rp_rec_begin(rec, cb, slot);
        record(rec, cb, f, col, dep, set);
        if (f == 0) {   // the layouts of the transparent pass: the depth attachment GENERAL (the feedback-loop layout), entered from / left in rest
            const vkn_rp_info *pi = vkn_rp_open_info(rec); CHECK(pi != NULL);
            mk_obj *o = pi ? mk_obj_of((uint64_t)(uintptr_t)pi->rp) : NULL;
            CHECK(o && o->rp.has_depth);
            if (o && o->rp.has_depth) {
                CHECK_EQ(o->rp.depth.layout, VK_IMAGE_LAYOUT_GENERAL);
                CHECK_EQ(o->rp.att[o->rp.depth.attachment].initialLayout, vkn_rp_rest(dep)); CHECK_EQ(o->rp.att[o->rp.depth.attachment].finalLayout, vkn_rp_rest(dep));
                CHECK_EQ(o->rp.att[o->rp.depth.attachment].loadOp, VK_ATTACHMENT_LOAD_OP_LOAD);
            }
        }
        vkn_rp_rec_close(rec); CHECK_EQ(vkn_mtf_end(0), 0); g_serial[slot] = vkn_mtf_queue(0);
        const uint64_t fs = vkn_mtf_queued(); CHECK_EQ(vkn_mtf_flush(), 0); CHECK(vkn_mtf_wait(fs, UINT64_MAX));
        g_hash[k][f] = texels(dep); CHECK(g_hash[k][f] != 0);
        CHECK_EQ(layout_of(dep->img), VK_IMAGE_LAYOUT_GENERAL); CHECK_EQ(layout_of(col->img), vkn_rp_rest(col));   // at rest after the submit
    }
    g_njr[k] = mk_rdj_n < 512 ? mk_rdj_n : 512; memcpy(g_jr[k], mk_rdj, sizeof(uint64_t) * g_njr[k]);
    g_verr[k] = mk_val_errors - ve0; mk_val_errors = ve0; g_split[k] = mk_rd_split - sp0;
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    vkn_rp_stats d; uint64_t *pd = (uint64_t *)&d; const uint64_t *p1 = (const uint64_t *)&s1, *p0 = (const uint64_t *)&s0;
    for (size_t i = 0; i < sizeof d / 8; i++) pd[i] = p1[i] - p0[i];
    printf("RODEPTH=%d%s: begins %llu (%.1f a frame), FBDEPTH ends %llu, FBBREAK ends %llu, kept %llu (%.3f MB), would keep %llu (%.3f MB), writer ends %llu, left %llu, "
           "said write %llu / neither %llu / nothing %llu; model load %.3f + store %.3f MB; reads %u, tile / sysmem split %llu, validator errors %d\n", mode, k == 3 ? " (the liar)" : "",
           (unsigned long long)d.begins, (double)d.begins / FRAMES, (unsigned long long)d.fb_dep_breaks, (unsigned long long)d.fb_breaks, (unsigned long long)d.ro_kept,
           d.ro_saved_bytes / 1048576.0, (unsigned long long)d.ro_would, d.ro_would_bytes / 1048576.0, (unsigned long long)d.ro_wr_ends, (unsigned long long)d.ro_wr_left,
           (unsigned long long)d.ro_decl_w, (unsigned long long)d.ro_decl_n, (unsigned long long)d.ro_undecl, d.model_load / 1048576.0, d.model_store / 1048576.0,
           g_njr[k], (unsigned long long)g_split[k], g_verr[k]);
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
    CHECK_EQ(vkn_rp_depth_general(), 1); CHECK_EQ(vkn_rp_fbbreak(), 1); CHECK_EQ(vkn_rp_fbdepth(), 1);
    CHECK_EQ(vkn_rp_rodepth(), 1); CHECK_EQ(vkn_rp_rodepth_acts(), 1);   // the default
    vkn_rp_depth_general_set(0); CHECK_EQ(vkn_rp_rodepth_acts(), 0); vkn_rp_depth_general_set(1);   // legacy depth layouts: no in-place read is legal, RODEPTH does nothing
    make_pipes();
    const vkn_rp_stats d0 = run(0, 0), d1 = run(1, 1), d2 = run(2, 2);
    g_lie = 1; const vkn_rp_stats dl = run(3, 1); g_lie = 0;
    vkn_rp_rodepth_set(1);
    // the picture: the depth after every frame and what every reader saw (as a tile GPU shows it) equal in =0 / =1 / =2
    int diff = 0;
    for (int f = 0; f < FRAMES; f++) if (g_hash[1][f] != g_hash[0][f] || g_hash[2][f] != g_hash[0][f]) { if (diff++ < 4) printf("FAIL depth after frame %d: =0 %016llx =1 %016llx =2 %016llx\n", f,
                                                                       (unsigned long long)g_hash[0][f], (unsigned long long)g_hash[1][f], (unsigned long long)g_hash[2][f]); }
    CHECK_EQ(diff, 0);
    for (int f = 1; f < FRAMES; f++) CHECK(g_hash[0][f] != g_hash[0][f - 1]);   // (the scenario changes the depth every frame)
    CHECK_EQ(g_njr[0], FRAMES * 7); CHECK_EQ(g_njr[1], g_njr[0]); CHECK_EQ(g_njr[2], g_njr[0]);   // 7 readers a frame
    int jd = 0; for (uint32_t i = 0; i < g_njr[0]; i++) if (g_jr[1][i] != g_jr[0][i] || g_jr[2][i] != g_jr[0][i]) jd++;
    CHECK_EQ(jd, 0);
    CHECK_EQ(g_split[0], 0); CHECK_EQ(g_split[1], 0); CHECK_EQ(g_split[2], 0);   // no read where a tile GPU and a sysmem GPU see other texels
    // the passes: opaque 1 + transparent 7 (=0, =2) / 5 (=1) a frame
    CHECK_EQ(d0.begins, 8 * FRAMES); CHECK_EQ(d2.begins, d0.begins); CHECK_EQ(d1.begins, 6 * FRAMES);
    CHECK_EQ(d0.fb_dep_breaks, 5 * FRAMES); CHECK_EQ(d2.fb_dep_breaks, d0.fb_dep_breaks); CHECK_EQ(d1.fb_dep_breaks, 1 * FRAMES);   // (=1: the T after U)
    CHECK_EQ(d0.fb_breaks, FRAMES); CHECK_EQ(d1.fb_breaks, FRAMES);   // (the T after W: FBBREAK as before)
    CHECK_EQ(d1.ro_kept, 4 * FRAMES); CHECK_EQ(d2.ro_would, d1.ro_kept); CHECK_EQ(d0.ro_kept + d0.ro_would + d2.ro_kept, 0);
    CHECK(d1.ro_saved_bytes > 0); CHECK_EQ(d2.ro_would_bytes, d1.ro_saved_bytes); CHECK_EQ(d0.ro_would_bytes, 0);
    CHECK_EQ(d1.ro_wr_ends, 2 * FRAMES); CHECK_EQ(d1.ro_wr_left, 0); CHECK_EQ(d0.ro_wr_left, FRAMES); CHECK_EQ(d2.ro_wr_left, 2 * FRAMES);   // (=0 counts only the writer that said so)
    CHECK_EQ(d1.ro_decl_w, 4 * FRAMES); CHECK_EQ(d1.ro_decl_n, 12 * FRAMES); CHECK_EQ(d1.ro_undecl, FRAMES); CHECK_EQ(d0.ro_decl_w + d0.ro_decl_n + d0.ro_undecl, 0);
    CHECK((d1.model_load + d1.model_store) < (d0.model_load + d0.model_store));
    CHECK_EQ(d0.model_load + d0.model_store, d2.model_load + d2.model_store);
    // the validator: =1 clean; =0 / =2: the sampled-and-written subpasses of the old rules (the W and the U after in-place reads)
    CHECK_EQ(g_verr[1], 0); CHECK_EQ(g_verr[0], 2 * FRAMES); CHECK_EQ(g_verr[2], 2 * FRAMES);
    // the negative control (a writer that says "neither"): the validator names it, the readers after it see other texels than =0 (a tile
    // GPU reads memory as of the begin; the sysmem GPU the write)
    CHECK(g_verr[3] > 0); CHECK(g_split[3] > 0);
    { int ld = 0; for (uint32_t i = 0; i < g_njr[3] && i < g_njr[0]; i++) if (g_jr[3][i] != g_jr[0][i]) ld++; CHECK(ld > 0);
      printf("negative control: the validator names %d commands, %llu reads split between a tile and a sysmem GPU, %d journal entries differ from =0\n", g_verr[3], (unsigned long long)g_split[3], ld); }
    (void)dl;
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    vkn_mtf_fini();
    if (g_fails) { printf("vkn_rodepth_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_rodepth_test: %d checks passed\n", g_checks);
    return 0;
}
