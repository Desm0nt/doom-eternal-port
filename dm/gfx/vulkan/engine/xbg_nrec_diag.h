// [ETERNAL nrec] S0 measurements of docs/NVN_NATIVE_DRIVER_PLAN_2026-11-05.md (§6 S0.2 / S0.3). Textually included by xbg_game.cpp after
// pipe_memo_fill (needs State, PipeMemoKey, Shader, xbg_logf, ctl_num). Translation thread only (draw() / execute_op), no locks.
//
// DM_GFX_PIPE_WHY (0 off / 1 on, live through DM_CTL): every time a draw's pipeline differs from the previous draw's, the pipeline memo key
// of this draw (pipe_memo_fill: shaders, layout / pass definitions, render pass, pipeline layout, prim, samples, colours, raw state slices)
// is compared with the previous change's and each differing part is counted. NVN PERF pipewhy per frame: changes (pipeline differs from
// the previous draw: an upper bound of today's binds), shaders / pass (render pass handle or definition, rt count, colours, depth format,
// samples) / fmt (the colour + depth format tuple itself) / layout / prim / fixed (vi = attrib + stream, blend = blend + color + mask, ms,
// poly, ds) / stencil (blend constants, bias, stencil values; 0 with DM_GFX_DYN_STATE 0x1) / tail (patch, bounds, restart, clamp, discard)
// / multi (more than one part) / same (key equal, pipeline differs: occlusion / transient variants) / first; dynall = changes whose S1 key
// (shaders + format tuple + pipeline layout) differs: what the binds become with DM_GFX_PIPE_SHADERS; dyn_only = changes only state that
// S1 makes dynamic.
//
// DM_GFX_UBHIST (0 off / 1 on, live): OP_UPDATE_UB (nvnCommandBufferUpdateUniformBuffer) sizes, log2 classes 16 .. 4096 and bigger, and the
// smallest uniform buffer bound in the State (any stage, any slot) that covers the written range at the time of the update; "unbound" = no
// bound uniform buffer covers it (the record comes before the bind: plan §3.4 branch (c)); "storage" = a bound SSBO covers it instead.
// NVN PERF ubhist per frame: n, bytes, sizes=16:a 32:b ..., bound_sizes=..., unbound, storage, ring_ok (bound size <= DM_GFX_NREC_UB_RING_MAX,
// default 4096: plan §3.4 branch (a)).
#pragma once

namespace nrecdiag {

// ---- pipewhy ----
int pw_mode = -1;
PipeMemoKey pw_last; VkPipeline pw_last_pipe = VK_NULL_HANDLE; bool pw_have = false; uint64_t pw_fmt_last = 0;
enum PwPart { PW_SHADERS, PW_PASS, PW_FMT, PW_LAYOUT, PW_PRIM, PW_VI, PW_BLEND, PW_MS, PW_POLY, PW_DS, PW_STENCIL, PW_TAIL, PW_N };
static const char *const pw_names[PW_N] = { "shaders", "pass", "fmt", "layout", "prim", "vi", "blend", "ms", "poly", "ds", "stencil", "tail" };
uint64_t pw_changes = 0, pw_part[PW_N] = {}, pw_multi = 0, pw_same = 0, pw_first = 0, pw_dynall = 0, pw_dyn_only = 0, pw_draws = 0;
inline bool pw_on() { if (pw_mode < 0) { pw_mode = int(std::clamp(ctl_num("DM_GFX_PIPE_WHY", 0), 0ll, 1ll)); if (pw_mode) xbg_logf("NVN pipewhy DM_GFX_PIPE_WHY=%d (why the pipeline changes between draws; live via DM_CTL)", pw_mode); } return pw_mode > 0; }
// The colour + depth format tuple of the bound render targets (a view's format when it sets one).
inline uint64_t rt_formats() {
    uint64_t h = 1469598103934665603ull ^ uint64_t(state.rt.n);
    for (int i = 0; i < state.rt.n && i < 8; i++) { const tex_t *t = state.rt.color[i]; const uint32_t f = !t ? 0u : state.rt.has_cview[i] && state.rt.cview[i].set_format ? uint32_t(state.rt.cview[i].format) : uint32_t(t->d.format); h = (h ^ f) * 1099511628211ull; }
    const tex_t *d = state.rt.depth; const uint32_t df = !d ? 0u : state.rt.has_dview && state.rt.dview.set_format ? uint32_t(state.rt.dview.format) : uint32_t(d->d.format);
    return (h ^ (uint64_t(df) << 1)) * 1099511628211ull; }
void pw_note(VkPipeline pipe, const void *layout, const void *pass_def, VkRenderPass pass, VkPipelineLayout pipeline_layout, int prim, VkSampleCountFlagBits samples, uint32_t colors) {
    if (!pw_on()) return;
    ++pw_draws; if (pipe == pw_last_pipe) return;
    PipeMemoKey k; pipe_memo_fill(k, layout, pass_def, pass, pipeline_layout, prim, samples, colors); const uint64_t fmt = rt_formats();
    ++pw_changes;
    if (!pw_have) { ++pw_first; pw_last = k; pw_last_pipe = pipe; pw_fmt_last = fmt; pw_have = true; return; }
    const PipeMemoKey &o = pw_last; bool d[PW_N] = {};
    d[PW_SHADERS] = memcmp(k.shader, o.shader, sizeof k.shader) != 0;
    d[PW_PASS] = k.pass_def != o.pass_def || k.pass != o.pass || k.rt_n != o.rt_n || k.colors != o.colors || k.depth != o.depth || k.depth_format != o.depth_format || k.samples != o.samples;
    d[PW_FMT] = fmt != pw_fmt_last;
    d[PW_LAYOUT] = k.layout != o.layout || k.pipeline_layout != o.pipeline_layout;
    d[PW_PRIM] = k.prim != o.prim;
    const size_t base = offsetof(State, attrib);
    auto slice = [&](size_t from, size_t to) { return memcmp(k.fixed + (from - base), o.fixed + (from - base), to - from) != 0; };
    d[PW_VI] = slice(offsetof(State, attrib), offsetof(State, blend));
    d[PW_BLEND] = slice(offsetof(State, blend), offsetof(State, ms));
    d[PW_MS] = slice(offsetof(State, ms), offsetof(State, poly));
    d[PW_POLY] = slice(offsetof(State, poly), offsetof(State, ds));
    d[PW_DS] = slice(offsetof(State, ds), offsetof(State, viewport));
    d[PW_STENCIL] = memcmp(k.stencil, o.stencil, sizeof k.stencil) != 0;
    d[PW_TAIL] = memcmp(k.tail, o.tail, sizeof k.tail) != 0;
    unsigned n = 0; for (unsigned i = 0; i < PW_N; i++) if (d[i]) { ++pw_part[i]; ++n; }
    if (n > 1) ++pw_multi; if (!n) ++pw_same;
    const bool dynall = d[PW_SHADERS] || d[PW_FMT] || d[PW_LAYOUT] || k.rt_n != o.rt_n || k.depth != o.depth || k.colors != o.colors;   // the S1 key: shaders + format tuple + layout (+ attachment count)
    if (dynall) ++pw_dynall; else if (n) ++pw_dyn_only;
    pw_last = k; pw_last_pipe = pipe; pw_fmt_last = fmt; }

// ---- ubhist ----
int ub_mode = -1; uint32_t ub_ring_max = 4096;
uint64_t ub_n = 0, ub_bytes = 0, ub_size[10] = {}, ub_bound[10] = {}, ub_unbound = 0, ub_storage = 0, ub_ring_ok = 0;
inline bool ub_on() { if (ub_mode < 0) { ub_mode = int(std::clamp(ctl_num("DM_GFX_UBHIST", 0), 0ll, 1ll)); ub_ring_max = uint32_t(std::clamp(ctl_num("DM_GFX_NREC_UB_RING_MAX", 4096), 16ll, 65536ll));
        if (ub_mode) xbg_logf("NVN ubhist DM_GFX_UBHIST=%d (UpdateUniformBuffer sizes and the bound UBO covering them; ring max %u = DM_GFX_NREC_UB_RING_MAX; live via DM_CTL)", ub_mode, ub_ring_max); } return ub_mode > 0; }
inline unsigned ub_class(uint64_t n) { unsigned c = 0; for (uint64_t v = 16; c < 9 && n > v; v <<= 1) c++; return c; }   // 0: <=16, 1: <=32, ... 8: <=4096, 9: bigger
void ub_note(uint64_t a, uint64_t n) {
    if (!ub_on()) return;
    ++ub_n; ub_bytes += n; ++ub_size[ub_class(n)];
    uint64_t best = UINT64_MAX; bool sb = false;
    for (unsigned st = 0; st < 6; st++) for (unsigned i = 0; i < 16; i++) {
        const NVNbufferRange &r = state.ub[st][i]; if (r.address && r.size && a >= r.address && a + n <= r.address + r.size && r.size < best) best = r.size;
        const NVNbufferRange &s = state.sb[st][i]; if (s.address && s.size && a >= s.address && a + n <= s.address + s.size) sb = true; }
    if (best == UINT64_MAX) { ++ub_unbound; if (sb) ++ub_storage; return; }
    ++ub_bound[ub_class(best)]; if (best <= ub_ring_max) ++ub_ring_ok; }


// ---- census (DM_GFX_NREC_CENSUS, S6 prerequisite) ----
// [ETERNAL nrec] DM_GFX_NREC_CENSUS=1 (default 0, live): for every draw that reaches the bind, which of plan S6b.2's DEFER reasons it has today, i.e. whether a
// recording-thread encoder (nrec) could write it into a secondary command buffer with no help from nvn-translate. Reasons (a draw counts once per reason; native =
// none): gi (GPU-indirect arguments), cond (a render-enable condition in effect: GPU predicate, S6d), occ (counted by an occlusion query: S6d), diag (capture /
// provenance), ui (UI shift), dyn (no DM_GFX_PIPE_SHADERS pipeline: a static one), vb / ib / ub / sb (a vertex / index / uniform / storage range not in a
// zero-copy chunk: a snapshot copy today), tex (a texture / image bound outside the pools: needs the Image on the recording thread), blub (a texture / image handle
// read from a uniform buffer: nrec needs the shader-side read), bda (an SSBO address read from a uniform buffer). Also rt_runs: draws whose render targets differ
// from the previous draw's (segments of S6b) and skipped = draws the CPU predicate dropped before (nrec records them with the GPU predicate).
// NVN PERF nrec-census per frame: draws native= and per reason, rt_runs, skipped.
int cen_mode = -1;
enum CenWhy { CW_GI, CW_COND, CW_OCC, CW_DIAG, CW_UI, CW_DYN, CW_VB, CW_IB, CW_UB, CW_SB, CW_TEX, CW_BLUB, CW_BDA, CW_N };
static const char *const cen_names[CW_N] = { "gi", "cond", "occ", "diag", "ui", "dyn", "vb", "ib", "ub", "sb", "tex", "blub", "bda" };
uint64_t cen_native_s6d = 0, cen_dyn_capable = 0;   // native_s6d: the only reasons are occ / cond (nrec S6d records them natively: GPU queries + GPU predicate)
uint64_t cen_draws = 0, cen_native = 0, cen_why[CW_N] = {}, cen_rt_runs = 0, cen_skipped = 0; p_set_rt cen_rt{}; bool cen_rt_have = false;
inline bool cen_on() { if (cen_mode < 0) { cen_mode = int(std::clamp(ctl_num("DM_GFX_NREC_CENSUS", 0), 0ll, 1ll)); if (cen_mode) xbg_logf("NVN nrec-census DM_GFX_NREC_CENSUS=%d (S6 DEFER reasons per draw; live via DM_CTL)", cen_mode); } return cen_mode > 0; }
inline bool cen_zc(uint64_t a, uint64_t n) { return a && n && zc::enabled > 0 && zc::find(a, n) != nullptr; }
void census(bool gi, const p_draw_idx *indexed, int count, bool counting, bool diag, bool ui, bool dyn, const std::vector<VkVertexInputBindingDescription> &vbind, int zero_binding) {
    if (!cen_on()) return;
    bool w[CW_N] = {};
    w[CW_GI] = gi; w[CW_COND] = condr::kind != 0; w[CW_OCC] = counting; w[CW_DIAG] = diag; w[CW_UI] = ui; w[CW_DYN] = !dyn; if (dyn) ++cen_dyn_capable;   // dyn: a dynall pipeline was taken or could be (nrec makes its own)
    for (auto &b : vbind) { if (int(b.binding) == zero_binding) continue; const NVNbufferRange &r = state.vb[b.binding]; if (r.address && r.size && !cen_zc(r.address, r.size)) w[CW_VB] = true; }
    if (indexed && !gi && indexed->ibuf && count > 0 && indexed->itype >= 0 && indexed->itype <= 2) { if (!cen_zc(indexed->ibuf, uint64_t(count) << indexed->itype)) w[CW_IB] = true; }
    for (unsigned st = 0; st < 5; st++) if (state.shader[st]) { const unsigned ns = nvn_stage[st];
        for (auto &b : state.shader[st]->bindings) for (unsigned e = 0; e < b.count && e < 16; e++) { const unsigned slot = b.slot + e;
            switch (b.source) {
            case XBG_SOURCE_UNIFORM: if (slot < 16) { const NVNbufferRange &r = state.ub[ns][slot]; if (r.address && r.size && !cen_zc(r.address, std::min<uint64_t>(r.size, b.bytes ? b.bytes : r.size))) w[CW_UB] = true; } break;
            case XBG_SOURCE_STORAGE: if (slot < 16) { const NVNbufferRange &r = state.sb[ns][slot]; if (r.address && r.size && !cen_zc(r.address, r.size)) w[CW_SB] = true; } break;
            case XBG_SOURCE_TEXTURE: case XBG_SOURCE_IMAGE: w[CW_TEX] = true; break;
            case XBG_SOURCE_TEXTURE_UBO: case XBG_SOURCE_IMAGE_UBO: w[CW_BLUB] = true; break;
            case XBG_SOURCE_STORAGE_UBO: w[CW_BDA] = true; break;
            default: break; } } }
    ++cen_draws; bool any = false, other = false; for (unsigned i = 0; i < CW_N; i++) if (w[i]) { ++cen_why[i]; any = true; if (i != CW_OCC && i != CW_COND) other = true; } if (!any) ++cen_native; if (!other) ++cen_native_s6d;
    if (!cen_rt_have || memcmp(&cen_rt, &state.rt, sizeof cen_rt)) { ++cen_rt_runs; cen_rt = state.rt; cen_rt_have = true; } }
void cen_report(double f) {
    if (cen_mode <= 0 || !(cen_draws + cen_skipped)) return;
    char line[700]; int at = snprintf(line, sizeof line, "NVN PERF nrec-census per_frame draws=%.1f native=%.1f native_s6d=%.1f dyn_capable=%.1f defer:", cen_draws / f, cen_native / f, cen_native_s6d / f, cen_dyn_capable / f);
    for (unsigned i = 0; i < CW_N; i++) if (cen_why[i]) at += snprintf(line + at, sizeof line - at, " %s=%.1f", cen_names[i], cen_why[i] / f);
    snprintf(line + at, sizeof line - at, " | rt_runs=%.1f skipped=%.1f", cen_rt_runs / f, cen_skipped / f);
    xbg_logf("%s", line); cen_draws = cen_native = cen_native_s6d = cen_dyn_capable = cen_rt_runs = cen_skipped = 0; for (auto &x : cen_why) x = 0; }

// ---- DM_GFX_ZC_ALIGN ----
// [ETERNAL nrec] DM_GFX_ZC_ALIGN (default 0 = as before: vertex and index snapshots ask zero-copy for 4-byte aligned offsets). With DM_GFX_ZC_VIRTUAL the virtual pools'
// VB / IB ranges are in chunks but ~1050 a frame sit at 2-byte offsets (NVN PERF snap-miss vertex/index align=) and are copied. 1 = an index buffer needs only
// its index size (Vulkan: vkCmdBindIndexBuffer offset a multiple of the index type size); 2 = also vertex buffers at 2-byte offsets (Vulkan requires each
// attribute address to be a multiple of its component size: 4-byte components at a 2-byte base read misaligned on the GPU: A/B with the picture, stop on garbage).
int al_mode = -1;
inline int al_on() { if (al_mode < 0) { al_mode = int(std::clamp(ctl_num("DM_GFX_ZC_ALIGN", 1), 0ll, 2ll));   /* [f17 25.11] default 1 (exact, not slower; owner rule 22.11) */ if (al_mode) xbg_logf("NVN DM_GFX_ZC_ALIGN=%d (zero-copy index buffers at their index size%s; live via DM_CTL)", al_mode, al_mode >= 2 ? ", vertex buffers at 2 bytes" : ""); } return al_mode; }
inline VkDeviceSize ib_align(int itype) { return al_on() >= 1 && itype >= 1 && itype <= 2 ? VkDeviceSize(1u << itype) : 4; }
inline VkDeviceSize vb_align() { return al_on() >= 2 ? 2 : 4; }

// ---- DM_GFX_VB_ONECALL ----
// [ETERNAL nrec] DM_GFX_VB_ONECALL=1 (default 0, live): draw() binds the vertex buffers that changed with one vkCmdBindVertexBuffers over the range they span
// (a gap inside the range rebinds what the command buffer holds there, or any of the draw's buffers when it holds nothing: the pipeline reads no unused
// binding). Today: one call per changed binding (~2 per draw, NVN PERF drawcost vb_draws / calls); Turnip writes the whole VB draw state on every call.
// vb_filled: gap bindings filled per frame (in the NVN PERF nrec-census line's neighbour, nrec-vb).
int vb_mode = -1; uint64_t vb_filled = 0;
inline bool vb_one() { if (vb_mode < 0) { vb_mode = int(ctl_num("DM_GFX_VB_ONECALL", 1) != 0);   /* [f17 25.11] default 1 (exact, not slower; owner rule 22.11) */ if (vb_mode) xbg_logf("NVN DM_GFX_VB_ONECALL=1 (changed vertex buffers in one bind call; live via DM_CTL)"); } return vb_mode > 0; }

// ---- DM_CTL / report ----
const char *live(const char *k, long long n) {
    if (!strcmp(k, "DM_GFX_PIPE_WHY")) { pw_mode = int(std::clamp(n, 0ll, 1ll)); pw_have = false; pw_last_pipe = VK_NULL_HANDLE; return "applied"; }
    if (!strcmp(k, "DM_GFX_UBHIST")) { ub_on(); ub_mode = int(std::clamp(n, 0ll, 1ll)); return "applied"; }
    if (!strcmp(k, "DM_GFX_ZC_ALIGN")) { al_on(); al_mode = int(std::clamp(n, 0ll, 2ll)); return "applied"; }
    if (!strcmp(k, "DM_GFX_VB_ONECALL")) { vb_one(); vb_mode = n != 0; return "applied"; }
    if (!strcmp(k, "DM_GFX_NREC_CENSUS")) { cen_on(); cen_mode = int(std::clamp(n, 0ll, 1ll)); cen_rt_have = false; return "applied"; }
    if (!strcmp(k, "DM_GFX_NREC_UB_RING_MAX")) { ub_on(); ub_ring_max = uint32_t(std::clamp(n ? n : 4096, 16ll, 65536ll)); return "applied"; }
    return "unknown"; }
void report_impl(double f) {
    if (pw_mode > 0 && pw_draws) {
        char line[900]; int at = snprintf(line, sizeof line, "NVN PERF pipewhy per_frame draws=%.1f changes=%.1f dynall=%.1f dyn_only=%.1f |", pw_draws / f, pw_changes / f, pw_dynall / f, pw_dyn_only / f);
        for (unsigned i = 0; i < PW_N; i++) at += snprintf(line + at, sizeof line - at, " %s=%.1f", pw_names[i], pw_part[i] / f);
        snprintf(line + at, sizeof line - at, " | multi=%.1f same=%.1f first=%.1f", pw_multi / f, pw_same / f, pw_first / f);
        xbg_logf("%s", line); }
    pw_changes = pw_multi = pw_same = pw_first = pw_dynall = pw_dyn_only = pw_draws = 0; for (auto &x : pw_part) x = 0;
    if (ub_mode > 0 && ub_n) {
        static const char *const cn[10] = { "16", "32", "64", "128", "256", "512", "1k", "2k", "4k", "big" };
        char line[900]; int at = snprintf(line, sizeof line, "NVN PERF ubhist per_frame n=%.1f bytes=%.0f sizes=", ub_n / f, ub_bytes / f);
        for (unsigned i = 0; i < 10; i++) if (ub_size[i]) at += snprintf(line + at, sizeof line - at, "%s:%.1f ", cn[i], ub_size[i] / f);
        at += snprintf(line + at, sizeof line - at, "bound_sizes=");
        for (unsigned i = 0; i < 10; i++) if (ub_bound[i]) at += snprintf(line + at, sizeof line - at, "%s:%.1f ", cn[i], ub_bound[i] / f);
        snprintf(line + at, sizeof line - at, "unbound=%.1f storage=%.1f ring_ok=%.1f (ring max %u)", ub_unbound / f, ub_storage / f, ub_ring_ok / f, ub_ring_max);
        xbg_logf("%s", line); }
    ub_n = ub_bytes = ub_unbound = ub_storage = ub_ring_ok = 0; for (auto &x : ub_size) x = 0; for (auto &x : ub_bound) x = 0;
    cen_report(f);
    if (vb_mode > 0) { xbg_logf("NVN PERF nrec-vb onecall=1 per_frame gap_fills=%.1f (calls: NVN PERF drawcost vb_draws / calls)", vb_filled / f); vb_filled = 0; } }

} // namespace nrecdiag
