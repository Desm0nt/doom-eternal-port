// [ETERNAL nrec] S1a of docs/NVN_NATIVE_DRIVER_PLAN_2026-11-05.md: pipelines by shaders, the fixed-function state dynamic (DM_GFX_PIPE_SHADERS).
// Textually included by xbg_game.cpp after BindCache / bind_cache_reset (needs State, BindCache, cfg, pipeline_cache, pipeguard, bias_constant,
// xbg_logf, ctl_num). Translation thread only.
//
// Where the Switch does it: NVN binds a program (nvnCommandBufferBindProgram) and sets each piece of fixed-function state with its own
// method (blend, depth-stencil, polygon, multisample, vertex attributes / streams); nothing is "baked". Today every distinct combination
// of those states is its own VkPipeline (the pipeline memo key holds the raw state slices): ~1017 binds a heavy frame, and a pipeline bind
// makes Turnip re-emit every draw-state group (tu_CmdBindPipeline -> TU_CMD_DIRTY_DRAW_STATE, plan §4.1).
// Here (DM_GFX_PIPE_SHADERS=1, needs vulkan_present.cpp's dm_vk_dynall: VK_EXT_extended_dynamic_state 1/2/3 + vertex_input_dynamic_state):
//  - draw() builds its VkGraphicsPipelineCreateInfo as before (only on a pipeline memo miss: the memo key still decides when the state
//    changed), then instead of looking a full pipeline up it takes the values out of the create info (Vals: cull, front face, topology,
//    polygon mode, depth test / write / compare / bounds test, stencil test / ops, depth bias enable, depth clamp, rasterizer discard,
//    primitive restart, alpha to coverage, per-attachment blend enable / equation / write mask, vertex bindings + attributes) and looks
//    up a pipeline by Key: shader stage modules (+ specialization), pipeline layout, render pass + subpass, samples, colour attachment
//    count, tessellation patch size. That pipeline has all of the above dynamic (canonical values in its create info), plus the core
//    dynamic states (viewport, scissor, blend constants, stencil masks / reference, depth bias, depth bounds, line width).
//  - the bind site sets only the values that differ from what this command buffer holds (Cache in BindCache::dall; any static pipeline
//    bound in between, a new command buffer or a bind cache reset make the next dynall draw set everything).
// The values come out of the same create info the old path hashes, so the translation of NVN state is the old code's; what is new is the
// dynamic-state plumbing (and Turnip's handling of it: plan R1/R2). Not used for (they keep today's pipelines): the record thread
// (vkrec::on), capture runs, DM_GFX_OCC_BATCH counting variants, DM_GFX_FCACHE plans, DM_GFX_STAGE_SETS=3, pipeline statistics runs.
// Not yet (S1b): dynamic rendering instead of render passes / framebuffers, GPL libraries + fast link, a warm list for these pipelines
// (a first run compiles at first use; Turnip's pipeline cache file keeps the binaries for the next run).
// Verify (DM_GFX_PIPE_SHADERS=2): dynall draws never take the pipeline memo's fast block; when the memo key equals the previous draw's
// (the case the fast block would reuse the previous values for) the freshly extracted values are compared with the reused ones:
// 【红】NVN dynall verify on a difference, with the group. Counts in the NVN PERF dynall line.
// NVN PERF dynall per frame: draws (dynall) / static (draws that kept today's pipelines while the switch is on, by reason), binds,
// pipelines (live objects), creates + ms (this window), vkCmdSet* calls by group, verify checks / bad.
#pragma once
#include <shared_mutex>

namespace dynall {
int mode = -1; bool loaded = false;   // 0 off, 1 on, 2 verify (the device needs the extensions: DM_GFX_PIPE_SHADERS>0 in the env at boot; then live 0/1/2); loaded: entry points found
PFN_vkCmdSetCullModeEXT p_cull = nullptr; PFN_vkCmdSetFrontFaceEXT p_front = nullptr; PFN_vkCmdSetPrimitiveTopologyEXT p_topo = nullptr;
PFN_vkCmdSetDepthTestEnableEXT p_dt = nullptr; PFN_vkCmdSetDepthWriteEnableEXT p_dw = nullptr; PFN_vkCmdSetDepthCompareOpEXT p_dcmp = nullptr;
PFN_vkCmdSetDepthBoundsTestEnableEXT p_dbt = nullptr; PFN_vkCmdSetStencilTestEnableEXT p_st = nullptr; PFN_vkCmdSetStencilOpEXT p_sop = nullptr;
PFN_vkCmdSetRasterizerDiscardEnableEXT p_discard = nullptr; PFN_vkCmdSetDepthBiasEnableEXT p_bias_en = nullptr; PFN_vkCmdSetPrimitiveRestartEnableEXT p_restart = nullptr;
PFN_vkCmdSetPolygonModeEXT p_poly = nullptr; PFN_vkCmdSetDepthClampEnableEXT p_clamp = nullptr; PFN_vkCmdSetAlphaToCoverageEnableEXT p_a2c = nullptr;
PFN_vkCmdSetColorBlendEnableEXT p_ben = nullptr; PFN_vkCmdSetColorBlendEquationEXT p_beq = nullptr; PFN_vkCmdSetColorWriteMaskEXT p_wm = nullptr;
PFN_vkCmdSetVertexInputEXT p_vi = nullptr; PFN_vkCmdSetDepthBounds p_bounds = nullptr;
enum Grp { S_RAST, S_TOPO, S_DS, S_STENCIL, S_BLEND, S_VI, S_CORE, S_BOUNDS, S_N };
static const char *const grp_names[S_N] = { "rast", "topo", "ds", "stencil_op", "blend", "vi", "core", "bounds" };
enum Why { W_VKREC, W_CAPTURE, W_OCCB, W_FCACHE, W_STAGESETS, W_PSTAT, W_N };
static const char *const why_names[W_N] = { "vkrec", "capture", "occb", "fcache", "stagesets", "pstat" };
uint64_t draws = 0, binds = 0, creates = 0, create_ns = 0, create_max_ns = 0, sets[S_N] = {}, statics[W_N] = {}, v_checks = 0, v_bad = 0, v_bad_total = 0;

// The values a dynall pipeline leaves to the command buffer (taken from the create info the old path built). memset 0 before filling:
// compared with memcmp.
struct Vals {
    uint32_t cull, front, topo, poly, dcmp;
    uint32_t bias_en, clamp, discard, restart, dt, dw, dbt, st, a2c;
    uint32_t sf[4], sb[4];   // fail, pass, depth fail, compare (the masks / reference are core dynamic, from the State at the bind)
    float bounds[2];
    uint32_t natt; VkBool32 ben[8]; VkColorBlendEquationEXT eq[8]; VkColorComponentFlags wm[8];
    uint32_t nvb, nva; VkVertexInputBindingDescription2EXT vb[16]; VkVertexInputAttributeDescription2EXT va[16];
};
Vals cur; bool cur_ok = false;   // the values of the draw that stored the pipeline memo key last (pipe_memo_dyn): a fast-block hit reuses them

struct Key { VkShaderModule mod[5]; uint32_t stage[5]; uint64_t spec; VkPipelineLayout layout; VkRenderPass pass; uint32_t subpass, samples, ncolor, patch, nstage, topo, smask; uint64_t baked; };   // smask / baked: [ETERNAL nrec6] DM_GFX_DYNALL_STATIC groups and a hash of their values   // topo: the topology class (its list topology)
struct KeyHash { size_t operator()(const Key &k) const { const uint8_t *b = reinterpret_cast<const uint8_t*>(&k); uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < sizeof k; i++) h = (h ^ b[i]) * 1099511628211ull; return size_t(h ^ (h >> 29)); } };
struct KeyEq { bool operator()(const Key &a, const Key &b) const { return !memcmp(&a, &b, sizeof a); } };
std::unordered_map<Key, VkPipeline, KeyHash, KeyEq> pipes;
// [ETERNAL nrec] S6b: recording threads read `pipes` under pipes_mu (shared); the translation thread is the only writer (unique lock around every change;
// its own reads need no lock). pipes_gen moves when an entry goes (eviction / clear: the pipeline is destroyed after the recording slot): a block recorded
// with an older generation is not stitched (its pipelines may be gone), the submit falls back.
std::shared_mutex pipes_mu; std::atomic<uint64_t> pipes_gen{1};
inline bool find_shared(const Key &k, VkPipeline &out, uint64_t &gen) { std::shared_lock<std::shared_mutex> l(pipes_mu); gen = pipes_gen.load(std::memory_order_acquire); auto f = pipes.find(k); if (f == pipes.end()) return false; out = f->second; return true; }

// The BindCache side (BindCache::dall says whether this is valid for the command buffer the bind cache follows).
struct Cache { Vals v; float blend[4], bias[3]; uint32_t cmp[2], wr[2], ref[2]; };
Cache cache;

// [ETERNAL nrec6] DM_GFX_DYNALL_STATIC=<mask> (default 0, live via DM_CTL; plan R1): the groups in the mask go back into the dynall pipeline (baked from the old
// path's create info, part of the key) instead of being dynamic: 1 rast (cull, front face, polygon mode, depth bias enable, depth clamp, rasterizer discard,
// alpha to coverage), 2 topo (topology, primitive restart), 4 ds (depth test / write / compare, depth bounds test enable, stencil test enable), 8 stencil ops,
// 16 depth bounds, 32 blend (enable, equation, write mask), 64 vertex input. Bisects the PIPE_SHADERS=1 flicker to a group on the device in one session; 127 =
// every group baked (only the core dynamic state stays dynamic). A change empties the front map (new pipelines by the new keys; the old ones stay cached).
uint32_t smask = 0; uint64_t smask_ctl = ~0ull; void clear();
inline uint32_t static_mask() { const uint64_t g = ctl_gen.load(std::memory_order_acquire); if (g != smask_ctl) { smask_ctl = g; const uint32_t m = uint32_t(ctl_num("DM_GFX_DYNALL_STATIC", 0)) & 127u;
        if (m != smask) { xbg_logf("NVN dynall DM_GFX_DYNALL_STATIC=%#x (baked groups: rast 1 topo 2 ds 4 stencil 8 bounds 16 blend 32 vi 64)", m); smask = m; clear(); pipe_memo_valid = false; bind_cache.dall = false; dynst::pod_clear(); } } return smask; }   // the memo / POD map / this buffer's values may hold pipelines of the old mask

bool init() {
    if (mode >= 0) return mode > 0;
    const int want = int(std::clamp(ctl_num("DM_GFX_PIPE_SHADERS", 0), 0ll, 2ll)); const bool dev = &dm_vk_dynall && dm_vk_dynall;
    mode = 0;
    if (dev) {
        auto get = [](const char *n) { return vkGetDeviceProcAddr(cfg.device, n); };
        p_cull = (PFN_vkCmdSetCullModeEXT)get("vkCmdSetCullModeEXT"); p_front = (PFN_vkCmdSetFrontFaceEXT)get("vkCmdSetFrontFaceEXT"); p_topo = (PFN_vkCmdSetPrimitiveTopologyEXT)get("vkCmdSetPrimitiveTopologyEXT");
        p_dt = (PFN_vkCmdSetDepthTestEnableEXT)get("vkCmdSetDepthTestEnableEXT"); p_dw = (PFN_vkCmdSetDepthWriteEnableEXT)get("vkCmdSetDepthWriteEnableEXT"); p_dcmp = (PFN_vkCmdSetDepthCompareOpEXT)get("vkCmdSetDepthCompareOpEXT");
        p_dbt = (PFN_vkCmdSetDepthBoundsTestEnableEXT)get("vkCmdSetDepthBoundsTestEnableEXT"); p_st = (PFN_vkCmdSetStencilTestEnableEXT)get("vkCmdSetStencilTestEnableEXT"); p_sop = (PFN_vkCmdSetStencilOpEXT)get("vkCmdSetStencilOpEXT");
        p_discard = (PFN_vkCmdSetRasterizerDiscardEnableEXT)get("vkCmdSetRasterizerDiscardEnableEXT"); p_bias_en = (PFN_vkCmdSetDepthBiasEnableEXT)get("vkCmdSetDepthBiasEnableEXT"); p_restart = (PFN_vkCmdSetPrimitiveRestartEnableEXT)get("vkCmdSetPrimitiveRestartEnableEXT");
        p_poly = (PFN_vkCmdSetPolygonModeEXT)get("vkCmdSetPolygonModeEXT"); p_clamp = (PFN_vkCmdSetDepthClampEnableEXT)get("vkCmdSetDepthClampEnableEXT"); p_a2c = (PFN_vkCmdSetAlphaToCoverageEnableEXT)get("vkCmdSetAlphaToCoverageEnableEXT");
        p_ben = (PFN_vkCmdSetColorBlendEnableEXT)get("vkCmdSetColorBlendEnableEXT"); p_beq = (PFN_vkCmdSetColorBlendEquationEXT)get("vkCmdSetColorBlendEquationEXT"); p_wm = (PFN_vkCmdSetColorWriteMaskEXT)get("vkCmdSetColorWriteMaskEXT");
        p_vi = (PFN_vkCmdSetVertexInputEXT)get("vkCmdSetVertexInputEXT"); p_bounds = (PFN_vkCmdSetDepthBounds)get("vkCmdSetDepthBounds");
        const bool all = p_cull && p_front && p_topo && p_dt && p_dw && p_dcmp && p_dbt && p_st && p_sop && p_discard && p_bias_en && p_restart && p_poly && p_clamp && p_a2c && p_ben && p_beq && p_wm && p_vi && p_bounds;
        dynst::pblend = (PFN_vkCmdSetBlendConstants)get("vkCmdSetBlendConstants"); dynst::pcmp = (PFN_vkCmdSetStencilCompareMask)get("vkCmdSetStencilCompareMask"); dynst::pwr = (PFN_vkCmdSetStencilWriteMask)get("vkCmdSetStencilWriteMask");
        dynst::pref = (PFN_vkCmdSetStencilReference)get("vkCmdSetStencilReference"); dynst::pbias = (PFN_vkCmdSetDepthBias)get("vkCmdSetDepthBias"); dynst::plw = (PFN_vkCmdSetLineWidth)get("vkCmdSetLineWidth");
        loaded = all && dynst::pblend && dynst::pcmp && dynst::pwr && dynst::pref && dynst::pbias && dynst::plw; if (loaded) mode = want; }
    xbg_logf("NVN dynall DM_GFX_PIPE_SHADERS=%d (pipelines by shaders + render pass, fixed-function state dynamic; 2 verify) device=%d -> %s", want, int(dev), mode ? (mode == 2 ? "on (verify)" : "on") : want ? "OFF (device extensions or entry points missing)" : "off");
    return mode > 0; }
inline bool on() { return mode < 0 ? init() : mode > 0; }
// DM_CTL (translation thread, at a guest submit): 0 / 1 / 2 when the device came up with the extensions. Draws from now; a pipeline memo entry of the other kind is
// never reused across the switch (pipe_memo_dyn), static pipelines invalidate the dynamic values (BindCache::dall).
const char *live(long long n) { init(); if (!loaded) return "REFUSED (the device was created without the dynamic-state extensions: set DM_GFX_PIPE_SHADERS=1 in the env file at boot)";
    mode = int(std::clamp(n, 0ll, 2ll)); return mode == 2 ? "applied (verify)" : mode ? "applied" : "applied (off: today's pipelines)"; }

// The dynamic values out of the old path's create info + vertex lists (bindings: ascending binding order; attributes as built).
void vals_of(Vals &v, const VkGraphicsPipelineCreateInfo &ci, const std::vector<VkVertexInputBindingDescription> &b, const std::vector<VkVertexInputAttributeDescription> &a) {
    memset(&v, 0, sizeof v);
    const VkPipelineRasterizationStateCreateInfo &rs = *ci.pRasterizationState; const VkPipelineDepthStencilStateCreateInfo &ds = *ci.pDepthStencilState;
    v.cull = rs.cullMode; v.front = rs.frontFace; v.poly = rs.polygonMode; v.bias_en = rs.depthBiasEnable; v.clamp = rs.depthClampEnable; v.discard = rs.rasterizerDiscardEnable;
    v.topo = ci.pInputAssemblyState->topology; v.restart = ci.pInputAssemblyState->primitiveRestartEnable;
    v.dt = ds.depthTestEnable; v.dw = ds.depthWriteEnable; v.dcmp = ds.depthCompareOp; v.dbt = ds.depthBoundsTestEnable; v.st = ds.stencilTestEnable;
    v.sf[0] = ds.front.failOp; v.sf[1] = ds.front.passOp; v.sf[2] = ds.front.depthFailOp; v.sf[3] = ds.front.compareOp;
    v.sb[0] = ds.back.failOp; v.sb[1] = ds.back.passOp; v.sb[2] = ds.back.depthFailOp; v.sb[3] = ds.back.compareOp;
    v.bounds[0] = ds.minDepthBounds; v.bounds[1] = ds.maxDepthBounds;
    v.a2c = ci.pMultisampleState->alphaToCoverageEnable;
    const VkPipelineColorBlendStateCreateInfo &cb = *ci.pColorBlendState; v.natt = std::min<uint32_t>(cb.attachmentCount, 8);
    for (uint32_t i = 0; i < v.natt; i++) { const VkPipelineColorBlendAttachmentState &s = cb.pAttachments[i]; v.ben[i] = s.blendEnable; v.wm[i] = s.colorWriteMask;
        v.eq[i] = VkColorBlendEquationEXT{ s.srcColorBlendFactor, s.dstColorBlendFactor, s.colorBlendOp, s.srcAlphaBlendFactor, s.dstAlphaBlendFactor, s.alphaBlendOp }; }
    v.nvb = uint32_t(std::min<size_t>(b.size(), 16)); v.nva = uint32_t(std::min<size_t>(a.size(), 16));
    for (uint32_t i = 0; i < v.nvb; i++) { auto &o = v.vb[i]; o.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT; o.binding = b[i].binding; o.stride = b[i].stride; o.inputRate = b[i].inputRate; o.divisor = 1; }
    for (uint32_t i = 0; i < v.nva; i++) { auto &o = v.va[i]; o.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT; o.location = a[i].location; o.binding = a[i].binding; o.format = a[i].format; o.offset = a[i].offset; }
}
const char *vals_diff(const Vals &x, const Vals &y) {
    if (x.cull != y.cull || x.front != y.front || x.poly != y.poly || x.bias_en != y.bias_en || x.clamp != y.clamp || x.discard != y.discard || x.a2c != y.a2c) return "rast";
    if (x.topo != y.topo || x.restart != y.restart) return "topo";
    if (x.dt != y.dt || x.dw != y.dw || x.dcmp != y.dcmp || x.dbt != y.dbt || x.st != y.st) return "ds";
    if (memcmp(x.sf, y.sf, sizeof x.sf) || memcmp(x.sb, y.sb, sizeof x.sb)) return "stencil_op";
    if (memcmp(x.bounds, y.bounds, sizeof x.bounds)) return "bounds";
    if (x.natt != y.natt || memcmp(x.ben, y.ben, sizeof x.ben) || memcmp(x.eq, y.eq, sizeof x.eq) || memcmp(x.wm, y.wm, sizeof x.wm)) return "blend";
    if (x.nvb != y.nvb || x.nva != y.nva || memcmp(x.vb, y.vb, sizeof x.vb) || memcmp(x.va, y.va, sizeof x.va)) return "vi";
    return nullptr; }

// The list topology of a topology's class: the pipeline keeps its class (valid with or without dynamicPrimitiveTopologyUnrestricted), the draw sets the topology.
inline uint32_t topo_class(VkPrimitiveTopology t) {
    switch (t) { case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST; case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; } }
Key key_of(const VkGraphicsPipelineCreateInfo &ci) {
    Key k; memset(&k, 0, sizeof k); uint64_t h = 1469598103934665603ull;
    k.nstage = std::min<uint32_t>(ci.stageCount, 5);
    for (uint32_t i = 0; i < k.nstage; i++) { const VkPipelineShaderStageCreateInfo &s = ci.pStages[i]; k.mod[i] = s.module; k.stage[i] = s.stage;
        for (const char *c = s.pName; c && *c; c++) h = (h ^ uint8_t(*c)) * 1099511628211ull;
        if (const VkSpecializationInfo *sp = s.pSpecializationInfo) { const uint8_t *d = static_cast<const uint8_t*>(sp->pData); for (size_t j = 0; j < sp->dataSize; j++) h = (h ^ d[j]) * 1099511628211ull;
            for (uint32_t j = 0; j < sp->mapEntryCount; j++) h = (h ^ (uint64_t(sp->pMapEntries[j].constantID) << 32 | sp->pMapEntries[j].offset)) * 1099511628211ull; } }
    k.spec = h; k.layout = ci.layout; k.pass = ci.renderPass; k.subpass = ci.subpass; k.samples = uint32_t(ci.pMultisampleState->rasterizationSamples);
    k.ncolor = ci.pColorBlendState->attachmentCount; k.patch = ci.pTessellationState ? ci.pTessellationState->patchControlPoints : 0; k.topo = topo_class(ci.pInputAssemblyState->topology);
    k.smask = static_mask();
    if (k.smask) { const VkPipelineVertexInputStateCreateInfo *vi = ci.pVertexInputState;   // [ETERNAL nrec6] the baked groups' values
        std::vector<VkVertexInputBindingDescription> b; std::vector<VkVertexInputAttributeDescription> a; if (vi) { b.assign(vi->pVertexBindingDescriptions, vi->pVertexBindingDescriptions + vi->vertexBindingDescriptionCount); a.assign(vi->pVertexAttributeDescriptions, vi->pVertexAttributeDescriptions + vi->vertexAttributeDescriptionCount); }
        Vals v; vals_of(v, ci, b, a); uint64_t x = 1469598103934665603ull; auto mix = [&](const void *p, size_t n) { const uint8_t *q = static_cast<const uint8_t*>(p); for (size_t i = 0; i < n; i++) x = (x ^ q[i]) * 1099511628211ull; };
        if (k.smask & 1) { mix(&v.cull, 4); mix(&v.front, 4); mix(&v.poly, 4); mix(&v.bias_en, 4); mix(&v.clamp, 4); mix(&v.discard, 4); mix(&v.a2c, 4); }
        if (k.smask & 2) { mix(&v.topo, 4); mix(&v.restart, 4); }
        if (k.smask & 4) { mix(&v.dt, 4); mix(&v.dw, 4); mix(&v.dcmp, 4); mix(&v.dbt, 4); mix(&v.st, 4); }
        if (k.smask & 8) { mix(v.sf, sizeof v.sf); mix(v.sb, sizeof v.sb); }
        if (k.smask & 16) mix(v.bounds, sizeof v.bounds);
        if (k.smask & 32) { mix(&v.natt, 4); mix(v.ben, v.natt * sizeof v.ben[0]); mix(v.eq, v.natt * sizeof v.eq[0]); mix(v.wm, v.natt * sizeof v.wm[0]); }
        if (k.smask & 64) { mix(&v.nvb, 4); mix(&v.nva, 4); mix(v.vb, v.nvb * sizeof v.vb[0]); mix(v.va, v.nva * sizeof v.va[0]); }
        k.baked = x; }
    return k; }

// The dynall pipeline for this create info. pipes is a front map (Key -> pipeline); a miss goes through the engine's pipeline_lookup with the dynall create info
// (canonical values for everything dynamic): the pipeline object cache (it owns the pipeline; an eviction drops the front entry, forget), the warm list
// (vk-pipeline-list*-dynall.bin: built at the next boot) and DM_GFX_ASYNC_PIPE's skip-while-building as for any pipeline. Uncacheable / skipped: transient, not kept.
void lookup(PipelineLease &out, const VkGraphicsPipelineCreateInfo &ci, XbgPipelineKeyView ldef, XbgPipelineKeyView pdef, bool may_skip, const ImageList *ap) {
    const Key k = key_of(ci); auto f = pipes.find(k); if (f != pipes.end()) { out.pipeline = f->second; return; }
    VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO }; ia.topology = VkPrimitiveTopology(k.topo);   // the class's list topology (the draw sets its own)
    VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO }; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms = *ci.pMultisampleState; ms.alphaToCoverageEnable = VK_FALSE;
    VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO }; ds.maxDepthBounds = 1;
    static std::vector<VkPipelineColorBlendAttachmentState> att; att.assign(k.ncolor, VkPipelineColorBlendAttachmentState{}); for (auto &a : att) a.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = *ci.pColorBlendState; cb.attachmentCount = k.ncolor; cb.pAttachments = att.data(); memset(cb.blendConstants, 0, 16);
    static const VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BOUNDS,
        VK_DYNAMIC_STATE_CULL_MODE_EXT, VK_DYNAMIC_STATE_FRONT_FACE_EXT, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_STENCIL_OP_EXT,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT,
        VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT, VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT };
    VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO }; dy.dynamicStateCount = uint32_t(sizeof dyn / sizeof dyn[0]); dy.pDynamicStates = dyn;
    static std::vector<VkDynamicState> dsel;   // [ETERNAL nrec6] DM_GFX_DYNALL_STATIC: the baked groups from the old path's create info, their dynamic states left out
    if (k.smask) { const uint32_t m = k.smask; auto baked = [&](VkDynamicState s) -> bool { switch (s) {
            case VK_DYNAMIC_STATE_CULL_MODE_EXT: case VK_DYNAMIC_STATE_FRONT_FACE_EXT: case VK_DYNAMIC_STATE_POLYGON_MODE_EXT: case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT: case VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT:
            case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE_EXT: case VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT: return m & 1;
            case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT: case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE_EXT: return m & 2;
            case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT: case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT: case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT: case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE_EXT: case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT: return m & 4;
            case VK_DYNAMIC_STATE_STENCIL_OP_EXT: return m & 8; case VK_DYNAMIC_STATE_DEPTH_BOUNDS: return m & 16;
            case VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT: case VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT: case VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT: return m & 32;
            case VK_DYNAMIC_STATE_VERTEX_INPUT_EXT: return m & 64; default: return false; } };
        dsel.clear(); for (VkDynamicState s : dyn) if (!baked(s)) dsel.push_back(s); dy.dynamicStateCount = uint32_t(dsel.size()); dy.pDynamicStates = dsel.data();
        const VkPipelineRasterizationStateCreateInfo &crs = *ci.pRasterizationState; const VkPipelineDepthStencilStateCreateInfo &cds = *ci.pDepthStencilState;
        if (m & 1) { rs.cullMode = crs.cullMode; rs.frontFace = crs.frontFace; rs.polygonMode = crs.polygonMode; rs.depthBiasEnable = crs.depthBiasEnable; rs.depthClampEnable = crs.depthClampEnable; rs.rasterizerDiscardEnable = crs.rasterizerDiscardEnable; ms.alphaToCoverageEnable = ci.pMultisampleState->alphaToCoverageEnable; }
        if (m & 2) { ia.topology = ci.pInputAssemblyState->topology; ia.primitiveRestartEnable = ci.pInputAssemblyState->primitiveRestartEnable; }
        if (m & 4) { ds.depthTestEnable = cds.depthTestEnable; ds.depthWriteEnable = cds.depthWriteEnable; ds.depthCompareOp = cds.depthCompareOp; ds.depthBoundsTestEnable = cds.depthBoundsTestEnable; ds.stencilTestEnable = cds.stencilTestEnable; }
        if (m & 8) { ds.front.failOp = cds.front.failOp; ds.front.passOp = cds.front.passOp; ds.front.depthFailOp = cds.front.depthFailOp; ds.front.compareOp = cds.front.compareOp;
            ds.back.failOp = cds.back.failOp; ds.back.passOp = cds.back.passOp; ds.back.depthFailOp = cds.back.depthFailOp; ds.back.compareOp = cds.back.compareOp; }
        if (m & 16) { ds.minDepthBounds = cds.minDepthBounds; ds.maxDepthBounds = cds.maxDepthBounds; }
        if (m & 32) { for (uint32_t i = 0; i < k.ncolor && i < ci.pColorBlendState->attachmentCount; i++) att[i] = ci.pColorBlendState->pAttachments[i]; }
        if (m & 64) vi = *ci.pVertexInputState; }
    VkGraphicsPipelineCreateInfo g = ci; g.pVertexInputState = &vi; g.pInputAssemblyState = &ia; g.pRasterizationState = &rs; g.pMultisampleState = &ms; g.pDepthStencilState = &ds; g.pColorBlendState = &cb; g.pDynamicState = &dy;
    g.basePipelineHandle = VK_NULL_HANDLE; g.basePipelineIndex = -1;
    const uint64_t t0 = timing_clock();
    static XbgPipelineKey key; key.count = 0; key.valid = true;   // 16 KB: one static, translation thread only
    const bool cacheable = xbg_graphics_pipeline_key(key, g, ldef, pdef);
    pipeline_lookup(out, key, cacheable, &g, nullptr, may_skip, ap);
    const uint64_t dt = timing_clock() - t0; ++creates; create_ns += dt; create_max_ns = std::max(create_max_ns, dt);
    if (out.pipeline && !out.transient) { std::unique_lock<std::shared_mutex> l(pipes_mu); pipes.emplace(k, out.pipeline); } }
// The pipeline object cache evicted / destroyed this pipeline.
void forget(VkPipeline p) { std::unique_lock<std::shared_mutex> l(pipes_mu); bool any = false; for (auto it = pipes.begin(); it != pipes.end();) if (it->second == p) { it = pipes.erase(it); any = true; } else ++it; if (any) pipes_gen.fetch_add(1, std::memory_order_acq_rel); }

// After the bind (draw(), classic path): the values of `cur` and the State's core dynamic values, those that differ from what this
// command buffer holds (all of them when bc.dall is false: new command buffer, bind cache reset, a static pipeline bound since).
void apply(VkCommandBuffer cmd, BindCache &bc) {
    const bool all = !bc.dall; bc.dall = true; Cache &c = cache; const Vals &v = cur; Vals &o = c.v;
    const uint32_t sm = smask;   // [ETERNAL nrec6] DM_GFX_DYNALL_STATIC: a baked group is never set (its values are the pipeline's)
    const bool gR = !(sm & 1), gT = !(sm & 2), gD = !(sm & 4), gS = !(sm & 8), gB = !(sm & 16), gL = !(sm & 32), gV = !(sm & 64);
    if (gR && (all || o.cull != v.cull)) { p_cull(cmd, v.cull); ++sets[S_RAST]; }
    if (gR && (all || o.front != v.front)) { p_front(cmd, VkFrontFace(v.front)); ++sets[S_RAST]; }
    if (gR && (all || o.poly != v.poly)) { p_poly(cmd, VkPolygonMode(v.poly)); ++sets[S_RAST]; }
    if (gR && (all || o.bias_en != v.bias_en)) { p_bias_en(cmd, v.bias_en); ++sets[S_RAST]; }
    if (gR && (all || o.clamp != v.clamp)) { p_clamp(cmd, v.clamp); ++sets[S_RAST]; }
    if (gR && (all || o.discard != v.discard)) { p_discard(cmd, v.discard); ++sets[S_RAST]; }
    if (gR && (all || o.a2c != v.a2c)) { p_a2c(cmd, v.a2c); ++sets[S_RAST]; }
    if (gT && (all || o.topo != v.topo)) { p_topo(cmd, VkPrimitiveTopology(v.topo)); ++sets[S_TOPO]; }
    if (gT && (all || o.restart != v.restart)) { p_restart(cmd, v.restart); ++sets[S_TOPO]; }
    if (gD && (all || o.dt != v.dt)) { p_dt(cmd, v.dt); ++sets[S_DS]; }
    if (gD && (all || o.dw != v.dw)) { p_dw(cmd, v.dw); ++sets[S_DS]; }
    if (gD && (all || o.dcmp != v.dcmp)) { p_dcmp(cmd, VkCompareOp(v.dcmp)); ++sets[S_DS]; }
    if (gD && (all || o.dbt != v.dbt)) { p_dbt(cmd, v.dbt); ++sets[S_DS]; }
    if (gD && (all || o.st != v.st)) { p_st(cmd, v.st); ++sets[S_DS]; }
    if (gS) { const bool f = all || memcmp(o.sf, v.sf, sizeof v.sf), b = all || memcmp(o.sb, v.sb, sizeof v.sb);
      if (f && b && !memcmp(v.sf, v.sb, sizeof v.sf)) { p_sop(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(v.sf[0]), VkStencilOp(v.sf[1]), VkStencilOp(v.sf[2]), VkCompareOp(v.sf[3])); ++sets[S_STENCIL]; }
      else { if (f) { p_sop(cmd, VK_STENCIL_FACE_FRONT_BIT, VkStencilOp(v.sf[0]), VkStencilOp(v.sf[1]), VkStencilOp(v.sf[2]), VkCompareOp(v.sf[3])); ++sets[S_STENCIL]; }
             if (b) { p_sop(cmd, VK_STENCIL_FACE_BACK_BIT, VkStencilOp(v.sb[0]), VkStencilOp(v.sb[1]), VkStencilOp(v.sb[2]), VkCompareOp(v.sb[3])); ++sets[S_STENCIL]; } } }
    if (gB && (all || memcmp(o.bounds, v.bounds, sizeof v.bounds))) { p_bounds(cmd, v.bounds[0], v.bounds[1]); ++sets[S_BOUNDS]; }
    if (gL && v.natt) {
        if (all || o.natt != v.natt || memcmp(o.ben, v.ben, v.natt * sizeof v.ben[0])) { p_ben(cmd, 0, v.natt, v.ben); ++sets[S_BLEND]; }
        if (all || o.natt != v.natt || memcmp(o.eq, v.eq, v.natt * sizeof v.eq[0])) { p_beq(cmd, 0, v.natt, v.eq); ++sets[S_BLEND]; }
        if (all || o.natt != v.natt || memcmp(o.wm, v.wm, v.natt * sizeof v.wm[0])) { p_wm(cmd, 0, v.natt, v.wm); ++sets[S_BLEND]; } }
    if (gV && (all || o.nvb != v.nvb || o.nva != v.nva || memcmp(o.vb, v.vb, v.nvb * sizeof v.vb[0]) || memcmp(o.va, v.va, v.nva * sizeof v.va[0]))) { p_vi(cmd, v.nvb, v.vb, v.nva, v.va); ++sets[S_VI]; }
    o = v;
    // core dynamic values from the State (as DM_GFX_DYN_STATE 0x1 sets them)
    if (all || memcmp(c.blend, state.blend_color, 16)) { memcpy(c.blend, state.blend_color, 16); dynst::pblend(cmd, state.blend_color); ++sets[S_CORE]; }
    const uint32_t *src[3] = { state.stencil_compare, state.stencil_write, state.stencil_ref }; uint32_t *dst[3] = { c.cmp, c.wr, c.ref };
    for (unsigned w = 0; w < 3; w++) { const bool f = all || dst[w][0] != src[w][0], b = all || dst[w][1] != src[w][1]; if (!f && !b) continue;
        auto set = [&](VkStencilFaceFlags face, uint32_t val) { if (w == 0) dynst::pcmp(cmd, face, val); else if (w == 1) dynst::pwr(cmd, face, val); else dynst::pref(cmd, face, val); };
        if (f && b && src[w][0] == src[w][1]) set(VK_STENCIL_FACE_FRONT_AND_BACK, src[w][0]); else { if (f) set(VK_STENCIL_FACE_FRONT_BIT, src[w][0]); if (b) set(VK_STENCIL_FACE_BACK_BIT, src[w][1]); }
        dst[w][0] = src[w][0]; dst[w][1] = src[w][1]; ++sets[S_CORE]; }
    const float bias[3] = { bias_constant(), state.bias[2], state.bias[0] };   // constant, clamp, slope (vkCmdSetDepthBias order)
    if (all || memcmp(c.bias, bias, 12)) { memcpy(c.bias, bias, 12); dynst::pbias(cmd, bias[0], bias[1], bias[2]); ++sets[S_CORE]; }
    if (all) { dynst::plw(cmd, 1.0f); ++sets[S_CORE]; }
    bc.dyn = false;   // DM_GFX_DYN_STATE's own cache of the core values does not know these sets: its next draw sets all
}

void verify_check(const Vals &fresh) {
    ++v_checks; const char *d = vals_diff(fresh, cur); if (!d) return;
    ++v_bad; ++v_bad_total; static unsigned told = 0;
    if (told++ < 16) xbg_logf("【红】NVN dynall verify: draw with the previous draw's pipeline memo key has different %s values (vs=%s ps=%s; bad %llu): the fast block would have reused stale dynamic state",
        d, state.shader[0] ? state.shader[0]->key.c_str() : "-", state.shader[4] ? state.shader[4]->key.c_str() : "-", (unsigned long long)v_bad_total); }

void clear() { std::unique_lock<std::shared_mutex> l(pipes_mu); pipes.clear(); cur_ok = false; pipes_gen.fetch_add(1, std::memory_order_acq_rel); }   // clear_pipeline_objects destroys the pipelines themselves

void report(double f) {
    if (mode <= 0) return;
    char line[900]; int at = snprintf(line, sizeof line, "NVN PERF dynall mode=%d per_frame draws=%.1f binds=%.1f static=", mode, draws / f, binds / f);
    for (unsigned i = 0; i < W_N; i++) if (statics[i]) at += snprintf(line + at, sizeof line - at, "%s:%.1f ", why_names[i], statics[i] / f);
    at += snprintf(line + at, sizeof line - at, "| pipelines=%zu misses=%llu miss_ms=%.1f max_ms=%.1f | sets", pipes.size(), (unsigned long long)creates, create_ns / 1e6, create_max_ns / 1e6);
    for (unsigned i = 0; i < S_N; i++) at += snprintf(line + at, sizeof line - at, " %s=%.1f", grp_names[i], sets[i] / f);
    snprintf(line + at, sizeof line - at, " | verify checks=%llu bad=%llu", (unsigned long long)v_checks, (unsigned long long)v_bad);
    xbg_logf("%s", line);
    draws = binds = creates = create_ns = create_max_ns = v_checks = v_bad = 0; for (auto &x : sets) x = 0; for (auto &x : statics) x = 0; }

} // namespace dynall
