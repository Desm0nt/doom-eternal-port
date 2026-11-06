// [ETERNAL recxl] DM_GFX_RECXL: record-time pre-translation of NVN command buffers (engine side). Textually included by xbg_game.cpp right
// before execute() (needs State, the op enums / payload structs of nvn_obj.h, the memogen generations, xbg_logf, ctl_num, stats); the pure
// parts (shadow, delta compiler, table, apply) are xbg_recxl_core.h with a host test.
//
// Record side (game job threads, in parallel, no engine lock): hle_nvn.c nvnCommandBufferEndRecording calls xbg_recxl_record(handle). The
// handle's stream is walked once from BEGIN to END (JUMPs followed, CALLs kept as records): state records (SET_RT, viewports, scissor,
// depth range, the six BIND_STATE kinds, vertex attributes / streams / buffers, UBO / SSBO / texture / sampler / image binds, stencil
// values, polygon offset, blend colour, copy strides, depth bounds, primitive restart) are validated as execute() would and compiled into
// delta entries against this buffer's own writes (rxc::Builder: redundant writes and dead stores dropped); everything else (program binds,
// draws, dispatches, reports, copies, barriers, events, pools, ...) stays a record for the normal op switch. The result (rxc::Block) is kept
// in a table by handle until the handle is submitted (or 8 frames).
// Submit side (translation thread): execute() takes the handle's block and runs execute_pre(): a delta list is applied with memcpy (the
// first touch of a slot compares with the live State so ubf/ubs/sbf/tsi_gen move exactly when the serial path would; tex_gen / buf_gen count
// the surviving binds, fewer than the serial path's for dropped no-op binds, which only makes memogen / bindless stamps stay valid longer
// for a state that did not change), the kept records go through execute_op(). A handle without a block (recorded while the switch was off,
// refused by the compiler, foreign) runs the serial path.
// Verify (DM_GFX_RECXL_VERIFY=N): every Nth compiled handle keeps its state records too (K_ORIG). For such a block the serial path runs
// the originals on the real State while the deltas go to a shadow copy; before every kept record the two are compared byte for byte
// (【红】NVN recxl verify on a difference, with the State field), and the shadow is re-synced after it.
// NVN PERF recxl: per frame handles compiled / refused, ops and state records, entries after elimination, redundant / dead dropped, draws
// and the M6 census (draws whose buffer wrote every pipeline-key group itself; per group how many draws inherit it), record-side ms (CPU
// now spent on the job threads instead of nvn-translate), handles executed through blocks / fallbacks, apply ns per entry on profiled
// frames, verify counts, table size / bytes.
// Switches: DM_GFX_RECXL (0 off / 1 on), DM_GFX_RECXL_ELIM (bit 1 redundant writes, bit 2 dead stores; default 3), DM_GFX_RECXL_VERIFY (N),
// DM_GFX_RECXL_MAX (blocks kept, default 256). All live through DM_CTL (record side follows at the next EndRecording; a block compiled under
// other settings is still applied as compiled, or discarded when the switch is off).
namespace recxl {
std::atomic<int> rec_mode{0}; int mode = -1, elim = 3, verify_n = 0; size_t max_blocks = 256; const uint64_t max_age = 8;
rxc::Table table;
std::atomic<uint64_t> rec_handles{0}, rec_ns{0}, rec_ops{0}, rec_state{0}, rec_ent{0}, rec_red{0}, rec_dead{0}, rec_draws{0}, rec_complete{0}, rec_refused{0}, rec_calls{0}, rec_inh[rxc::G_N] = {}, rec_inh_fixed[6] = {}, rec_serial{0}, rec_bytes{0};
uint64_t exec_pre = 0, exec_fallback = 0, exec_discard = 0, exec_ops = 0, exec_ent = 0, exec_delta = 0, apply_ns = 0, apply_n = 0, ver_blocks = 0, ver_cmp = 0, ver_bad = 0, ver_bad_total = 0;
struct Layout { uint32_t rt, rt_n, vp, sc, attrib, stream, vb, ub, sb, tex, samp, img, blend, blend_n, color, color_n, mask, mask_n, ms, ms_n, poly, poly_n, ds, ds_n, blend_color, bias, st_cmp, st_wr, st_ref, copy_stride, copy_image_stride, bounds, bounds_n, restart, size; } L;
void layout() {
    L.rt = offsetof(State, rt); L.rt_n = sizeof(state.rt); L.vp = offsetof(State, viewport); L.sc = offsetof(State, scissor); L.attrib = offsetof(State, attrib); L.stream = offsetof(State, stream); L.vb = offsetof(State, vb);
    L.ub = offsetof(State, ub); L.sb = offsetof(State, sb); L.tex = offsetof(State, tex); L.samp = offsetof(State, samp); L.img = offsetof(State, img);
    L.blend = offsetof(State, blend); L.blend_n = sizeof(state.blend[0]); L.color = offsetof(State, color); L.color_n = sizeof(state.color); L.mask = offsetof(State, mask); L.mask_n = sizeof(state.mask);
    L.ms = offsetof(State, ms); L.ms_n = sizeof(state.ms); L.poly = offsetof(State, poly); L.poly_n = sizeof(state.poly); L.ds = offsetof(State, ds); L.ds_n = sizeof(state.ds);
    L.blend_color = offsetof(State, blend_color); L.bias = offsetof(State, bias); L.st_cmp = offsetof(State, stencil_compare); L.st_wr = offsetof(State, stencil_write); L.st_ref = offsetof(State, stencil_ref);
    L.copy_stride = offsetof(State, copy_stride); L.copy_image_stride = offsetof(State, copy_image_stride); L.bounds = offsetof(State, bounds); L.bounds_n = sizeof(state.bounds); L.restart = offsetof(State, restart); L.size = sizeof(State);
    static_assert(sizeof(VkViewport) == 24 && offsetof(VkViewport, minDepth) == 16, "recxl: VkViewport layout");
    static_assert(sizeof(VkRect2D) == 16 && offsetof(VkRect2D, extent) == 8, "recxl: VkRect2D layout");
    static_assert(sizeof(NVNbufferRange) == 16 && offsetof(NVNbufferRange, size) == 8 && offsetof(p_bind_buf, addr) == 8 && offsetof(p_bind_buf, size) == 16, "recxl: bind_buf layout");
    static_assert(offsetof(p_bind_handles, h) == 16 && offsetof(p_bind_vattr, st) == 8 && offsetof(p_bind_vstream, st) == 8 && offsetof(p_bind_vbuf, r) == 8 && offsetof(p_viewports, v) == 8 && offsetof(p_bind_state, bytes) == 4, "recxl: payload layouts");
    static_assert(offsetof(p_stencil, value_mask) == 4 && offsetof(p_stencil, mask) == 8 && offsetof(p_stencil, ref) == 12, "recxl: stencil payload");
    static_assert(sizeof(blend_st) == 8 && sizeof(state.bias) == 12 && sizeof(p_poly_offset) == 12 && sizeof(state.blend_color) == 16 && sizeof(p_blend_color) == 16, "recxl: state slices");
}
void init() { if (mode >= 0) return; layout(); mode = int(std::clamp(ctl_num("DM_GFX_RECXL", 0), 0ll, 1ll)); elim = int(ctl_num("DM_GFX_RECXL_ELIM", 3)) & 3; verify_n = int(std::max(0ll, ctl_num("DM_GFX_RECXL_VERIFY", 0)));
    max_blocks = size_t(std::clamp(ctl_num("DM_GFX_RECXL_MAX", 256), 16ll, 4096ll)); table.max_blocks = max_blocks; rec_mode.store(mode, std::memory_order_release);
    xbg_logf("NVN recxl DM_GFX_RECXL=%d (record-time pre-translation of command buffers on the game's recording threads) ELIM=%#x (1 redundant writes, 2 dead stores) VERIFY=%d MAX=%zu blocks; live via DM_CTL", mode, elim, verify_n, max_blocks); }
inline bool active() { return mode > 0; }
// DM_CTL (translation thread, at a guest submit)
const char *live(const char *k, long long n) { init();
    if (!strcmp(k, "DM_GFX_RECXL")) { mode = int(std::clamp(n, 0ll, 1ll)); rec_mode.store(mode, std::memory_order_release); if (!mode) table.clear(); return mode ? "applied (handles recorded from now get blocks)" : "applied (off, blocks dropped)"; }
    if (!strcmp(k, "DM_GFX_RECXL_ELIM")) { elim = int(n) & 3; return "applied to handles recorded from now"; }
    if (!strcmp(k, "DM_GFX_RECXL_VERIFY")) { verify_n = int(std::max(0ll, n)); return "applied to handles recorded from now"; }
    if (!strcmp(k, "DM_GFX_RECXL_MAX")) { max_blocks = size_t(std::clamp(n, 16ll, 4096ll)); table.max_blocks = max_blocks; return "applied"; }
    return "unknown"; }
// ---- record side (any thread; touches only the handle's command memory, the table and the counters) ----
static const uint8_t zero64[64] = {};
inline bool any_known(const rxc::Shadow &sh, uint32_t base, uint32_t stride, uint32_t count) { for (uint32_t i = 0; i < count; i++) if (sh.known(base + i * stride, stride)) return true; return false; }
rxc::Block *compile(const uint8_t *begin, const bool red, const bool dead, const bool verify) {
    thread_local rxc::Shadow sh;
    rxc::Block *b = new rxc::Block; b->handle = uintptr_t(begin); b->frame = stats.presents.load(std::memory_order_relaxed); b->verify = verify;
    rxc::Builder bd(*b, sh, L.size, red, dead); bool prog_set = false;
    nrec::Rec *nr = nrec::rec_begin(b, &sh);   // [ETERNAL nrec6] DM_GFX_NREC: native recording in the same walk (null: off / a verify block)
    const uint8_t *pc = begin;
    auto state = [&](uint32_t dst, uint32_t len, const uint8_t *src, rxc::Cls cls, uint8_t st) { if (nr) nrec::st_write(nr, dst, len, src); bd.push_state(dst, len, src, cls, st); };
    for (unsigned guard = 0; b->valid; guard++) {
        if (guard > 4000000) { bd.refuse("record limit"); break; }
        op_hdr h; memcpy(&h, pc, 8); if (h.size < 8 || (h.size & 7)) { bd.refuse("bad record size"); break; }
        const uint8_t *p = pc + 8; const uint32_t n = h.size - 8; ++b->n_ops; if (h.op < 128) ++b->hist[h.op];
        if (h.op == OP_END) { b->end = uintptr_t(pc + h.size); break; }
        if (h.op == OP_JUMP) { if (n < 8) { bd.refuse("truncated jump"); break; } uint64_t t; memcpy(&t, p, 8); pc = reinterpret_cast<const uint8_t*>(uintptr_t(t)); continue; }
        bool st_op = true;
        switch (h.op) {
        case OP_BEGIN: st_op = false; break;
        case OP_SET_RT: if (n < sizeof(p_set_rt)) { bd.refuse("set_rt"); break; } state(L.rt, L.rt_n, p, rxc::C_PLAIN, 0); break;
        case OP_VIEWPORTS: { if (n < sizeof(p_viewports)) { bd.refuse("viewports"); break; } int32_t fn[2]; memcpy(fn, p, 8); if (fn[0] != 0 || fn[1] != 1) { bd.refuse("multi viewport"); break; } state(L.vp, 16, p + 8, rxc::C_PLAIN, 0); break; }
        case OP_SCISSOR: { if (n < sizeof(p_scissor)) { bd.refuse("scissor"); break; } int32_t v[4]; memcpy(v, p, 16); if (v[2] < 0 || v[3] < 0) { bd.refuse("scissor dims"); break; } state(L.sc, 16, p, rxc::C_PLAIN, 0); break; }
        case OP_DEPTH_RANGE: if (n < 8) { bd.refuse("depth range"); break; } state(L.vp + 16, 8, p, rxc::C_PLAIN, 0); break;
        case OP_BIND_STATE: { if (n < sizeof(p_bind_state)) { bd.refuse("bind_state"); break; } int32_t kind; memcpy(&kind, p, 4); const uint8_t *bytes = p + 4;
            switch (kind) {
            case 0: { const uint32_t target = bytes[0] & 7u; state(L.blend + target * L.blend_n, L.blend_n, bytes, rxc::C_PLAIN, 0); break; }   // blend_st: target in the low 3 bits
            case 1: state(L.color, L.color_n, bytes, rxc::C_PLAIN, 0); break;
            case 2: state(L.mask, L.mask_n, bytes, rxc::C_PLAIN, 0); break;
            case 3: state(L.ms, L.ms_n, bytes, rxc::C_PLAIN, 0); break;
            case 4: state(L.poly, L.poly_n, bytes, rxc::C_PLAIN, 0); break;
            case 5: state(L.ds, L.ds_n, bytes, rxc::C_PLAIN, 0); break;
            default: bd.refuse("state kind"); }
            break; }
        case OP_BIND_VATTR: { int32_t fn[2]; if (n < 8) { bd.refuse("vattr"); break; } memcpy(fn, p, 8); if (fn[0] != 0 || fn[1] < 0 || fn[1] > 16 || n < 8 + uint32_t(fn[1]) * 4) { bd.refuse("vattr range"); break; }
            if (fn[1]) state(L.attrib, uint32_t(fn[1]) * 4, p + 8, rxc::C_PLAIN, 0); if (fn[1] < 16) state(L.attrib + uint32_t(fn[1]) * 4, uint32_t(16 - fn[1]) * 4, zero64, rxc::C_PLAIN, 0); break; }   // replace: the rest is zeroed
        case OP_BIND_VSTREAM: { int32_t fn[2]; if (n < 8) { bd.refuse("vstream"); break; } memcpy(fn, p, 8); if (fn[0] < 0 || fn[1] < 0 || fn[0] + fn[1] > 16 || n < 8 + uint32_t(fn[1]) * sizeof(vs_st)) { bd.refuse("vstream range"); break; }
            state(L.stream + uint32_t(fn[0]) * sizeof(vs_st), uint32_t(fn[1]) * sizeof(vs_st), p + 8, rxc::C_PLAIN, 0); break; }
        case OP_BIND_VBUF: { int32_t fn[2]; if (n < 8) { bd.refuse("vbuf"); break; } memcpy(fn, p, 8); if (fn[0] < 0 || fn[1] < 0 || fn[0] + fn[1] > 16 || n < 8 + uint32_t(fn[1]) * 16) { bd.refuse("vbuf range"); break; }
            state(L.vb + uint32_t(fn[0]) * 16, uint32_t(fn[1]) * 16, p + 8, rxc::C_PLAIN, 0); break; }
        case OP_BIND_UBO: case OP_BIND_SSBO: { if (n < sizeof(p_bind_buf)) { bd.refuse("bind_buf"); break; } int32_t si[2]; memcpy(si, p, 8); if (si[0] < 0 || si[0] >= 6 || si[1] < 0 || si[1] >= 16) { bd.refuse("buffer slot"); break; }
            state((h.op == OP_BIND_UBO ? L.ub : L.sb) + (uint32_t(si[0]) * 16 + uint32_t(si[1])) * 16, 16, p + 8, h.op == OP_BIND_UBO ? rxc::C_UB : rxc::C_SB, uint8_t(si[0])); break; }
        case OP_BIND_TEX: case OP_BIND_SAMP: case OP_BIND_IMG: { if (n < 16) { bd.refuse("bind_handles"); break; } int32_t a[3]; memcpy(a, p, 12);
            if (a[0] < 0 || a[0] >= 6 || a[1] < 0 || a[2] < 0 || a[2] > 32 || a[1] + a[2] > (h.op == OP_BIND_IMG ? 16 : 128) || n < 16 + uint32_t(a[2]) * 8) { bd.refuse("handle range"); break; }
            const uint32_t base = h.op == OP_BIND_IMG ? L.img + uint32_t(a[0]) * 16 * 8 : (h.op == OP_BIND_SAMP ? L.samp : L.tex) + uint32_t(a[0]) * 128 * 8;
            state(base + uint32_t(a[1]) * 8, uint32_t(a[2]) * 8, p + 16, rxc::C_TSI, uint8_t(a[0])); break; }
        case OP_STENCIL: { if (n < sizeof(p_stencil)) { bd.refuse("stencil"); break; } int32_t a[5]; memcpy(a, p, 20); if (a[0] < 0 || a[0] > 3 || a[4] < 0 || a[4] > 2) { bd.refuse("stencil face"); break; }
            const uint32_t dst = a[4] == 0 ? L.st_cmp : a[4] == 1 ? L.st_wr : L.st_ref; const uint8_t *src = p + (a[4] == 0 ? 4 : a[4] == 1 ? 8 : 12);
            for (uint32_t i = 0; i < 2; i++) if (a[0] & (1 << i)) state(dst + i * 4, 4, src, rxc::C_PLAIN, 0); break; }
        case OP_POLY_OFFSET: if (n < 12) { bd.refuse("poly offset"); break; } state(L.bias, 12, p, rxc::C_PLAIN, 0); break;
        case OP_BLEND_COLOR: if (n < 16) { bd.refuse("blend color"); break; } state(L.blend_color, 16, p, rxc::C_PLAIN, 0); break;
        case OP_COPY_STRIDE: case OP_COPY_IMAGE_STRIDE: { if (n < 8) { bd.refuse("copy stride"); break; } int64_t s; memcpy(&s, p, 8); if (s < 0) { bd.refuse("negative stride"); break; } state(h.op == OP_COPY_STRIDE ? L.copy_stride : L.copy_image_stride, 8, p, rxc::C_PLAIN, 0); break; }
        case OP_COUNT_ + 5: if (n < L.bounds_n) { bd.refuse("depth bounds"); break; } state(L.bounds, L.bounds_n, p, rxc::C_PLAIN, 0); break;
        case OP_X_PRIM_RESTART: if (n < 8) { bd.refuse("prim restart"); break; } state(L.restart, 8, p, rxc::C_PLAIN, 0); break;
        default: st_op = false;
            if (h.op == OP_BIND_PROGRAM) prog_set = true;
            else if (h.op == OP_CALL) ++b->n_calls;
            else if (h.op == OP_DRAW || h.op == OP_DRAW_IDX || h.op == OP_COUNT_ + 3 || h.op == OP_COUNT_ + 7 || h.op == OP_COUNT_ + 8) {   // M6 census at a draw: what this buffer set itself
                ++b->n_draw; bool complete = true;
                auto inh = [&](rxc::Group g, bool known) { if (!known) { ++b->inherited[g]; complete = false; } };
                inh(rxc::G_PROG, prog_set); inh(rxc::G_RT, sh.known(L.rt, L.rt_n)); inh(rxc::G_VP, sh.known(L.vp, 16)); inh(rxc::G_SC, sh.known(L.sc, 16)); inh(rxc::G_ATTRIB, sh.known(L.attrib, 64));
                inh(rxc::G_STREAM, any_known(sh, L.stream, sizeof(vs_st), 16));
                { const bool fk[6] = { sh.known(L.blend, L.blend_n), sh.known(L.color, L.color_n), sh.known(L.mask, L.mask_n), sh.known(L.ms, L.ms_n), sh.known(L.poly, L.poly_n), sh.known(L.ds, L.ds_n) };   // [ETERNAL nrec] the split of G_FIXED
                  for (unsigned i = 0; i < 6; i++) if (!fk[i]) ++b->inh_fixed[i];
                  inh(rxc::G_FIXED, fk[0] && fk[1] && fk[2] && fk[3] && fk[4] && fk[5]); }
                const bool stencil_any = sh.known(L.blend_color, 16) || sh.known(L.bias, 12) || any_known(sh, L.st_cmp, 4, 2) || any_known(sh, L.st_wr, 4, 2) || any_known(sh, L.st_ref, 4, 2); if (!stencil_any) ++b->inherited[rxc::G_STENCIL];
                if (!any_known(sh, L.vb, 16, 16)) ++b->inherited[rxc::G_VB]; if (!any_known(sh, L.ub, 16, 96)) ++b->inherited[rxc::G_UB]; if (!any_known(sh, L.tex, 8, 6 * 128)) ++b->inherited[rxc::G_TEX];
                if (complete) ++b->n_complete; }
            bd.push_op(uint16_t(h.op), p, n);
            if (nr) nrec::op(nr, h.op, p, n, uint32_t(b->ops.size() - 1));   // [ETERNAL nrec6]
        }
        if (st_op) { ++b->n_state; if (verify) bd.push_orig(uint16_t(h.op), p, n); }   // verify: the serial path runs the compiled record too (before the run's delta reaches the shadow)
        pc += h.size;
    }
    bd.close_run();
    if (nr) nrec::rec_end(nr, b);   // [ETERNAL nrec6]
    return b;
}
} // namespace recxl
extern "C" void xbg_recxl_record(const uint8_t *begin) {
    using namespace recxl;
    if (rec_mode.load(std::memory_order_acquire) <= 0 || !begin) return;
    const uint64_t t0 = timing_clock();
    const uint64_t serial = rec_serial.fetch_add(1, std::memory_order_relaxed) + 1;
    const bool verify = verify_n > 0 && serial % uint64_t(verify_n) == 0;
    rxc::Block *b = compile(begin, (elim & 1) != 0, (elim & 2) != 0, verify); b->serial = serial;
    rec_handles.fetch_add(1, std::memory_order_relaxed); rec_ops.fetch_add(b->n_ops, std::memory_order_relaxed); rec_state.fetch_add(b->n_state, std::memory_order_relaxed);
    rec_ent.fetch_add(b->ent.size(), std::memory_order_relaxed); rec_red.fetch_add(b->n_red, std::memory_order_relaxed); rec_dead.fetch_add(b->n_dead, std::memory_order_relaxed);
    rec_draws.fetch_add(b->n_draw, std::memory_order_relaxed); rec_complete.fetch_add(b->n_complete, std::memory_order_relaxed); rec_calls.fetch_add(b->n_calls, std::memory_order_relaxed);
    for (unsigned g = 0; g < rxc::G_N; g++) rec_inh[g].fetch_add(b->inherited[g], std::memory_order_relaxed);
    for (unsigned i = 0; i < 6; i++) rec_inh_fixed[i].fetch_add(b->inh_fixed[i], std::memory_order_relaxed);   // [ETERNAL nrec]
    if (!b->valid) { rec_refused.fetch_add(1, std::memory_order_relaxed); static std::atomic<unsigned> told{0}; if (told.fetch_add(1) < 8) xbg_logf("NVN recxl: handle %p refused (%s): the serial path runs it", (const void*)begin, b->why ? b->why : "?"); delete b; }
    else table.put(b);
    rec_ns.fetch_add(timing_clock() - t0, std::memory_order_relaxed);
}
namespace recxl {
// ---- submit side (translation thread, engine mutex held) ----
const struct { uint32_t off; const char *name; } field_names[] = {
    { offsetof(State, rt), "rt" }, { offsetof(State, shader), "shader" }, { offsetof(State, ub), "ub" }, { offsetof(State, sb), "sb" }, { offsetof(State, vb), "vb" }, { offsetof(State, tex), "tex" }, { offsetof(State, samp), "samp" }, { offsetof(State, img), "img" },
    { offsetof(State, texture_pool), "texture_pool" }, { offsetof(State, sampler_pool), "sampler_pool" }, { offsetof(State, attrib), "attrib" }, { offsetof(State, stream), "stream" }, { offsetof(State, blend), "blend" }, { offsetof(State, color), "color" }, { offsetof(State, mask), "mask" },
    { offsetof(State, ms), "ms" }, { offsetof(State, poly), "poly" }, { offsetof(State, ds), "ds" }, { offsetof(State, viewport), "viewport" }, { offsetof(State, scissor), "scissor" }, { offsetof(State, blend_color), "blend_color" }, { offsetof(State, bias), "bias" },
    { offsetof(State, stencil_compare), "stencil_compare" }, { offsetof(State, stencil_write), "stencil_write" }, { offsetof(State, stencil_ref), "stencil_ref" }, { offsetof(State, copy_stride), "copy_stride" }, { offsetof(State, copy_image_stride), "copy_image_stride" },
    { offsetof(State, patch_size), "patch_size" }, { offsetof(State, bounds), "bounds" }, { offsetof(State, restart), "restart" }, { offsetof(State, depth_clamp), "depth_clamp" }, { offsetof(State, rast_discard), "rast_discard" }, { offsetof(State, restart_eff), "restart_eff" }, { offsetof(State, count_samples), "count_samples" }, { offsetof(State, samples_passed), "samples_passed" } };
const char *field_of(size_t off) { const char *n = "?"; for (auto &f : field_names) if (off >= f.off) n = f.name; return n; }
void report(double f) {
    init(); if (!f || (mode <= 0 && !rec_handles.load())) return;
    const double rh = double(rec_handles.exchange(0)), rns = double(rec_ns.exchange(0)), rops = double(rec_ops.exchange(0)), rst = double(rec_state.exchange(0)), rent = double(rec_ent.exchange(0)), rred = double(rec_red.exchange(0)), rdead = double(rec_dead.exchange(0)), rdr = double(rec_draws.exchange(0)), rcomp = double(rec_complete.exchange(0)), rref = double(rec_refused.exchange(0)), rcall = double(rec_calls.exchange(0));
    char inh[400]; int at = 0; for (unsigned g = 0; g < rxc::G_N; g++) { const double v = double(rec_inh[g].exchange(0)); at += snprintf(inh + at, sizeof inh - size_t(at), " %s=%.0f", rxc::group_names[g], v / f); }
    { static const char *const fn[6] = { "blend0", "color", "mask", "ms", "poly", "ds" }; at += snprintf(inh + at, sizeof inh - size_t(at), " (fixed_by"); for (unsigned i = 0; i < 6; i++) at += snprintf(inh + at, sizeof inh - size_t(at), " %s=%.0f", fn[i], double(rec_inh_fixed[i].exchange(0)) / f); at += snprintf(inh + at, sizeof inh - size_t(at), ")"); }   // [ETERNAL nrec] which part of fixed
    xbg_logf("NVN PERF recxl mode=%d elim=%#x verify=%d | rec handles=%.1f refused=%.1f calls=%.1f ops=%.0f state=%.0f entries=%.0f redundant=%.0f dead=%.0f rec_ms=%.2f (%.0f ns/op, on the recording threads) | draws=%.0f complete=%.0f inherited:%s | exec blocks=%.1f fallback=%.1f discard=%.1f ops=%.0f deltas=%.0f entries=%.0f apply_ns/entry=%.0f | verify blocks=%llu cmp=%llu bad=%llu | table=%zu blocks %.2f MB replaced=%llu expired=%llu dropped=%llu",
        mode, elim, verify_n, rh / f, rref / f, rcall / f, rops / f, rst / f, rent / f, rred / f, rdead / f, rns / 1e6 / f, rops ? rns / rops : 0.0, rdr / f, rcomp / f, inh,
        double(exec_pre) / f, double(exec_fallback) / f, double(exec_discard) / f, double(exec_ops) / f, double(exec_delta) / f, double(exec_ent) / f, apply_n ? double(apply_ns) / double(apply_n) : 0.0,
        (unsigned long long)ver_blocks, (unsigned long long)ver_cmp, (unsigned long long)ver_bad, table.size(), double(table.bytes()) / 1048576.0, (unsigned long long)table.replaced, (unsigned long long)table.expired, (unsigned long long)table.dropped);
    exec_pre = exec_fallback = exec_discard = exec_ops = exec_delta = exec_ent = apply_ns = apply_n = 0; ver_blocks = ver_cmp = ver_bad = 0; table.replaced = table.expired = table.dropped = 0; }
// At a guest submit: blocks of handles never submitted go after max_age frames.
inline void submit_tick() { init(); if (mode <= 0) return; static uint64_t last = 0; const uint64_t fr = stats.presents.load(std::memory_order_relaxed); if (fr != last) { last = fr; table.expire(fr, max_age); } }
} // namespace recxl
