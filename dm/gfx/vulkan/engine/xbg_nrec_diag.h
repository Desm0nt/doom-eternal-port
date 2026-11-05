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

// ---- DM_CTL / report ----
const char *live(const char *k, long long n) {
    if (!strcmp(k, "DM_GFX_PIPE_WHY")) { pw_mode = int(std::clamp(n, 0ll, 1ll)); pw_have = false; pw_last_pipe = VK_NULL_HANDLE; return "applied"; }
    if (!strcmp(k, "DM_GFX_UBHIST")) { ub_on(); ub_mode = int(std::clamp(n, 0ll, 1ll)); return "applied"; }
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
    ub_n = ub_bytes = ub_unbound = ub_storage = ub_ring_ok = 0; for (auto &x : ub_size) x = 0; for (auto &x : ub_bound) x = 0; }

} // namespace nrecdiag
