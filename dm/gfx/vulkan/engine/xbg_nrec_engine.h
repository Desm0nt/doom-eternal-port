// [ETERNAL nrec6] S6 of docs/NVN_NATIVE_DRIVER_PLAN_2026-11-05.md (execution log E14): native recording of draws on the game's recording threads (DM_GFX_NREC).
// Textually included by xbg_game.cpp right before draw() (needs State, Shader, zc, descbuf, dynall, dynst, bindless, Pass / create_pass / begin_pass, the occlusion
// run helpers, the diagnostics' switches). The record side runs inside recxl::compile (xbg_recxl_engine.h): the same walk of a handle at nvnCommandBufferEndRecording
// on the game thread that compiles the state deltas; the submit side runs inside execute_pre (xbg_game.cpp) on nvn-translate.
//
// Where the Switch does it: each nvnCommandBuffer* call writes GPU methods on the calling job thread; nvnQueueSubmitCommands only links them. Here:
//  - record (game thread, no engine lock): the recorder keeps its own State (rec): the queue's last state (carry, published by nvn-translate after each handle) plus
//    the handle's own writes. A draw whose translation is known (a recipe, below) and whose every input is a zero-copy range is encoded into a secondary command
//    buffer (VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, inheriting the recipe's render pass and the primary's occlusion query): pipeline, dynamic state, set 0
//    as descriptor-buffer bytes in a thread-local ring (vkGetDescriptorEXT), set 1 = the shared bindless heap, vertex / index buffers, the draw. Consecutive native
//    draws of one render-target tuple share a secondary (a run); state records, program binds and uniform updates that no earlier draw of the run reads stay inside a
//    run, anything else ends it. Every other draw (DEFER, with a reason) and op stays a record for the old path.
//  - recipes (nvn-translate): draw() publishes, for the state it just translated, what the old code chose (dynall pipeline, layout, render pass, dynamic values,
//    vertex bindings, the set-0 block layout and where each element comes from). The translation itself is never duplicated: a recorder that finds no recipe
//    for its state DEFERs that draw; the old path then publishes one and the next frame hits.
//  - submit (nvn-translate, execute_pre): at a run's first draw the State bytes the run depends on and the recorder did not write itself (taken from carry) are
//    compared with the real State (plus shader[], count_samples, the generations, the diagnostics); a mismatch runs the whole run on the old path. A run that
//    passes skips its draws and, at its last draw, opens the pass with draw()'s own code (create_pass, parts, occlusion run, begin_pass, lazy clear) and
//    executes the secondary there (render passes begin with INLINE_AND_SECONDARY contents: VK_EXT_nested_command_buffer, pass_contents()).
//  - S6d: by default occlusion queries stay the engine's (ResetCounter / ReportCounter end runs; the secondary's draws count in the query the primary has open:
//    inheritedQueries, occlusionQueryEnable, PRECISE) and a render-enable condition record ends a run (the condition in effect at the submit decides the whole
//    run as condr::skip_draw would). DM_GFX_NREC_OPS bits 4 / 8 keep both inside runs (own queries, GPU predicate words): see the switch's comment below.
// DM_GFX_NREC (boot >0 for the device: nested command buffers; then live 0/1/2): 0 off; 1 on; 2 verify: record natively, never execute the secondaries; the old path
// runs every draw and compares at its bind site what it bound with what the recorder encoded (pipeline, dynamic values, viewport / scissor, set-0 buffers, vertex /
// index buffers, draw arguments, pointer blocks, the condition record, the draws under each samples report): 【红】NVN nrec verify; it runs mode 1's checks at a
// run's first record and compares only the runs mode 1 would execute. Needs DM_GFX_RECXL=1, DM_GFX_DESC_BUF=1, DM_GFX_BINDLESS_HEAP=1, zero-copy with
// DM_GFX_ZC_STICKY=2, no record thread; works with today's static pipelines and with DM_GFX_PIPE_SHADERS=1. DM_GFX_NREC_OPS (below) adds what v1 deferred.
// NVN PERF nrec: per frame recorded handles / draws native / deferred by reason, runs, run draws, rec_ms (game threads) and per thread, recipes, submit: runs
// executed / fallen back by reason, front_us per native draw, verify checks / bad.
#pragma once
#include <shared_mutex>
#include "xbg_nrec_stock.h"   // the recording threads' secondary command buffers (pure; tests/nrec_stock_test.cpp)
extern "C" void dm_nrec_thread_place(void) __attribute__((weak));   // [ETERNAL nrec6] S7.2 (vulkan_present.cpp): DM_PIN_REC / DM_PIN_REC_MASK

namespace nrec {
// ---- switches ----
int mode = -1; std::atomic<int> rec_mode{0}; const char *why_off = "";
enum Def { D_RECIPE, D_PROG, D_QUAD, D_GS, D_UI, D_U8, D_OTHERDRAW, D_SRC, D_VB, D_IB, D_UB, D_SB, D_WRITE, D_REQUEST, D_VIEWPORT, D_SUPPORT, D_RING, D_EMPTY, D_PTR, D_BDA, D_SHORT, D_CBCAP, D_N };
static const char *const def_names[D_N] = { "recipe", "prog", "quad", "gs", "ui", "u8", "otherdraw", "src", "vb", "ib", "ub", "sb", "write", "request", "viewport", "support", "ring", "empty", "ptr", "bda", "short", "cbcap" };
enum Fb { F_GLOBAL, F_AGE, F_GEN, F_SHADER, F_SLICE, F_COND, F_COUNT, F_PENDING, F_PTR, F_BDA, F_N };
static const char *const fb_names[F_N] = { "global", "age", "gen", "shader", "slice", "cond_gpu", "count", "pending", "ptr", "bda" };
// DM_GFX_NREC_OPS=<mask> (default 0, live via DM_CTL; recipes are dropped on a change): what else the recorders take natively.
//  1 = source-11 bindings the module reads through a pointer block (DM_GFX_BDA, read-only): the recorder reads the pointer words from the uniform buffer its State
//      binds, finds the zero-copy chunk in its snapshot and writes the 32-byte block (base = the chunk's device address + offset, limit = the rest of the chunk,
//      slot / oob from the recipe) into its data ring. At the submit the words are read again as the old path reads them (ubo_word: overlay, then guest memory;
//      fallback ptr) and bda::decide runs for every distinct pointer of the run (sticky / cooling / pending / virtual-page rules: fallback bda unless it is
//      direct with the same base and limit). Needs DM_GFX_BDA_WIDEN > 0 and no DM_GFX_BDA_LIMIT=cap (then the decision does not depend on the guessed size).
//  2 = indexed draws whose culling geometry shader draw() drops (DM_GFX_GSCULL_BYPASS 4: the depth pre-pass, ~3600 of ~5800 draws at the heavy spot). The recorder's
//      State holds the GS; draw() publishes the recipe of the GS-less draw under a key WITH the GS (the drop is unconditional for that key: bypass mode, a culling
//      GS, indexed, no fragment shader or mode >= 3), so a recipe found for a State with a GS means "this draw runs without it". Not with the record map
//      (bypass modes 1-3) or DM_GFX_PREPASS_CULL. NVN PERF prepass counts the native ones too (not its prepass_vi list).
//  4 = S6d: ResetCounter / ReportCounter(SAMPLES_PASSED) stay inside a run (id Tech 7's pre-pass is Reset, draw, Report per object: every run was one draw).
//      Such a run owns its occlusion queries: the recorder begins one (PRECISE) at the first counted draw after the run's start / a reset / a report and ends it
//      at the next reset / report / the run's end, from a query pool of its thread and generation (reset from the host: VK_EXT_host_query_reset, enabled with
//      DM_GFX_NREC at boot); the primary's open query is ended before the secondary executes (nothing is inherited). The engine's counters stay the engine's:
//      when the run executes, nvn-translate replays its events in order (reset: a new epoch; query: an entry of the epoch + of the slot's nrec_q, read at the
//      slot's retire; report: a PendingReport of the epoch with a derived timestamp, as DM_GFX_SAMPLES_TS=0 gives every samples report), so reports, the report
//      table and the render-enable predicate read them as before. A run the condition leaves out replays its resets / reports without queries (they read 0, as
//      the old path's would). Not with gfx-no-occlusion / DM_GFX_OCC_TAIL (global: occ); a fence sync ends such a run. Timestamp reports and ReportValue: old path.
//  8 = S6d: SetRenderEnable / SetRenderEnableConditional stay inside a run (the shading passes set a condition per object: ~4100 a frame, every run was one draw).
//      The predicate stays the host's (condr::evaluate from the report table / guest memory, DM_GFX_COND_RENDER 2 / 3), but it is applied by the GPU: the recorder
//      wraps the draws after a condition record (and the run's first draws, which run under the condition in effect before it) in
//      vkCmdBeginConditionalRenderingEXT / End over a 32-bit word of its thread's predicate ring; when the run executes, nvn-translate replays the records in
//      order through condr::set and writes each word (0 = the host would leave the draws out). A skipped draw still costs the GPU its state commands (as on the
//      Switch); a run without a condition record that the host leaves out whole is still not executed at all. VK_EXT_conditional_rendering is enabled with
//      DM_GFX_NREC>0 at boot. DM_GFX_COND_RENDER=1 (the engine's own GPU predicate) keeps such runs on the old path (fallback cond_gpu).
// DM_GFX_NREC_RUN_MAX=<draws> (default 512, live): a run ends after that many draws (bits 4 / 8 make runs as long as a pass: one run executes in one slot, so
// an unbounded one would hand the GPU a whole pass late and leave slot cuts nothing to cut between).
// DM_GFX_NREC_RUN_MIN=<draws> (default 2, live): a run that ends with fewer draws is discarded at the record (defer short): its draws go to the old path and
// its command buffer back to the thread's stock. A one-draw run cannot win: executing it costs nvn-translate the pass check, vkCmdExecuteCommands and the
// full rebind of the next inline draw. 1 = keep every run (the widest verify coverage).
// DM_GFX_NREC_CB_MAX=<n> (default 1024, live): secondary command buffers in existence, all recording threads together (each is a ~54 KB driver allocation,
// fast15); beyond it a run cannot begin and its draw is deferred (defer cbcap). NVN PERF nrec: cb total / idle / cap.
//  16 = draws of pool shaders that need the CPU residency request (not instrumented for DM_GFX_BINDLESS_FEEDBACK: defer request, ~4180 a frame in fast15) are
//      recorded natively; when their run executes, nvn-translate runs bindless::sync for each such draw at its record, with the State of that moment, exactly
//      as draw() begins (the request, the heap walk, uploads into the prologue): the residency logic is the old path's, only the draw is native.
std::atomic<int> ops_mask{0}; std::atomic<uint32_t> run_max{512}, run_min{2}; nrst::Budget cb_budget; uint64_t ops_ctl = ~0ull; uint64_t v_unread = 0, s_req = 0;
inline bool op_on(int bit) { return (ops_mask.load(std::memory_order_relaxed) & bit) != 0; }
std::atomic<uint64_t> r_handles{0}, r_ns{0}, r_draws{0}, r_native{0}, r_runs{0}, r_def[D_N] = {}, r_thread_ns[8] = {};
uint64_t v_copied = 0, s_runs = 0, s_draws = 0, s_fb[F_N] = {}, s_fb_draws = 0, s_ns = 0, s_blocks = 0, v_checks = 0, v_bad = 0, v_bad_total = 0, pub_new = 0, pub_n = 0;
uint64_t s_skip_runs = 0, s_skip_draws = 0, s_cond_runs = 0, v_runs = 0, s_global[18] = {};   // skip: runs the render-enable condition left out (the host's predicate); cond: runs executed under a condition; v_runs: verify runs compared; s_global: which global switch refused
bool init_done = false; PFN_vkCmdExecuteCommands p_exec = nullptr;   // not in the trampoline table (android/vk_tramp_names.h): from the device
bool prereq(const char *&why) {
    if (!(&dm_vk_nested && dm_vk_nested > 0)) { why = "no VK_EXT_nested_command_buffer (DM_GFX_NREC>0 must be in the env at boot)"; return false; }
    if (!cfg.enabled_core.inheritedQueries || !cfg.enabled_core.occlusionQueryPrecise) { why = "no inheritedQueries / occlusionQueryPrecise"; return false; }
    if (descbuf::mode.load() <= 0) { why = "needs DM_GFX_DESC_BUF=1"; return false; }
    if (bindless::heap_mode() <= 0) { why = "needs DM_GFX_BINDLESS_HEAP=1"; return false; }
    if (zc::enabled <= 0 || zcst::on() < 2) { why = "needs zero-copy with DM_GFX_ZC_STICKY=2 (native draws read guest memory in place; replay-time writes over it must be GPU-ordered)"; return false; }
    if (!descbuf::p_get || !descbuf::p_bind || !descbuf::p_offs || !descbuf::p_addr) { why = "descriptor-buffer entry points missing"; return false; }
    if (!p_exec) p_exec = (PFN_vkCmdExecuteCommands)vkGetDeviceProcAddr(cfg.device, "vkCmdExecuteCommands"); if (!p_exec) { why = "no vkCmdExecuteCommands"; return false; }
    return true; }
void init() { if (init_done) return; init_done = true; mode = int(std::clamp(ctl_num("DM_GFX_NREC", 0), 0ll, 2ll));
    if (mode && !prereq(why_off)) { xbg_logf("NVN nrec DM_GFX_NREC=%d REFUSED: %s", mode, why_off); mode = 0; }
    else if (mode) xbg_logf("NVN nrec DM_GFX_NREC=%d (%s): draws recorded into secondary command buffers on the game's recording threads (needs DM_GFX_RECXL=1); live via DM_CTL", mode, mode == 2 ? "verify: the old path runs and compares" : "on");
    rec_mode.store(mode, std::memory_order_release); }
void recipes_clear(); inline bool q_ok(); inline bool c_ok();
// nvn-translate, every guest submit: the live sub-switch
inline void ops_refresh() { const uint64_t g = ctl_gen.load(std::memory_order_acquire); if (g == ops_ctl) return; ops_ctl = g; const int m = int(ctl_num("DM_GFX_NREC_OPS", 0)) & 31; run_max.store(uint32_t(std::clamp(ctl_num("DM_GFX_NREC_RUN_MAX", 512), 1ll, 1000000ll)), std::memory_order_relaxed);
    run_min.store(uint32_t(std::clamp(ctl_num("DM_GFX_NREC_RUN_MIN", 2), 1ll, 1000000ll)), std::memory_order_relaxed); cb_budget.cap.store(uint32_t(std::clamp(ctl_num("DM_GFX_NREC_CB_MAX", 1024), 16ll, 3072ll)), std::memory_order_relaxed);
    if (m != ops_mask.load(std::memory_order_relaxed)) { xbg_logf("NVN nrec DM_GFX_NREC_OPS=%#x (1 pointer blocks of source-11 bindings, 2 pre-pass draws whose culling GS draw() drops, 4 samples resets / reports inside runs with their own occlusion queries, 8 render-enable conditions inside runs as GPU predicates, 16 pool shaders with the CPU request at the submit) DM_GFX_NREC_RUN_MAX=%u RUN_MIN=%u CB_MAX=%u", m, run_max.load(), run_min.load(), cb_budget.cap.load()); if (m & 4) q_ok(); if (m & 8) c_ok();   /* looked up here, before a recorder sees the bit */ ops_mask.store(m, std::memory_order_release); recipes_clear(); } }
inline bool active() { if (!init_done) init(); if (mode > 0) ops_refresh(); return mode > 0; }
const char *live(long long n) { init(); if (n && !prereq(why_off)) return why_off; mode = int(std::clamp(n, 0ll, 2ll)); rec_mode.store(mode, std::memory_order_release); return "applied (handles recorded from now)"; }

// ---- published by nvn-translate, read by the recorders ----
// carry: the State after the last handle executed (the queue's state the next handle starts from on the Switch)
std::mutex carry_mu; State carry; bool carry_ok = false;
void carry_publish() { if (rec_mode.load(std::memory_order_relaxed) <= 0) return; std::lock_guard<std::mutex> l(carry_mu); memcpy(&carry, &state, sizeof(State)); carry_ok = true; }
// programs: the shaders program_shaders() gave a program (only fully loaded ones)
struct ProgVal { Shader *sh[6]; uint32_t serial; };
std::shared_mutex prog_mu; std::unordered_map<const void*, ProgVal> progs;
void prog_publish(const prog_t *p, const std::array<Shader*,6> &loaded) {
    if (rec_mode.load(std::memory_order_relaxed) <= 0 || !p) return;
    { std::shared_lock<std::shared_mutex> l(prog_mu); auto f = progs.find(p); if (f != progs.end() && f->second.serial == uint32_t(p->serial)) return; }
    ProgVal v{}; for (unsigned i = 0; i < 6; i++) v.sh[i] = i < p->nstage ? loaded[i] : nullptr; v.serial = uint32_t(p->serial);
    for (unsigned i = 0; i < p->nstage && i < 6; i++) if (!v.sh[i]) return;
    std::unique_lock<std::shared_mutex> l(prog_mu); if (progs.size() > 65536) progs.clear(); progs[p] = v; }
// support blocks (static per viewport size)
std::shared_mutex sup_mu; std::map<std::pair<float,float>, Buffer> sups;
// recipes
constexpr size_t FIX0 = offsetof(State, attrib), FIX1 = offsetof(State, viewport), ST0 = offsetof(State, blend_color), ST1 = offsetof(State, copy_stride), TL0 = offsetof(State, patch_size), TL1 = offsetof(State, restart_eff);
struct RKey { const Shader *sh[5]; int32_t prim, itype; uint8_t rt[sizeof(p_set_rt)]; uint8_t fixed[FIX1 - FIX0], stencil[ST1 - ST0], tail[TL1 - TL0]; };
struct RKeyHash { size_t operator()(const RKey &k) const { const uint64_t *w = reinterpret_cast<const uint64_t*>(&k); uint64_t h = 1469598103934665603ull; const size_t n = sizeof k / 8; for (size_t i = 0; i < n; i++) h = (h ^ w[i]) * 1099511628211ull; return size_t(h ^ (h >> 29)); } };
struct RKeyEq { bool operator()(const RKey &a, const RKey &b) const { return !memcmp(&a, &b, sizeof a); } };
void key_of(RKey &k, const State &s, int prim, int itype, const Shader *gs = nullptr) { memset(&k, 0, sizeof k); for (unsigned i = 0; i < 5; i++) k.sh[i] = s.shader[i]; if (gs) k.sh[3] = gs;   /* gs: the GS draw() dropped (the recorder's State has it) */ k.prim = prim; k.itype = itype;
    memcpy(k.rt, &s.rt, sizeof(p_set_rt)); const uint8_t *b = reinterpret_cast<const uint8_t*>(&s); memcpy(k.fixed, b + FIX0, sizeof k.fixed); memcpy(k.stencil, b + ST0, sizeof k.stencil); memcpy(k.tail, b + TL0, sizeof k.tail); }
enum : uint8_t { Q_BEGIN, Q_RESET, Q_REPORT, C_SET };
struct QEv { uint8_t kind; uint32_t index, n; VkQueryPool pool; uint64_t addr; int32_t ck = 0, cm = 0; uint32_t *pred = nullptr; };   // Q_BEGIN: pool / index; Q_REPORT: addr, n = the run's draws since its last reset (verify); C_SET: the condition record (ck kind, cm mode, addr), its predicate word (null: kind 0), n = the draws under it
PFN_vkCmdBeginConditionalRenderingEXT p_cbegin = nullptr; PFN_vkCmdEndConditionalRenderingEXT p_cend = nullptr; bool c_looked = false;
inline bool c_ok() { if (!c_looked) { c_looked = true; if (&dm_vk_cond_render && dm_vk_cond_render) { p_cbegin = (PFN_vkCmdBeginConditionalRenderingEXT)vkGetDeviceProcAddr(cfg.device, "vkCmdBeginConditionalRenderingEXT"); p_cend = (PFN_vkCmdEndConditionalRenderingEXT)vkGetDeviceProcAddr(cfg.device, "vkCmdEndConditionalRenderingEXT"); }
        xbg_logf("NVN nrec S6d: VK_EXT_conditional_rendering %s (DM_GFX_NREC_OPS 8 %s)", p_cbegin && p_cend ? "available" : "not available", p_cbegin && p_cend ? "keeps render-enable conditions inside runs" : "is ignored"); } return p_cbegin && p_cend; }
uint64_t c_sets = 0, c_pred_skipped = 0, v_cbad = 0;
PFN_vkResetQueryPool p_qreset = nullptr; bool q_looked = false; constexpr uint32_t QN = 1024;
inline bool q_ok() { if (!q_looked) { q_looked = true; if (&dm_vk_host_qreset && dm_vk_host_qreset > 0) { p_qreset = (PFN_vkResetQueryPool)vkGetDeviceProcAddr(cfg.device, "vkResetQueryPoolEXT"); if (!p_qreset) p_qreset = (PFN_vkResetQueryPool)vkGetDeviceProcAddr(cfg.device, "vkResetQueryPool"); }
        xbg_logf("NVN nrec S6d: host query reset %s (DM_GFX_NREC_OPS 4 %s)", p_qreset ? "available" : "not available", p_qreset ? "may own occlusion queries in its secondaries" : "is ignored"); } return p_qreset != nullptr; }
uint64_t q_n[3] = {}, q_skipped_reports = 0, v_qdraws = 0, v_q0 = 0, v_qchecks = 0, v_qbad = 0;
enum SrcKind : uint8_t { S_UB, S_SB, S_SUPPORT, S_C1, S_DRV0, S_DRV2, S_NONE, S_BDA };
struct Src { uint8_t kind, ns; uint16_t slot; uint32_t bytes, off, dsize; VkDescriptorType type; const Buffer *c1;
    uint32_t word, bslot; VkDeviceAddress oob; };   // S_BDA: the pointer's bank << 16 | word in the stage's uniform buffers, the binding's scratch slot and its address
struct Recipe {
    VkPipeline pipe; VkPipelineLayout layout; VkRenderPass pass; uint32_t width, height; dynall::Vals vals; uint32_t nb; VkVertexInputBindingDescription b[16]; int zero;
    uint32_t restart_eff; bool pool, support, request; uint32_t lay_size; std::vector<Src> src; VkDeviceAddress heap_dev; VkDeviceSize heap_off; uint64_t pipes_gen; bool writes, bda, gsdrop;
    bool dyn; uint32_t smask; bool core;   // [ETERNAL nrec6] dyn: a DM_GFX_PIPE_SHADERS pipeline (vals apply; smask = DM_GFX_DYNALL_STATIC at the publish); else static: only viewport / scissor, + the core values when core (DM_GFX_DYN_STATE 0x1)
};
// the generation every recipe pipeline depends on: dynall's front map + the pipeline object cache (both only grow)
inline uint64_t pipe_gen() { return dynall::pipes_gen.load(std::memory_order_acquire) + nrec_sgen.load(std::memory_order_acquire); }
std::shared_mutex rec_mu; std::unordered_map<RKey, std::shared_ptr<const Recipe>, RKeyHash, RKeyEq> recipes; std::atomic<uint64_t> recipes_gen{1};
inline void recipes_clear() { std::unique_lock<std::shared_mutex> l(rec_mu); recipes.clear(); recipes_gen.fetch_add(1, std::memory_order_acq_rel); }
std::shared_ptr<const Recipe> recipe_find(const RKey &k) { std::shared_lock<std::shared_mutex> l(rec_mu); auto f = recipes.find(k); return f == recipes.end() ? nullptr : f->second; }

// draw() (nvn-translate), at its bind site: publish what it chose for this state. Only dynall + descriptor-buffer draws with nothing special about them.
void publish(int prim, const p_draw_idx *indexed, VkPipeline pipe, const Descriptors &d, const Pass &p, const std::vector<VkVertexInputBindingDescription> &bindings, int zero_binding, bool dyn, const Shader *gs_dropped = nullptr) {
    if (rec_mode.load(std::memory_order_relaxed) <= 0 || !pipe || !d.push || !d.entry || !d.entry->db || bindings.size() > 16) return;
    if (!state.shader[0] || state.shader[1] || state.shader[2] || state.shader[3]) return;   // v1: VS (+PS) only
    if (gs_dropped && !indexed) return;
    RKey k; key_of(k, state, prim, indexed ? indexed->itype : -1, gs_dropped); const uint64_t pg = pipe_gen();
    { std::shared_lock<std::shared_mutex> l(rec_mu); auto f = recipes.find(k); if (f != recipes.end() && f->second->pipe == pipe && f->second->pipes_gen == pg) return; }
    ++pub_n; const descbuf::Lay *L = descbuf::lay_of(d.entry); if (!L) return;
    auto r = std::make_shared<Recipe>(); r->pipe = pipe; r->layout = d.pipeline_layout; r->pass = p.pass; r->width = p.width; r->height = p.height; r->vals = dynall::cur;
    r->nb = uint32_t(bindings.size()); for (uint32_t i = 0; i < r->nb; i++) r->b[i] = bindings[i]; r->zero = zero_binding; r->restart_eff = state.restart_eff; r->pool = d.entry->pool;
    r->support = false; r->request = false; r->writes = false; r->bda = false; r->gsdrop = gs_dropped != nullptr; r->lay_size = L->size; r->pipes_gen = pg; r->dyn = dyn; r->smask = dyn ? dynall::smask : 0; r->core = dyn || (dyn_state_mode() & 1); r->heap_dev = r->pool ? descbuf::heap.dev : 0; r->heap_off = r->pool ? descbuf::region_off(0) : 0;
    if (r->pool && !r->heap_dev) return;
    size_t i = 0;
    for (unsigned st = 0; st < 5; st++) { const Shader *sh = state.shader[st]; if (!sh) continue; const unsigned ns = nvn_stage[st];
        if (sh->pool_index && (!sh->fb_inst || (bindless::request_mask() & 3))) r->request = true;
        if (!sh->storage_writes.empty()) r->writes = true;
        for (auto &b : sh->bindings) for (unsigned e = 0; e < b.count; e++, i++) {
            if (i >= L->sl.off.size()) return;
            Src s{}; s.ns = uint8_t(ns); s.slot = uint16_t(b.slot + e); s.bytes = b.bytes; s.off = L->sl.off[i]; s.type = VkDescriptorType(L->sl.type[i]); s.dsize = L->sl.bytes[i]; s.c1 = nullptr;
            const bool buf = s.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || s.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            switch (b.source) {
            case XBG_SOURCE_UNIFORM: s.kind = buf && s.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? S_UB : S_NONE; break;
            case XBG_SOURCE_STORAGE: s.kind = buf && s.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && !sh->storage_writes.count(b.binding) ? S_SB : S_NONE; break;
            case XBG_SOURCE_SUPPORT: s.kind = S_SUPPORT; r->support = true; break;
            case XBG_SOURCE_C1: s.kind = sh->c1_ready && sh->c1_buffer.buffer ? S_C1 : S_NONE; s.c1 = &sh->c1_buffer; break;
            case XBG_SOURCE_DRIVER0: s.kind = S_DRV0; break;
            case XBG_SOURCE_DRIVER2: s.kind = S_DRV2; break;
#ifdef DM_GAME_ETERNAL
            case XBG_SOURCE_STORAGE_UBO:   // DM_GFX_NREC_OPS 1: a read-only pointer block
                if (op_on(1) && buf && s.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && b.count == 1 && bda::on() && bda::widen() > 0 && !bda::limit_cap && sh->bda_has(b.binding)
                    && !sh->storage_writes.count(b.binding) && !bda::excluded_key(sh->key, b.binding)) {
                    s.kind = S_BDA; s.word = b.slot; s.bslot = bda::slot(*sh, b.binding); s.oob = bda::scratch_dev + uint64_t(s.bslot) * bda::SLOT_BYTES; r->bda = true; }
                else s.kind = S_NONE;
                break;
#endif
            default: s.kind = S_NONE; }
            if (s.kind != S_NONE && !buf) s.kind = S_NONE;
            r->src.push_back(s); } }
    if (i != L->sl.off.size()) return;
    if (r->support) { const Buffer &sb = support_block(); std::unique_lock<std::shared_mutex> l(sup_mu); sups[{state.viewport.width, state.viewport.height}] = sb; }
    { std::unique_lock<std::shared_mutex> l(rec_mu); if (recipes.size() > 32768) recipes.clear(); recipes[k] = std::move(r); } ++pub_new; }

// ---- record side (game threads) ----
constexpr unsigned NG = 8;   // generation = frame % NG; a block older than AGE frames is never executed, so a generation is reset NG - AGE frames after its last possible use
struct Ring { struct C { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t *map = nullptr; VkDeviceAddress dev = 0; }; std::vector<C> c; uint32_t cur = 0; VkDeviceSize used = 0; };
constexpr VkDeviceSize RING_CHUNK = 256 * 1024; constexpr uint64_t AGE = 4; std::atomic<uint64_t> ring_chunks{0};
bool ring_chunk(Ring::C &c, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = RING_CHUNK; bi.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(cfg.device, &bi, nullptr, &c.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements rq{}; vkGetBufferMemoryRequirements(cfg.device, c.buf, &rq); const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX; for (uint32_t i = 0; i < memories.memoryTypeCount; i++) if ((rq.memoryTypeBits >> i & 1) && (memories.memoryTypes[i].propertyFlags & want) == want) { type = i; break; }
    if (type == UINT32_MAX) { vkDestroyBuffer(cfg.device, c.buf, nullptr); c.buf = VK_NULL_HANDLE; return false; }
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO}; fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT; VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.pNext = &fl; ai.allocationSize = rq.size; ai.memoryTypeIndex = type;
    if (vkAllocateMemory(cfg.device, &ai, nullptr, &c.mem) != VK_SUCCESS) { vkDestroyBuffer(cfg.device, c.buf, nullptr); c.buf = VK_NULL_HANDLE; return false; }
    vkBindBufferMemory(cfg.device, c.buf, c.mem, 0); void *p = nullptr; vkMapMemory(cfg.device, c.mem, 0, VK_WHOLE_SIZE, 0, &p); c.map = static_cast<uint8_t*>(p);
    VkBufferDeviceAddressInfo a{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO}; a.buffer = c.buf; c.dev = descbuf::p_addr(cfg.device, &a); ring_chunks.fetch_add(1, std::memory_order_relaxed); return c.dev != 0; }
// bump allocation; out: chunk index + offset. A new chunk when the current one is full (chunks stay until the thread ends; reused by generation).
bool ring_alloc(Ring &r, VkDeviceSize n, VkDeviceSize align, VkBufferUsageFlags usage, uint32_t &ci, VkDeviceSize &off) {
    if (n > RING_CHUNK) return false;
    for (;;) { if (r.cur >= r.c.size()) { r.c.emplace_back(); if (!ring_chunk(r.c.back(), usage)) { r.c.pop_back(); return false; } }
        VkDeviceSize o = (r.used + align - 1) & ~(align - 1); if (o + n <= RING_CHUNK) { ci = r.cur; off = o; r.used = o + n; return true; } ++r.cur; r.used = 0; } }
struct PBlock { VkDeviceAddress a; VkBuffer buf; VkDeviceSize off; };
struct PKey { VkDeviceAddress base; uint32_t limit, slot; bool operator==(const PKey &o) const { return base == o.base && limit == o.limit && slot == o.slot; } };
struct PKeyHash { size_t operator()(const PKey &k) const { return size_t((k.base * 1099511628211ull) ^ (uint64_t(k.limit) << 20) ^ k.slot); } };
struct Gen { uint64_t frame = UINT64_MAX; Ring desc, data;
    std::unordered_map<PKey, PBlock, PKeyHash> pb;
    std::vector<VkQueryPool> qp; uint32_t q_used = 0; Ring pred; };   // pred: S6d predicate words (4 bytes each)   // S6d: this generation's occlusion queries (QN a pool)
// a query for the open run; reserve first (before the draw commits), take cannot fail then
bool q_reserve(Gen &g) { if (g.q_used / QN < g.qp.size()) return true; VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; q.queryType = VK_QUERY_TYPE_OCCLUSION; q.queryCount = QN; VkQueryPool p;
    if (vkCreateQueryPool(cfg.device, &q, nullptr, &p) != VK_SUCCESS) return false; p_qreset(cfg.device, p, 0, QN); g.qp.push_back(p); return true; }
inline void q_take(Gen &g, VkQueryPool &pool, uint32_t &index) { pool = g.qp[g.q_used / QN]; index = g.q_used % QN; ++g.q_used; }   // pb: this generation's pointer blocks by contents (S_BDA)
// pool / cbs: the thread's secondary command buffers (one pool, RESET_COMMAND_BUFFER: vkBeginCommandBuffer resets a reused one). They are not tied to a
// generation any more: a buffer comes back when its run is discarded or its block dies (Native::~Native), see xbg_nrec_stock.h.
struct TL { unsigned id = 0; Gen g[NG]; State rs; VkCommandPool pool = VK_NULL_HANDLE; nrst::Stock<VkCommandBuffer> cbs; };
std::mutex tls_mu; std::vector<TL*> tls;   // every recording thread's TL (never freed), for the report
std::atomic<unsigned> tl_ids{0};
TL &tl() { thread_local TL *t = nullptr; if (!t) { t = new TL; t->id = tl_ids.fetch_add(1) & 7; { std::lock_guard<std::mutex> l(tls_mu); tls.push_back(t); } if (dm_nrec_thread_place) dm_nrec_thread_place(); } return *t; }   // S7.2: DM_PIN_REC (vulkan_present.cpp)
Gen &gen_for(TL &t, uint64_t frame) { Gen &g = t.g[frame % NG];
    if (g.frame != frame) {   // reused after NG frames: the GPU finished it long ago (a block older than 6 frames is never executed)
        g.desc.cur = 0; g.desc.used = 0; g.data.cur = 0; g.data.used = 0; g.pred.cur = 0; g.pred.used = 0; g.pb.clear();
        if (p_qreset) for (size_t i = 0; i * QN < g.q_used && i < g.qp.size(); i++) p_qreset(cfg.device, g.qp[i], 0, QN);   // every slot that ran them retired frames ago (their results were read at its retire)
        g.q_used = 0; g.frame = frame; }
    return g; }
VkCommandBuffer cb_take(TL &t) {
    if (!t.pool) { VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = cfg.queue_family;
        if (vkCreateCommandPool(cfg.device, &pi, nullptr, &t.pool) != VK_SUCCESS) { t.pool = VK_NULL_HANDLE; return VK_NULL_HANDLE; } }
    VkCommandBuffer cb = VK_NULL_HANDLE;
    auto alloc = [&](uint32_t n, VkCommandBuffer *out) -> uint32_t { VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = t.pool; ai.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY; ai.commandBufferCount = n;
        return vkAllocateCommandBuffers(cfg.device, &ai, out) == VK_SUCCESS ? n : 0; };
    return t.cbs.take(cb_budget, alloc, cb) ? cb : VK_NULL_HANDLE; }

// what the verify mode compares at the old path's bind site
struct VRec { VkPipeline pipe; bool dyn; dynall::Vals vals; VkViewport vp; VkRect2D sc; uint32_t vbmask; VkBuffer vb[16]; VkDeviceSize vbo[16]; VkBuffer ib; VkDeviceSize ibo; VkIndexType it;
    uint32_t count, inst, first, first_inst; int32_t base_vertex; int32_t ck = -1, cm = 0; uint64_t caddr = 0;   /* ck: the condition record of the run this draw is under (-1: the one in effect before the run) */ std::vector<VkDescriptorBufferInfo> pay; std::vector<uint8_t> pay_kind; std::vector<PKey> pb; };   // pb: per element, the pointer block's contents (S_BDA)
struct PtrWords { uint64_t wa; uint32_t lo, hi; };   // the two words of a pointer the recorder read at guest address wa
struct PtrRef { uint64_t a; VkDeviceAddress base; uint32_t limit; };   // a pointer of the run: guest address, the block's base and limit (words)
struct Slice { uint32_t off, len, at; };
struct Run {
    uint32_t first_op = 0, last_op = 0, draws = 0; VkCommandBuffer cb = VK_NULL_HANDLE;
    std::vector<Slice> chk; std::vector<uint8_t> blob; const Shader *sh[6] = {}; bool count_samples = false, pool = false, depth_used = false, depth_written = false, color = false;
    uint32_t gs_draws = 0, gs_cull[4] = {}; uint64_t gs_idx = 0;   // DM_GFX_NREC_OPS 2: its depth-only draws without their culling GS (NVN PERF prepass)
    uint32_t restart_eff = 0; uint64_t pipes_gen = 0, recipes_gen = 0; std::vector<std::pair<uint64_t,uint64_t>> views; std::vector<VRec> vr; int state = 0;   // state at submit: 0 not seen, 1 committed, 2 old path, 3 left out by the render-enable condition, 4 verify (old path, compared)
    const Shader *crumb[8][3] = {}; uint32_t ncrumb = 0;   // distinct (vs, gs, ps) of its draws for DM_GFX_CRUMBS (the first 8)
    std::vector<std::pair<uint64_t,uint64_t>> reads;   // reads: guest ranges the run's draws read (uniform / storage / vertex / index / a pointer's footprint), for the uniform-update split
    std::vector<PtrWords> pw; std::vector<PtrRef> ptr; uint32_t nbda = 0;
    bool req = false;   // DM_GFX_NREC_OPS 16: a draw of it needs the CPU residency request (bindless::sync at its record when the run executes)
    bool own_q = false; std::vector<QEv> ev;
    bool own_c = false; uint32_t *lead = nullptr; uint32_t lead_n = 0, nset = 0; };   // S6d: condition records stay in the run; lead: the predicate word of its draws before the first one (lead_n of them); nset: its condition records   // S6d: the run owns its occlusion queries; its query begins / resets / reports in record order   // S_BDA: the distinct pointer words / pointers its draws used, checked at the submit; nbda: pointer-block elements
struct Native { std::vector<Run> runs; std::vector<int32_t> at; std::vector<uint32_t> draw_ix;   /* draw_ix: the draw's index in its run (UINT32_MAX: a record of the run that is not a draw) */ uint64_t frame = 0; unsigned tid = 0; std::shared_ptr<const zc::Snap> snap; std::vector<std::shared_ptr<const Recipe>> keep; TL *owner = nullptr;
    // the block dies (never executed: after its handle's replay or at the table's expiry; executed: at the retire of the slot that ran it): its command buffers go back to their thread
    ~Native() { if (!owner) return; std::vector<VkCommandBuffer> v; for (auto &r : runs) if (r.cb) v.push_back(r.cb); owner->cbs.give_back(v.data(), v.size()); } };
// one recorder per thread, alive between rec_begin and rec_end of one handle
struct Rec {
    TL *t = nullptr; Gen *g = nullptr; rxc::Block *b = nullptr; Native *nat = nullptr; const rxc::Shadow *sh = nullptr; bool prog_ok = true, cond = false, verify = false; int open = -1;
    uint64_t t0 = 0, recipes_gen = 0; const zc::Snap *snap = nullptr;
    // the open run's encoder state
    VkPipeline cur_pipe = VK_NULL_HANDLE; dynall::Cache dc; bool dc_all = true, cur_pipe_dyn = false; VkViewport vp{}; VkRect2D sc{}; bool have_vp = false; uint32_t desc_chunk = UINT32_MAX; bool desc_heap = false;   /* [ETERNAL descfix] buffer index 1 of the run's secondary is the heap */ VkPipelineLayout cur_layout = VK_NULL_HANDLE;
    VkBuffer vb[16] = {}; VkDeviceSize vbo[16] = {}; uint32_t vbn = 0; VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize ibo = 0; VkIndexType it = VK_INDEX_TYPE_UINT16; const Recipe *cur_r = nullptr; VkRenderPass cur_pass = VK_NULL_HANDLE;
    uint8_t rt[sizeof(p_set_rt)] = {};
    struct Drv { bool ok = false; VkDeviceAddress a = 0; VkBuffer buf = VK_NULL_HANDLE; VkDeviceSize off = 0; std::vector<uint8_t> src; } drv[6][2];   // the last driver block per (stage, bank) of this handle
    uint32_t def[D_N] = {}, draws = 0, native = 0, runs = 0;
    int ops = 0; uint32_t run_max = 512, run_min = 2;   // the switches as they were when this handle's record began: a live change never lands inside a handle
    bool c_open = false; int c_ev = -1;   // S6d: a conditional-rendering scope is open in the open run's secondary; the event of the condition record in effect (-1: none yet, the lead scope)
    bool q_open = false; VkQueryPool q_pool = VK_NULL_HANDLE; uint32_t q_index = 0, q_draws = 0;   // S6d: the query open in the open run's secondary; the run's draws since its last reset
    std::vector<std::pair<uint64_t,uint64_t>> upd;   // uniform updates recorded since the open run began: a pointer read from such bytes needs a new run (the submit check sees guest memory at the run's first record)
};
// a guest range inside one live memory pool (any thread: mtl_addr_range takes the pool mutex; the last pools are kept per thread until the pool set changes)
inline bool guest_ok_rec(uint64_t a, uint64_t n) { struct C { uint64_t lo, hi; unsigned long long gen; }; thread_local C pc[4] = {}; thread_local unsigned next = 0; const unsigned long long g = mtl_pool_gen();
    if (!a || a + n < a) return false; for (const C &c : pc) if (c.hi && c.gen == g && a >= c.lo && a + n <= c.hi) return true;
    uint64_t lo = 0, hi = 0; if (!mtl_addr_range(a, n, &lo, &hi)) return false; pc[next++ & 3] = C{ lo, hi, g }; return true; }
VkBuffer zero_vb = VK_NULL_HANDLE;   // 64 KiB of zeros (vertex attributes without a buffer), made at the first submit with nrec on
void make_zero_vb() { if (zero_vb) return; Ring::C c; if (!ring_chunk(c, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) return; memset(c.map, 0, RING_CHUNK); zero_vb = c.buf; }
Rec *rec_begin(rxc::Block *b, const rxc::Shadow *sh) {
    if (rec_mode.load(std::memory_order_acquire) <= 0 || b->verify || !zero_vb) return nullptr;
    thread_local Rec r; r = Rec{}; r.t = &tl(); r.b = b; r.sh = sh; r.t0 = timing_clock(); r.verify = rec_mode.load(std::memory_order_relaxed) == 2;
    { std::lock_guard<std::mutex> l(carry_mu); if (!carry_ok) return nullptr; memcpy(&r.t->rs, &carry, sizeof(State)); }
    r.nat = new Native; r.nat->frame = stats.presents.load(std::memory_order_relaxed); r.nat->tid = r.t->id; r.nat->owner = r.t; r.ops = ops_mask.load(std::memory_order_acquire); r.run_max = run_max.load(std::memory_order_relaxed); r.run_min = run_min.load(std::memory_order_relaxed); r.nat->snap = zc::take_snap(); r.snap = r.nat->snap.get();
    if (!r.snap) { delete r.nat; return nullptr; }
    r.g = &gen_for(*r.t, r.nat->frame); r.recipes_gen = recipes_gen.load(std::memory_order_acquire); return &r; }
inline void st_write(Rec *r, uint32_t dst, uint32_t len, const uint8_t *src) { if (dst + uint64_t(len) <= sizeof(State)) memcpy(reinterpret_cast<uint8_t*>(&r->t->rs) + dst, src, len); }
void close_run(Rec &r) {
    if (r.open < 0) return; Run &run = r.nat->runs[size_t(r.open)]; if (r.c_open) { p_cend(run.cb); r.c_open = false; }
    if (r.q_open) { vkCmdEndQuery(run.cb, r.q_pool, r.q_index); r.q_open = false; }
    vkEndCommandBuffer(run.cb);
    if (nrst::run_discard(run.draws, r.run_min)) {   // DM_GFX_NREC_RUN_MIN: not worth a secondary; its records stay the old path's, the buffer is reused by the next run (reset at its begin)
        for (uint32_t i = run.first_op; i <= run.last_op && i < r.nat->at.size(); i++) if (r.nat->at[i] == r.open) { r.nat->at[i] = -1; r.nat->draw_ix[i] = UINT32_MAX; }
        r.def[D_SHORT] += run.draws; r.native -= run.draws; --r.runs; r.t->cbs.give(run.cb); r.nat->runs.pop_back(); }   // the open run is always the last one
    r.open = -1; r.cur_r = nullptr; }
inline bool overlaps(const std::vector<std::pair<uint64_t,uint64_t>> &v, uint64_t a, uint64_t n) { for (auto &x : v) if (a < x.first + x.second && x.first < a + n) return true; return false; }
// the State slices a draw reads, minus what the handle wrote itself (Shadow known): compared at the submit
void add_slices(Rec &r, Run &run, const Recipe &rc) {
    const State &s = r.t->rs; auto add = [&](size_t off, size_t len) { if (!len || (r.sh && r.sh->known(uint32_t(off), uint32_t(len)))) return;
        run.chk.push_back(Slice{ uint32_t(off), uint32_t(len), uint32_t(run.blob.size()) }); const uint8_t *p = reinterpret_cast<const uint8_t*>(&s) + off; run.blob.insert(run.blob.end(), p, p + len); };
    add(offsetof(State, rt), sizeof(p_set_rt)); add(FIX0, FIX1 - FIX0); add(offsetof(State, viewport), sizeof(VkViewport) + sizeof(VkRect2D)); add(ST0, offsetof(State, stencil_ref) + sizeof(s.stencil_ref) - ST0);
    add(TL0, TL1 - TL0); add(offsetof(State, vb), sizeof(s.vb));
    bool drv2[6] = {}; for (auto &x : rc.src) if (x.kind == S_DRV2) drv2[x.ns] = true;
    for (unsigned st = 0; st < 5; st++) if (s.shader[st] && !(st == 3 && rc.gsdrop)) { const unsigned ns = nvn_stage[st]; add(offsetof(State, ub) + ns * sizeof(s.ub[0]), sizeof(s.ub[0])); add(offsetof(State, sb) + ns * sizeof(s.sb[0]), sizeof(s.sb[0]));
        if (drv2[ns]) { add(offsetof(State, tex) + ns * sizeof(s.tex[0]), sizeof(s.tex[0])); add(offsetof(State, samp) + ns * sizeof(s.samp[0]), sizeof(s.samp[0])); add(offsetof(State, img) + ns * sizeof(s.img[0]), sizeof(s.img[0])); } } }
// fill_driver on the recorder's State (xbg_game.cpp fill_driver: the same layout)
void fill_driver_of(const State &s, uint8_t *data, unsigned ns, unsigned bank) {
    if (bank == 0) { unsigned base = ns == 0 ? 0x110 : ns == 5 ? 0x310 : ns == 1 ? 0x510 : 0; for (unsigned r = 0; r < 16; r++) { memcpy(data + base + 16 * r, &s.sb[ns][r].address, 8); uint32_t n = uint32_t(s.sb[ns][r].size); memcpy(data + base + 16 * r + 8, &n, 4); } }
    else { for (unsigned r = 0; r < 128; r++) { memcpy(data + 0x168 + 8 * r, &s.tex[ns][r], 8); memcpy(data + 0x568 + 8 * r, &s.samp[ns][r], 8); } for (unsigned r = 0; r < 9; r++) memcpy(data + 0x120 + 8 * r, &s.img[ns][r], 8); } }
inline float bias_constant_of(const State &s) { const float sc = s.rt.depth && s.rt.depth->d.format == 0x32 && depth16_as_d24 ? 256.0f : 1.0f;
    const bool eq = (holes_fix() & 0x10) && equal_relax() != 2 && s.ds.dt && VkCompareOp(s.ds.df - 1) == VK_COMPARE_OP_EQUAL; return s.bias[1] * sc + (eq ? float(equal_bias_units()) * sc : 0.0f); }
// dynall::apply on a secondary with the recorder's values (all = the first draw of the secondary)
void dyn_apply(VkCommandBuffer cmd, dynall::Cache &c, bool all, const dynall::Vals &v, const State &s, bool dyn, uint32_t sm, bool core) {
    using namespace dynall; Vals &o = c.v;
    if (!dyn) goto core_part;   // [ETERNAL nrec6] a static pipeline: no group is dynamic
    { const bool gR = !(sm & 1), gT = !(sm & 2), gD = !(sm & 4), gS = !(sm & 8), gB = !(sm & 16), gL = !(sm & 32), gV = !(sm & 64);   // DM_GFX_DYNALL_STATIC: baked groups are never set
    if (gR && (all || o.cull != v.cull)) p_cull(cmd, v.cull); if (gR && (all || o.front != v.front)) p_front(cmd, VkFrontFace(v.front)); if (gR && (all || o.poly != v.poly)) p_poly(cmd, VkPolygonMode(v.poly));
    if (gR && (all || o.bias_en != v.bias_en)) p_bias_en(cmd, v.bias_en); if (gR && (all || o.clamp != v.clamp)) p_clamp(cmd, v.clamp); if (gR && (all || o.discard != v.discard)) p_discard(cmd, v.discard); if (gR && (all || o.a2c != v.a2c)) p_a2c(cmd, v.a2c);
    if (gT && (all || o.topo != v.topo)) p_topo(cmd, VkPrimitiveTopology(v.topo)); if (gT && (all || o.restart != v.restart)) p_restart(cmd, v.restart);
    if (gD && (all || o.dt != v.dt)) p_dt(cmd, v.dt); if (gD && (all || o.dw != v.dw)) p_dw(cmd, v.dw); if (gD && (all || o.dcmp != v.dcmp)) p_dcmp(cmd, VkCompareOp(v.dcmp)); if (gD && (all || o.dbt != v.dbt)) p_dbt(cmd, v.dbt); if (gD && (all || o.st != v.st)) p_st(cmd, v.st);
    if (gS && (all || memcmp(o.sf, v.sf, sizeof v.sf))) p_sop(cmd, VK_STENCIL_FACE_FRONT_BIT, VkStencilOp(v.sf[0]), VkStencilOp(v.sf[1]), VkStencilOp(v.sf[2]), VkCompareOp(v.sf[3]));
    if (gS && (all || memcmp(o.sb, v.sb, sizeof v.sb))) p_sop(cmd, VK_STENCIL_FACE_BACK_BIT, VkStencilOp(v.sb[0]), VkStencilOp(v.sb[1]), VkStencilOp(v.sb[2]), VkCompareOp(v.sb[3]));
    if (gB && (all || memcmp(o.bounds, v.bounds, sizeof v.bounds))) p_bounds(cmd, v.bounds[0], v.bounds[1]);
    if (gL && v.natt) { if (all || o.natt != v.natt || memcmp(o.ben, v.ben, v.natt * sizeof v.ben[0])) p_ben(cmd, 0, v.natt, v.ben); if (all || o.natt != v.natt || memcmp(o.eq, v.eq, v.natt * sizeof v.eq[0])) p_beq(cmd, 0, v.natt, v.eq);
        if (all || o.natt != v.natt || memcmp(o.wm, v.wm, v.natt * sizeof v.wm[0])) p_wm(cmd, 0, v.natt, v.wm); }
    if (gV && (all || o.nvb != v.nvb || o.nva != v.nva || memcmp(o.vb, v.vb, v.nvb * sizeof v.vb[0]) || memcmp(o.va, v.va, v.nva * sizeof v.va[0]))) p_vi(cmd, v.nvb, v.vb, v.nva, v.va);
    o = v; }
    core_part:
    if (!core) return;
    if (all || memcmp(c.blend, s.blend_color, 16)) { memcpy(c.blend, s.blend_color, 16); dynst::pblend(cmd, s.blend_color); }
    const uint32_t *src[3] = { s.stencil_compare, s.stencil_write, s.stencil_ref }; uint32_t *dst[3] = { c.cmp, c.wr, c.ref };
    for (unsigned w = 0; w < 3; w++) { const bool f = all || dst[w][0] != src[w][0], b = all || dst[w][1] != src[w][1]; if (!f && !b) continue;
        auto set = [&](VkStencilFaceFlags face, uint32_t val) { if (w == 0) dynst::pcmp(cmd, face, val); else if (w == 1) dynst::pwr(cmd, face, val); else dynst::pref(cmd, face, val); };
        if (f) set(VK_STENCIL_FACE_FRONT_BIT, src[w][0]); if (b) set(VK_STENCIL_FACE_BACK_BIT, src[w][1]); dst[w][0] = src[w][0]; dst[w][1] = src[w][1]; }
    const float bias[3] = { bias_constant_of(s), s.bias[2], s.bias[0] }; if (all || memcmp(c.bias, bias, 12)) { memcpy(c.bias, bias, 12); dynst::pbias(cmd, bias[0], bias[1], bias[2]); }
    if (all) dynst::plw(cmd, 1.0f); }
// S6d: a new conditional-rendering scope in the open run's secondary over a fresh predicate word (null: no ring memory, no scope opened)
uint32_t *pred_scope(Rec &r, VkCommandBuffer cb) { uint32_t ci; VkDeviceSize o; if (!ring_alloc(r.g->pred, 4, 4, VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT, ci, o)) return nullptr;
    uint32_t *w = reinterpret_cast<uint32_t*>(r.g->pred.c[ci].map + o); *w = 1; VkConditionalRenderingBeginInfoEXT bi{VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT}; bi.buffer = r.g->pred.c[ci].buf; bi.offset = o;
    p_cbegin(cb, &bi); r.c_open = true; return w; }
// one draw: true = encoded natively into the open (or a new) run
bool draw(Rec &r, uint32_t op_index, int prim, int first, int count, const p_draw_idx *ix) {
    State &s = r.t->rs; auto no = [&](Def d) { ++r.def[d]; return false; };
    if (!r.prog_ok) return no(D_PROG); if (count <= 0 || (ix && ix->instances <= 0)) return no(D_EMPTY); if (prim == 7) return no(D_QUAD);
    if (!s.shader[0] || s.shader[1] || s.shader[2] || (s.shader[3] && !(ix && (r.ops & 2)))) return no(D_GS);
    if (g_ui_rect_fn && count == 4 && s.shader[0]->inputs.size() == 2 && s.stream[0].stride == 20) return no(D_UI);
    if (ix && (ix->itype < 1 || ix->itype > 2 || !ix->ibuf || ix->base_instance < 0)) return no(D_U8);
    RKey k; key_of(k, s, prim, ix ? ix->itype : -1); auto rp = recipe_find(k); if (!rp || rp->pipes_gen != pipe_gen()) return no(s.shader[3] ? D_GS : D_RECIPE);   // with a GS: no recipe = draw() does not drop it (or has not yet)
    const Recipe &rc = *rp; if ((s.shader[3] != nullptr) != rc.gsdrop) return no(D_GS);
    if (rc.bda && !(r.ops & 1)) return no(D_SRC);   // a recipe published under another mask (they are dropped at a change; this handle keeps its own mask) if (rc.request && !(r.ops & 16)) return no(D_REQUEST); if (rc.writes) return no(D_WRITE);
    if (s.color.alpha_func != 8 && rc.support) return no(D_SUPPORT);
    VkViewport vp{}; if (xbg_nvn_viewport(&vp, s.viewport.x, s.viewport.y, s.viewport.width, s.viewport.height, s.viewport.minDepth, s.viewport.maxDepth) != 0) return no(D_VIEWPORT);
    if (taafix::lower_left()) { vp.y += vp.height; vp.height = -vp.height; }
    VkRect2D sc{}; if (xbg_clear_rectangle(rc.width, rc.height, s.scissor.offset.x, s.scissor.offset.y, s.scissor.extent.width, s.scissor.extent.height, &sc) != 0) return no(D_VIEWPORT);
    // buffers
    std::vector<std::pair<uint64_t,uint64_t>> reads; VkBuffer vb[16] = {}; VkDeviceSize vbo[16] = {}; uint32_t vbn = 0;
    for (uint32_t i = 0; i < rc.nb; i++) { const uint32_t bi = rc.b[i].binding; if (bi >= 16) return no(D_VB); vbn = std::max(vbn, bi + 1);
        if (int(bi) == rc.zero) { vb[bi] = zero_vb; vbo[bi] = 0; continue; }
        const NVNbufferRange &v = s.vb[bi]; Buffer out; if (!(v.address && v.size) || !zc::view_fast(r.snap, v.address, v.size, nrecdiag::vb_align(), out)) return no(D_VB);
        vb[bi] = out.buffer; vbo[bi] = out.offset; reads.push_back({ v.address, v.size }); }
    for (uint32_t i = 0; i < vbn; i++) if (!vb[i]) { vb[i] = zero_vb; vbo[i] = 0; }   // a gap the pipeline does not read
    Buffer ibuf{}; VkIndexType it = VK_INDEX_TYPE_UINT16;
    if (ix) { const uint64_t bytes = uint64_t(count) << ix->itype; it = ix->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32; if (!zc::view_fast(r.snap, ix->ibuf, bytes, nrecdiag::ib_align(ix->itype), ibuf)) return no(D_IB); reads.push_back({ ix->ibuf, bytes }); }
    // set 0 payload (before anything is written: a refusal must leave the run as it was)
    struct E { VkDescriptorType t; VkDeviceAddress a; VkDeviceSize n; uint32_t off, dsize; VkBuffer vb; VkDeviceSize vo; uint8_t kind; uint8_t ns; PKey pk; PtrWords w; uint64_t ga; };
    bool cut = false;   // a pointer word lies in bytes a uniform update inside the open run writes: this draw begins a new run
    thread_local std::vector<E> pay; pay.clear(); const VkDeviceSize ua = properties.limits.minUniformBufferOffsetAlignment, sa = properties.limits.minStorageBufferOffsetAlignment;
    for (const Src &x : rc.src) { E e{}; e.t = x.type; e.off = x.off; e.dsize = x.dsize; e.kind = x.kind; e.ns = x.ns; Buffer out; zc::Backing *bk = nullptr;
        switch (x.kind) {
        case S_UB: { const NVNbufferRange &u = s.ub[x.ns][x.slot]; if (!(u.address && u.size)) return no(D_UB); const uint64_t copy = std::min<uint64_t>(u.size, x.bytes ? x.bytes : 65536);
            if (!zc::view_fast(r.snap, u.address, copy, ua, out, &bk)) return no(D_UB); e.a = descbuf::addr(out.buffer) + out.offset; if (!e.a) return no(D_UB); e.n = uniform_range(size_t(copy)); e.vb = out.buffer; e.vo = out.offset; reads.push_back({ u.address, copy }); break; }
        case S_SB: { const NVNbufferRange &u = s.sb[x.ns][x.slot]; if (!(u.address && u.size)) return no(D_SB);
            if (!zc::view_fast(r.snap, u.address, u.size, sa, out, &bk)) return no(D_SB); e.a = descbuf::addr(out.buffer) + out.offset; if (!e.a) return no(D_SB); e.n = u.size; e.vb = out.buffer; e.vo = out.offset; reads.push_back({ u.address, u.size }); break; }
        case S_SUPPORT: { std::shared_lock<std::shared_mutex> l(sup_mu); auto f = sups.find({ s.viewport.width, s.viewport.height }); if (f == sups.end()) return no(D_SUPPORT);
            e.vb = f->second.buffer; e.vo = f->second.offset; e.n = 1392; break; }
        case S_C1: e.vb = x.c1->buffer; e.vo = x.c1->offset; e.n = x.c1->size; break;
        case S_DRV0: case S_DRV2: e.n = 0x1000; break;   // filled below (ring)
#ifdef DM_GAME_ETERNAL
        case S_BDA: {   // the pointer the old path reads with bindless::ubo_storage, the block bda::decide + bda::block build (direct, read-only)
            const unsigned bank = x.word >> 16, word = x.word & 0xffffu; if (bank < 3 || bank - 3 >= 16) return no(D_PTR);
            const NVNbufferRange &u = s.ub[x.ns][bank - 3]; if (!u.address || uint64_t(word) * 4 + 8 > u.size) return no(D_PTR);
            const uint64_t wa = u.address + uint64_t(word) * 4; if (!guest_ok_rec(wa, 8)) return no(D_PTR);
            if (r.open >= 0 && overlaps(r.upd, wa, 8)) cut = true;
            uint32_t w2[2]; memcpy(w2, reinterpret_cast<const void*>(uintptr_t(wa)), 8); const uint64_t ga = w2[0] | uint64_t(w2[1]) << 32; if (!ga) return no(D_PTR); if (ga & 3) return no(D_BDA);
            const zc::FastEnt *f = zc::ent_fast(r.snap, ga); if (!f || f->unbound || !f->dev || f->end - ga < 4) return no(D_BDA);
            const uint64_t tail = f->end - ga; e.pk = PKey{ f->dev + (ga - f->lo), uint32_t(std::min<uint64_t>(tail / 4, 0xffffffffu)), x.bslot }; e.w = PtrWords{ wa, w2[0], w2[1] }; e.ga = ga; e.n = sizeof(XbgBdaPointerBlock);
            auto pf = r.g->pb.find(e.pk);
            if (pf == r.g->pb.end()) { uint32_t ci; VkDeviceSize o; if (!ring_alloc(r.g->data, sizeof(XbgBdaPointerBlock), std::max<VkDeviceSize>(std::max(ua, sa), 16), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, ci, o)) return no(D_RING);
                XbgBdaPointerBlock pb{}; pb.base = e.pk.base; pb.oob = x.oob; pb.limit_words = e.pk.limit; pb.slot = x.bslot; memcpy(r.g->data.c[ci].map + o, &pb, sizeof pb);
                pf = r.g->pb.emplace(e.pk, PBlock{ r.g->data.c[ci].dev + o, r.g->data.c[ci].buf, o }).first; }
            e.a = pf->second.a; e.vb = pf->second.buf; e.vo = pf->second.off; reads.push_back({ ga, std::min<uint64_t>(tail, bda::footprint) }); break; }
#endif
        default: return no(D_SRC); }
        pay.push_back(e); }
    const bool want_q = (r.ops & 4) && q_ok();   // S6d: a run begun now owns its queries
    if (s.count_samples && (want_q || (r.open >= 0 && r.nat->runs[size_t(r.open)].own_q)) && !q_reserve(*r.g)) return no(D_RING);   // whichever run takes the draw
    // ---- commit: from here the draw is native ----
    Gen &g = *r.g; const bool rt_same = r.open >= 0 && r.cur_pass == rc.pass && !memcmp(r.rt, &s.rt, sizeof(p_set_rt));
    if (r.open >= 0 && (!rt_same || cut || r.nat->runs[size_t(r.open)].draws >= r.run_max)) close_run(r);
    if (r.open < 0) {
        VkCommandBuffer cb = cb_take(*r.t); if (!cb) return no(D_CBCAP);
        VkCommandBufferInheritanceInfo inh{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO}; inh.renderPass = rc.pass; inh.subpass = 0; inh.occlusionQueryEnable = want_q ? VK_FALSE : VK_TRUE; inh.queryFlags = want_q ? 0 : VK_QUERY_CONTROL_PRECISE_BIT;   // want_q: no query is open in the primary when it executes
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT; bi.pInheritanceInfo = &inh;
        if (vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) { r.t->cbs.give(cb); return no(D_RING); }
        Run run; run.cb = cb; run.own_q = want_q; r.q_open = false; r.q_draws = 0; r.c_open = false; r.c_ev = -1;
        if ((r.ops & 8) && c_ok()) { run.lead = pred_scope(r, cb); run.own_c = run.lead != nullptr; }   // the draws before the run's first condition record: under the condition in effect at the submit
        run.first_op = op_index; run.recipes_gen = r.recipes_gen; run.pipes_gen = rc.pipes_gen; for (unsigned i = 0; i < 6; i++) run.sh[i] = s.shader[i]; run.count_samples = s.count_samples;
        add_slices(r, run, rc); r.nat->runs.push_back(std::move(run)); r.open = int(r.nat->runs.size() - 1); ++r.runs;
        r.cur_pipe = VK_NULL_HANDLE; r.dc_all = true; r.cur_pipe_dyn = false; r.have_vp = false; r.desc_chunk = UINT32_MAX; r.desc_heap = false; r.cur_layout = VK_NULL_HANDLE; r.vbn = 0; memset(r.vb, 0, sizeof r.vb); r.ib = VK_NULL_HANDLE; r.cur_pass = rc.pass; memcpy(r.rt, &s.rt, sizeof(p_set_rt)); r.upd.clear(); }
    Run &run = r.nat->runs[size_t(r.open)]; const VkCommandBuffer cb = run.cb;
    // set 0 block
    uint32_t dci = 0; VkDeviceSize doff = 0;
    if (!ring_alloc(g.desc, std::max<VkDeviceSize>(rc.lay_size, 1), std::max<VkDeviceSize>(descbuf::props.descriptorBufferOffsetAlignment, 1), VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT, dci, doff)) {
        ++r.def[D_RING]; return false; }   // nothing recorded into the run for this draw yet: it is still a plain DEFER (the run stays as it was)
    uint8_t *blk = g.desc.c[dci].map + doff; memset(blk, 0, size_t(rc.lay_size));
    for (E &e : pay) {
        if (e.kind == S_DRV0 || e.kind == S_DRV2) { const unsigned bank = e.kind == S_DRV2 ? 1 : 0; Rec::Drv &dv = r.drv[e.ns][bank];
            thread_local std::vector<uint8_t> key; key.clear(); auto put = [&](const void *p, size_t n) { const uint8_t *b = static_cast<const uint8_t*>(p); key.insert(key.end(), b, b + n); };
            if (bank == 0) put(s.sb[e.ns], sizeof s.sb[0]); else { put(s.tex[e.ns], sizeof s.tex[0]); put(s.samp[e.ns], sizeof s.samp[0]); put(s.img[e.ns], sizeof s.img[0]); }
            if (!dv.ok || dv.src != key) { uint32_t ci; VkDeviceSize o; if (!ring_alloc(g.data, 0x1000, std::max<VkDeviceSize>(ua, 16), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, ci, o)) { e.a = 0; dv.ok = false; continue; }
                uint8_t *dst = g.data.c[ci].map + o; memset(dst, 0, 0x1000); fill_driver_of(s, dst, e.ns, bank ? 2 : 0); dv.ok = true; dv.a = g.data.c[ci].dev + o; dv.buf = g.data.c[ci].buf; dv.off = o; dv.src = key; }
            e.a = dv.a; e.vb = dv.buf; e.vo = dv.off; }
        else if (!e.a && e.vb) e.a = descbuf::addr(e.vb) + e.vo;
        VkDescriptorGetInfoEXT gi{VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT}; gi.type = e.t; VkDescriptorAddressInfoEXT ad{VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT}; ad.address = e.a; ad.range = e.n;
        if (e.t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) gi.data.pUniformBuffer = e.a ? &ad : nullptr; else gi.data.pStorageBuffer = e.a ? &ad : nullptr;
        if (e.off + e.dsize <= rc.lay_size) descbuf::p_get(cfg.device, &gi, e.dsize, blk + e.off); }
    // encode
    if (run.own_c) { if (r.c_ev >= 0) ++run.ev[size_t(r.c_ev)].n; else ++run.lead_n; }
    if (run.own_q) { ++r.q_draws; if (s.count_samples && !r.q_open) { q_take(g, r.q_pool, r.q_index); vkCmdBeginQuery(cb, r.q_pool, r.q_index, VK_QUERY_CONTROL_PRECISE_BIT); r.q_open = true; run.ev.push_back(QEv{ Q_BEGIN, r.q_index, 0, r.q_pool, 0 }); } }
    if (r.cur_pipe != rc.pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rc.pipe); r.cur_pipe = rc.pipe; }
    dyn_apply(cb, r.dc, r.dc_all || r.cur_pipe_dyn != rc.dyn, rc.vals, s, rc.dyn, rc.smask, rc.core); r.dc_all = false; r.cur_pipe_dyn = rc.dyn;
    if (!r.have_vp || memcmp(&r.vp, &vp, sizeof vp)) { vkCmdSetViewport(cb, 0, 1, &vp); r.vp = vp; }
    if (!r.have_vp || memcmp(&r.sc, &sc, sizeof sc)) { vkCmdSetScissor(cb, 0, 1, &sc); r.sc = sc; } r.have_vp = true;
    // [ETERNAL descfix] DB2: also when a pool recipe finds the ring chunk at index 1 (a non-pool draw bound the buffers of this run: before, the pool draw then
    // set its set-1 offset against the ring chunk and read the pool arrays from it; same rule as dbc::plan, the recipe carries the heap address only when pool)
    if (r.desc_chunk != dci || (rc.pool && !r.desc_heap)) { VkDescriptorBufferBindingInfoEXT bb[2]{}; for (int i = 0; i < 2; i++) { bb[i].sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT; bb[i].usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT; }
        bb[0].address = g.desc.c[dci].dev; bb[1].address = rc.pool ? rc.heap_dev : g.desc.c[dci].dev; descbuf::p_bind(cb, 2, bb); r.desc_chunk = dci; r.desc_heap = rc.pool; r.cur_layout = VK_NULL_HANDLE; }
    { const uint32_t idx[2] = { 0, 1 }; const VkDeviceSize off[2] = { doff, rc.heap_off }; const bool both = rc.pool && r.cur_layout != rc.layout; descbuf::p_offs(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, rc.layout, 0, both ? 2 : 1, idx, off); r.cur_layout = rc.layout; }
    if (vbn && (r.vbn != vbn || memcmp(r.vb, vb, vbn * sizeof vb[0]) || memcmp(r.vbo, vbo, vbn * sizeof vbo[0]))) { vkCmdBindVertexBuffers(cb, 0, vbn, vb, vbo); memcpy(r.vb, vb, sizeof vb); memcpy(r.vbo, vbo, sizeof vbo); r.vbn = vbn; }
    if (ix) { if (r.ib != ibuf.buffer || r.ibo != ibuf.offset || r.it != it) { vkCmdBindIndexBuffer(cb, ibuf.buffer, ibuf.offset, it); r.ib = ibuf.buffer; r.ibo = ibuf.offset; r.it = it; }
        vkCmdDrawIndexed(cb, dcost::count(prim, uint32_t(count)), dcost::inst(uint32_t(ix->instances)), 0, ix->base_vertex, uint32_t(ix->base_instance)); }
    else vkCmdDraw(cb, dcost::count(prim, uint32_t(count)), 1, uint32_t(first), 0);
    // bookkeeping
    run.last_op = op_index; ++run.draws; run.restart_eff = rc.restart_eff; run.pool |= rc.pool; run.reads.insert(run.reads.end(), reads.begin(), reads.end());
    if (s.ds.dt || s.ds.st || s.bounds.enable) run.depth_used = true; if (s.rt.depth && (s.ds.dw || s.ds.st)) run.depth_written = true; for (int i = 0; i < s.rt.n && i < 8; i++) if (s.rt.color[i]) run.color = true;
    r.nat->keep.push_back(rp);
    if (rc.request) run.req = true;
    if (rc.gsdrop && !s.shader[4]) { ++run.gs_draws; run.gs_idx += uint64_t(uint32_t(count)) * std::max<uint32_t>(1, ix ? uint32_t(ix->instances) : 1); ++run.gs_cull[s.poly.cull & 3u]; }
    if (rc.bda) for (auto &e : pay) if (e.kind == S_BDA) { ++run.nbda;   // the submit checks each distinct word pair / pointer once
        bool hw = false; for (size_t q = run.pw.size(); q-- > 0 && run.pw.size() - q <= 8 && !hw;) hw = run.pw[q].wa == e.w.wa; if (!hw) run.pw.push_back(e.w);
        bool hp = false; for (size_t q = run.ptr.size(); q-- > 0 && run.ptr.size() - q <= 8 && !hp;) hp = run.ptr[q].a == e.ga && run.ptr[q].base == e.pk.base && run.ptr[q].limit == e.pk.limit; if (!hp) run.ptr.push_back(PtrRef{ e.ga, e.pk.base, e.pk.limit }); }
    { bool have = false; for (uint32_t i = 0; i < run.ncrumb && !have; i++) have = run.crumb[i][0] == s.shader[0] && run.crumb[i][1] == s.shader[3] && run.crumb[i][2] == s.shader[4];
      if (!have && run.ncrumb < 8) { run.crumb[run.ncrumb][0] = s.shader[0]; run.crumb[run.ncrumb][1] = s.shader[3]; run.crumb[run.ncrumb][2] = s.shader[4]; ++run.ncrumb; } }
    if (r.verify) { VRec v{}; v.pipe = rc.pipe; v.dyn = rc.dyn; v.vals = rc.vals; v.vp = vp; v.sc = sc; v.vbmask = 0; for (uint32_t i = 0; i < rc.nb; i++) { const uint32_t bi = rc.b[i].binding; if (int(bi) != rc.zero) { v.vbmask |= 1u << bi; v.vb[bi] = vb[bi]; v.vbo[bi] = vbo[bi]; } }
        v.ib = ix ? ibuf.buffer : VK_NULL_HANDLE; v.ibo = ix ? ibuf.offset : 0; v.it = it; v.count = uint32_t(count); v.inst = ix ? uint32_t(ix->instances) : 1; v.first = ix ? 0 : uint32_t(first); v.first_inst = ix ? uint32_t(ix->base_instance) : 0; v.base_vertex = ix ? ix->base_vertex : 0; if (r.c_ev >= 0) { const QEv &ce = run.ev[size_t(r.c_ev)]; v.ck = ce.ck; v.cm = ce.cm; v.caddr = ce.addr; }
        for (auto &e : pay) { v.pay.push_back({ e.vb, e.vo, e.n }); v.pay_kind.push_back(e.kind); v.pb.push_back(e.kind == S_BDA ? e.pk : PKey{}); } run.vr.push_back(std::move(v)); }
    if (r.nat->at.size() <= op_index) { r.nat->at.resize(op_index + 1, -1); r.nat->draw_ix.resize(op_index + 1, UINT32_MAX); }
    r.nat->at[op_index] = r.open; r.nat->draw_ix[op_index] = run.draws - 1; ++r.native;
    return true; }
// S6d: a reset / report record that stays in the open run (draw_ix: bit 31 + its event's index)
inline void ev_mark(Rec &r, Run &run, uint32_t op_index) { if (r.nat->at.size() <= op_index) { r.nat->at.resize(op_index + 1, -1); r.nat->draw_ix.resize(op_index + 1, UINT32_MAX); }
    r.nat->at[op_index] = r.open; r.nat->draw_ix[op_index] = 0x80000000u | uint32_t(run.ev.size() - 1); run.last_op = op_index; }
// a kept record (not a state delta): op_index = its index in the block's ops
void op(Rec *rp, uint32_t o, const uint8_t *p, uint32_t n, uint32_t op_index) {
    Rec &r = *rp; State &s = r.t->rs;
    switch (o) {
    case OP_DRAW: { ++r.draws; if (n < sizeof(p_draw)) { close_run(r); return; } p_draw a; memcpy(&a, p, sizeof a); if (!draw(r, op_index, a.prim, a.first, a.count, nullptr)) close_run(r); return; }
    case OP_DRAW_IDX: { ++r.draws; if (n < sizeof(p_draw_idx)) { close_run(r); return; } p_draw_idx a; memcpy(&a, p, sizeof a); if (!draw(r, op_index, a.prim, 0, a.count, &a)) close_run(r); return; }
    case OP_BIND_PROGRAM: { if (n < sizeof(p_bind_program)) { r.prog_ok = false; return; } p_bind_program a; memcpy(&a, p, sizeof a);
        for (unsigned st = 0; st < 6; st++) if (a.stages & (1u << nvn_stage[st])) s.shader[st] = nullptr; if (!a.prog) return;
        ProgVal v{}; bool hit = false; { std::shared_lock<std::shared_mutex> l(prog_mu); auto f = progs.find(a.prog); if (f != progs.end() && f->second.serial == uint32_t(a.prog->serial)) { v = f->second; hit = true; } }
        if (!hit) { r.prog_ok = false; return; } r.prog_ok = true;
        for (unsigned i = 0; i < 6; i++) { Shader *x = v.sh[i]; if (x && (a.stages & (1u << nvn_stage[x->stage]))) s.shader[x->stage] = x; } return; }   // stays in the run (deterministic: the program's shaders)
    case OP_UPDATE_UB: { if (n >= 16 && r.open >= 0) { uint64_t a[2]; memcpy(a, p, 16); if (overlaps(r.nat->runs[size_t(r.open)].reads, a[0], a[1])) close_run(r); else r.upd.push_back({ a[0], a[1] }); } return; }   // memory, not State: ends the run only when a draw of it read the bytes
    case OP_RESET_COUNTER: { uint64_t type = ~0ull; if (n >= 8) memcpy(&type, p, 8);
        if (r.open >= 0 && type == NVN_COUNTER_TYPE_SAMPLES_PASSED && r.nat->runs[size_t(r.open)].own_q) { Run &run = r.nat->runs[size_t(r.open)];   // S6d: stays in the run
            if (r.q_open) { vkCmdEndQuery(run.cb, r.q_pool, r.q_index); r.q_open = false; }
            run.ev.push_back(QEv{ Q_RESET, 0, 0, VK_NULL_HANDLE, 0 }); r.q_draws = 0; s.count_samples = true; ev_mark(r, run, op_index); return; }
        s.count_samples = true; close_run(r); return; }
    case OP_REPORT_COUNTER: { uint64_t type = ~0ull, addr = 0, vv = 0; if (n >= 16) { memcpy(&type, p, 8); memcpy(&addr, p + 8, 8); } if (n >= 24) memcpy(&vv, p + 16, 8);
        if (r.open >= 0 && type == NVN_COUNTER_TYPE_SAMPLES_PASSED && addr && !(vv >> 63) && r.nat->runs[size_t(r.open)].own_q) { Run &run = r.nat->runs[size_t(r.open)];
            if (r.q_open) { vkCmdEndQuery(run.cb, r.q_pool, r.q_index); r.q_open = false; }   // the report sums the queries so far; the next counted draw begins a new one
            run.ev.push_back(QEv{ Q_REPORT, 0, r.q_draws, VK_NULL_HANDLE, addr }); ev_mark(r, run, op_index); return; }
        close_run(r); return; }
    case OP_X_RENDER_COND: {
        if (r.open >= 0 && n >= sizeof(p_render_cond) && r.nat->runs[size_t(r.open)].own_c) { Run &run = r.nat->runs[size_t(r.open)]; p_render_cond c; memcpy(&c, p, sizeof c);   // S6d: stays in the run
            if (r.c_open) { p_cend(run.cb); r.c_open = false; }
            QEv e{ C_SET, 0, 0, VK_NULL_HANDLE, c.addr }; e.ck = c.kind; e.cm = c.mode;
            if (c.kind != 0 && !(e.pred = pred_scope(r, run.cb))) { close_run(r); return; }   // no predicate word: the record goes to the old path, the next draw begins a run
            run.ev.push_back(e); r.c_ev = int(run.ev.size() - 1); ++run.nset; ev_mark(r, run, op_index); return; }
        close_run(r); return; }
    case OP_X_FENCE_SYNC: if (r.open >= 0 && r.nat->runs[size_t(r.open)].own_q) close_run(r); return;   // S6d: the reports before a fence sync are booked before it
    case OP_COUNT_: if (n >= 4) memcpy(&s.patch_size, p, 4); return;
    case OP_X_DEPTH_CLAMP: if (n >= 4) { p_flag f; memcpy(&f, p, sizeof f); s.depth_clamp = f.on != 0; } return;
    case OP_X_RAST_DISCARD: if (n >= 4) { p_flag f; memcpy(&f, p, sizeof f); s.rast_discard = f.on != 0; } return;
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: close_run(r); return;
    default:
        if (o == OP_COUNT_ + 3 || o == OP_COUNT_ + 7 || o == OP_COUNT_ + 8) { ++r.draws; ++r.def[D_OTHERDRAW]; }
        close_run(r); return; }   // anything else: the old path at its place, the next draw opens a new run
}
void rec_end(Rec *rp, rxc::Block *b) {
    Rec &r = *rp; close_run(r);
    // runs whose first op lies after a refusal never reach the submit (the block is dropped); a block without runs carries nothing
    if (!b->valid || r.nat->runs.empty()) { delete r.nat; r.nat = nullptr; }
    else { r.nat->at.resize(b->ops.size(), -1); r.nat->draw_ix.resize(b->ops.size(), UINT32_MAX); Native *nat = r.nat; b->nr = std::shared_ptr<void>(nat, [](void *x) { delete static_cast<Native*>(x); }); }
    const uint64_t ns = timing_clock() - r.t0; r_ns.fetch_add(ns, std::memory_order_relaxed); r_thread_ns[r.t->id & 7].fetch_add(ns, std::memory_order_relaxed); r_handles.fetch_add(1, std::memory_order_relaxed);
    r_draws.fetch_add(r.draws, std::memory_order_relaxed); r_native.fetch_add(r.native, std::memory_order_relaxed); r_runs.fetch_add(r.runs, std::memory_order_relaxed);
    for (unsigned i = 0; i < D_N; i++) if (r.def[i]) r_def[i].fetch_add(r.def[i], std::memory_order_relaxed); }

// ---- submit side (nvn-translate) ----
const VRec *vcur = nullptr;   // verify: the native encoding of the draw the old path is running
// The switches under which draw() does more than translate (logs, probes, skips, other pipelines): such runs go to the old path. 0 = none; else 1 + the index
// (NVN PERF nrec "global:" names it). DM_GFX_CRUMBS and the render-enable condition are served natively (run_crumbs; the condition at the run's first record).
static const char *const global_names[17] = { "capture", "drawlog", "indlog", "taaprobe", "skipkeys", "gskip", "pendprog", "missprog", "vkrec", "occb", "fcache", "stagesets", "pstat", "dynverify", "passprof", "ppcull", "occ" };
int globals_why(const Run &run) {
    const bool c[17] = { capture.active, draw_log_fp != nullptr, indlog_left != 0, taafix::probe_on(), skipk::any, pipeguard::gskip_n != 0, pending_prog.on, missing_program,
        vkrec::on, occb::on(), fcache::cur != nullptr, stagesets::ps(), pipe_stats, dynall::mode > 1, slots[slot_index].prof, run.gs_draws && ppcull::get() > 0, run.own_q && (no_occlusion_queries || g1::tail) };
    for (int i = 0; i < 17; i++) if (c[i]) return 1 + i;
    return 0; }
// The render-enable condition in effect (condr; set by the OP_X_RENDER_COND record before the run: a condition record always ends a run), for a whole run:
// 0 draw it, 1 the host leaves it out (DM_GFX_COND_RENDER 2 / 3: what condr::skip_draw decides for each of its draws), 2 GPU conditional rendering (mode 1): old path.
inline int cond_decision() {
    if (!condr::kind) return 0;
    if (condr::gpu_would()) return 2;
    if (condr::mode <= 0) return 0;
    if (condr::mode == 3 && ab_off("condr")) return 0;
    return condr::kind == 1 || (condr::kind == 2 && !condr::render && condr::mode >= 2) ? 1 : 0; }
void run_crumbs(const Run &run) { if (!crumbs::active || !run.ncrumb) return;
    for (uint32_t i = 0; i < run.ncrumb; i++) crumbs::note_draw(shader_k64(run.crumb[i][0]), shader_k64(run.crumb[i][1]), shader_k64(run.crumb[i][2]));
    crumbs::cur.draws += run.draws > run.ncrumb ? run.draws - run.ncrumb : 0; }
// draw()'s pass part for the current State (create_pass, parts, occlusion run, begin_pass, lazy clear)
void open_pass_for(Run &run) {
#ifdef DM_GAME_ETERNAL
    if (run.pool && bindless::uses(false)) bindless::sync(recording_slot().cmd, false);
#endif
    Commands c(true); Pass p; create_pass(p, c);
    if (parts::mode > 0 && (!open_pass.cmd || open_pass.cmd != c.command || open_pass.pass != p.pass || open_pass.framebuffer != p.framebuffer) && part_due()) { end_open_pass(); part_cut(1); c.command = recording_slot().cmd; }
    VkQueryPool occlusion{}; uint32_t occlusion_index = 0; bool counting = state.count_samples && !no_occlusion_queries && !ab_off("occ") && !run.own_q;   // own_q: the run counts by itself
    if (counting && g1::tail_gap) { counting = false; ++g1::tail_draws; ++g1::tail_gap_draws; }
    const bool new_run = counting && (!occlusion_batch_enabled || ab_off("query") || !open_occlusion.cmd || open_pass.cmd != c.command || open_pass.pass != p.pass || open_pass.framebuffer != p.framebuffer);
    if (new_run) occlusion_query(occlusion, occlusion_index);
    if (open_pass.cmd != c.command || open_pass.pass != p.pass || open_pass.framebuffer != p.framebuffer) { end_open_pass();
#ifdef DM_GAME_ETERNAL
        if (run.pool) bindless::before_pass(c.command);
#endif
        begin_pass(p, c); open_pass.cmd = c.command; open_pass.pass = p.pass; open_pass.framebuffer = p.framebuffer; open_pass.images = p.images; rt_age(p.images); open_pass.depth_attached = state.rt.depth != nullptr;
        for (auto *pi : p.images) { if (pi->prior_write > barrier_seq) open_pass.dirty_begin = true; if (pi->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) pi->lrz_slot = slot_serial; } ++perf.passes; }
    if (lazy_pending) lazy_clear_begin(p, c.command);
    open_pass.draws += run.draws; if (run.depth_used) open_pass.depth_used = true; if (run.depth_written) open_pass.depth_written = true; if (run.color) open_pass.color_targets = true;
    if (new_run) { end_occlusion_query(); begin_occlusion_query(c.command, occlusion, occlusion_index); }
    if (run.own_q) end_occlusion_query();   // S6d: its own queries may not nest in the primary's
    for (auto &v : run.reads) zc::stamp_view_addr(v.first, v.second);   // [zc31] a replay-time CPU write over these pages is now a hazard (a GPU write in order)
    p_exec(c.command, 1, &run.cb);
    bind_cache_reset();   // the primary's bound state is undefined after vkCmdExecuteCommands
    state.restart_eff = run.restart_eff; pipe_memo_valid = false; }
// S6d: a committed run's predicate words are written where the old path evaluates the condition: the lead word at the run's first record (the condition in
// effect before it), each condition record at its own place through condr::set (the engine's condition state then is what the old path's would be)
void lead_set(Run &run) { if (!run.lead) return; const int cd = cond_decision(); *run.lead = cd == 1 ? 0u : 1u;
    if (condr::kind) { cond_draws += run.lead_n; cond_draws_total += run.lead_n; if (cd == 1) { cond_skipped += run.lead_n; c_pred_skipped += run.lead_n; } else ++s_cond_runs; } }
void c_set(const QEv &e) { p_render_cond c{}; c.kind = e.ck; c.mode = e.cm; c.addr = e.addr; condr::set(c); const int cd = cond_decision(); ++c_sets;
    if (e.pred) *e.pred = cd == 1 ? 0u : 1u;
    if (condr::kind) { cond_draws += e.n; cond_draws_total += e.n; if (cd == 1) { cond_skipped += e.n; c_pred_skipped += e.n; } } }
// DM_GFX_NREC_OPS 16: what draw() does before anything else for a draw of pool shaders (bindless::sync: the residency request for the State of this record, the
// heap walk, uploads into the prologue; it may end the submission, as in draw()). A culling GS draw() would have dropped is out of the State meanwhile.
void req_sync(Run &run) {
#ifdef DM_GAME_ETERNAL
    if (run.own_c && cond_decision() == 1) return;   // the host would leave this draw out (its predicate word is 0): no request, as on the old path
    Shader *gs = run.gs_draws ? state.shader[3] : nullptr; if (gs) state.shader[3] = nullptr;
    if (bindless::uses(false)) { bindless::sync(recording_slot().cmd, false); ++s_req; }
    if (gs) state.shader[3] = gs;
#endif
}
// S6d: the engine's bookkeeping of a run's query events, in record order, in the slot the run executes in (executed = false: the condition left the run out, its
// secondary never runs: resets and reports only)
void q_replay(Run &run, bool executed) {
    if (run.ev.empty()) return; Slot &sl = recording_slot();
    for (const QEv &e : run.ev) switch (e.kind) {
    case Q_BEGIN: if (executed) { auto &es = epochs[counter_epoch]; es.q.push_back({ &sl, e.pool, e.index, 0, false }); sl.nrec_q.push_back({ e.pool, e.index, counter_epoch, es.size() - 1 }); ++occlusion_queries_started; ++q_n[0]; } break;
    case Q_RESET: state.samples_passed = 0; ++counter_epoch; state.count_samples = true; ++counter_ops[0]; g1::tail_gap = false; g1::tail_gap_draws = 0; apipe::samples_open = true; apipe::left_in_query = false; ++q_n[1]; break;
    case C_SET: break;   // done at its own record (c_set)
    case Q_REPORT: { ++counter_ops[2]; samples_report_seen = true; apipe::samples_open = false;
        PendingReport r{ e.addr, uint64_t(NVN_COUNTER_TYPE_SAMPLES_PASSED), counter_epoch, size_t(epochs[counter_epoch].size()), nullptr, VK_NULL_HANDLE, 0, 0, false };
        if (apipe::left_in_query) { r.visible = true; apipe::left_in_query = false; }
        g1::rep_epoch = counter_epoch; g1::tail_gap_draws = 0; r.slot = &sl; r.ts_mode = 1; ++g1::ts_derived;   // no GPU timestamp of its own: the retire spreads one (DM_GFX_SAMPLES_TS=0 semantics)
        pending_reports.push_back(r); rep_box.add(r.addr, 16); reptab::pend_add(r.addr); ++samples_inpass_n; ++q_n[2]; if (!executed) ++q_skipped_reports; break; }
    } }
// verify: a reset / report record of a compared run, before the old path runs it
void q_verify(Run &run, uint32_t ei, uint32_t op_index) { if (ei >= run.ev.size()) return; const QEv &e = run.ev[ei];
    if (e.kind == Q_RESET) v_q0 = v_qdraws;
    else if (e.kind == Q_REPORT) { ++v_qchecks; const uint64_t got = v_qdraws - v_q0;
        if (got != e.n) { ++v_qbad; if (v_bad_total++ < 16) xbg_logf("【红】NVN nrec verify: samples report at record %u (%#llx): the recorder has %u draws since the reset / the run's start, the old path made %llu", op_index, (unsigned long long)e.addr, e.n, (unsigned long long)got); } } }
// execute_pre, before a kept record: 1 = the record belongs to a native run (skipped here; the run executes at its last record); 0 = run it on the old path.
// The checks at a run's first record are the same in verify mode (DM_GFX_NREC=2): only a run mode 1 would execute is compared with the old path, the others
// count as the fallbacks / condition skips mode 1 would have, so a verify run predicts the native share and never reports a run that would not have executed.
int at_op(rxc::Block *b, uint32_t i) {
    Native *nat = static_cast<Native*>(b->nr.get()); if (!nat || i >= nat->at.size() || nat->at[i] < 0) return 0;
    Run &run = nat->runs[size_t(nat->at[i])]; const bool ver = mode == 2;
    if (i == run.first_op) {
        auto fb = [&](Fb f) { ++s_fb[f]; s_fb_draws += run.draws; run.state = 2; return 0; };
        if (mode <= 0) { run.state = 2; return 0; }
        if (const int g = globals_why(run)) { ++s_global[g]; return fb(F_GLOBAL); }
        if (stats.presents.load(std::memory_order_relaxed) > nat->frame + AGE) return fb(F_AGE);
        if (run.recipes_gen != recipes_gen.load(std::memory_order_acquire) || run.pipes_gen != pipe_gen()) return fb(F_GEN);
        if (memcmp(state.shader, run.sh, sizeof run.sh)) return fb(F_SHADER);
        if (state.count_samples != run.count_samples) return fb(F_COUNT);
        for (auto &c : run.chk) if (memcmp(reinterpret_cast<const uint8_t*>(&state) + c.off, run.blob.data() + c.at, c.len)) return fb(F_SLICE);
        // a copy-path GPU result pending over bytes the run reads in place: the old path reads the result (pending_view), guest memory does not have it yet
        for (auto &v : run.reads) if (wb_box.may(v.first, v.second)) for (auto &w : pending_writebacks) if (!wb_direct(w) && xbg_wb_overlaps(v.first, v.second, w.addr, w.bytes)) return fb(F_PENDING);
#ifdef DM_GAME_ETERNAL
        // S_BDA: the pointer words as the old path reads them now (bindless::ubo_word), then the old path's decision for each pointer
        for (auto &w : run.pw) { uint32_t v[2]; if (!bindless::guest_ok(w.wa, 8)) return fb(F_PTR);
            for (int k = 0; k < 2; k++) { const uint64_t wa = w.wa + 4 * uint64_t(k); if (zcst::overlay.empty() || !zcst::overlay_read(wa, 4, &v[k])) memcpy(&v[k], reinterpret_cast<const void*>(uintptr_t(wa)), 4); }
            if (v[0] != w.lo || v[1] != w.hi) return fb(F_PTR); }
        for (auto &q : run.ptr) { bda::Plan p{}; p.r.address = q.a; p.r.size = 4; p.written = false; bda::decide(p, false);   // size 4: with DM_GFX_BDA_WIDEN the footprint and the limit do not depend on the guessed size
            if (!p.direct || p.chunk->backing->dev + (q.a - p.chunk->lo) != q.base || uint32_t(std::min<uint64_t>(p.limit / 4, 0xffffffffu)) != q.limit) return fb(F_BDA); }
#endif
        const int cd0 = cond_decision(); if (cd0 == 2 || (run.nset && condr::mode == 1 && condr::gpu_ok)) return fb(F_COND);
        const int cd = run.nset ? 0 : cd0;   // with condition records of its own the run executes: its predicate words decide (q_replay)
        if (ver) { run.state = cd == 1 ? 2 : 4;   /* with records of its own: compared, its left-out draws are counted at each draw below */ if (cd == 1) { ++s_skip_runs; s_skip_draws += run.draws; } else { ++v_runs; v_q0 = v_qdraws; } }   // verify: the old path leaves those draws out itself (and counts them)
        else { run.state = cd == 1 ? 3 : 1; if (cd == 1) { ++s_skip_runs; s_skip_draws += run.draws; } if (run.own_c) lead_set(run);
            if (condr::kind && !run.own_c) { cond_draws += run.draws; cond_draws_total += run.draws; if (cd == 1) cond_skipped += run.draws; else ++s_cond_runs; } } }   // own_c: counted with its predicate words (q_replay)   // NVN PERF condrender, as skip_draw counts
    if (run.state == 4) { const uint32_t dx = nat->draw_ix[i]; if (dx != UINT32_MAX && (dx & 0x80000000u)) q_verify(run, dx & 0x7fffffffu, i); else if (dx < run.vr.size()) { if (run.own_c && cond_decision() == 1) ++v_qdraws;   /* the old path leaves this draw out (the secondary holds it under a predicate): counted for the report check */ else vcur = &run.vr[dx]; }
        return 0; }
    if (run.state != 1 && run.state != 3) return 0;
    if (run.state == 1) { const uint32_t dx = nat->draw_ix[i];   // this record's own part, at its place
        if (dx != UINT32_MAX && (dx & 0x80000000u)) { const uint32_t ei = dx & 0x7fffffffu; if (ei < run.ev.size() && run.ev[ei].kind == C_SET) c_set(run.ev[ei]); }
        else if (dx != UINT32_MAX) { stats.draws.fetch_add(1, std::memory_order_relaxed); if (run.req) req_sync(run); } }
    if (i == run.last_op && run.state == 3) q_replay(run, false);
    if (i == run.last_op && run.state == 1) {
        const uint64_t t0 = timing_clock(); open_pass_for(run); run_crumbs(run);
#ifdef DM_GAME_ETERNAL
        bda::direct += run.nbda;   // NVN PERF bda
#endif
        q_replay(run, true);
        if (run.gs_draws) { ppcull::draws += run.gs_draws; ppcull::indices += run.gs_idx; for (unsigned q = 0; q < 4; q++) ppcull::by_cull[q] += run.gs_cull[q]; }   // NVN PERF prepass
        ++s_runs; s_draws += run.draws; s_ns += timing_clock() - t0;
        Slot &sl = recording_slot(); sl.retire.objects.push_back(b->nr);   // the secondary's pool generation, the snapshot's Backings and the recipes' pipelines outlive the GPU's use
    }
    return 1; }
// verify (DM_GFX_NREC=2): draw() at its bind site, with what it bound
bool is_zc_buffer(VkBuffer b) { const auto s = zc::take_snap(); if (!s) return false; for (auto &e : s->e) if (e.buffer == b) return true; return false; }
void verify_draw(VkPipeline pipe, const VkViewport &vp, const VkRect2D &sc, const std::vector<std::pair<uint32_t,Buffer*>> &vbs, const Buffer *ib, VkIndexType it, const Descriptors &d,
                 uint32_t count, uint32_t inst, uint32_t first, uint32_t first_inst, int32_t base_vertex, bool indexed) {
    const VRec *v = vcur; vcur = nullptr; if (!v) return; ++v_checks; ++v_qdraws; const char *bad = nullptr; char detail[160] = "";
    if (v->ck >= 0 && (condr::kind != v->ck || (v->ck == 2 && (condr::nmode != v->cm || condr::addr != v->caddr)))) { bad = "render condition"; ++v_cbad; snprintf(detail, sizeof detail, "old kind %d mode %d addr %#llx nrec kind %d mode %d addr %#llx", condr::kind, condr::nmode, (unsigned long long)condr::addr, v->ck, v->cm, (unsigned long long)v->caddr); }
    else if (pipe != v->pipe) bad = "pipeline";
    else if (const char *w = v->dyn ? dynall::vals_diff(dynall::cur, v->vals) : nullptr) { bad = "dynamic values"; snprintf(detail, sizeof detail, "%s", w); }
    else if (memcmp(&vp, &v->vp, sizeof vp)) bad = "viewport";
    else if (memcmp(&sc, &v->sc, sizeof sc)) bad = "scissor";
    else if (indexed && ib && is_zc_buffer(ib->buffer) && (ib->buffer != v->ib || ib->offset != v->ibo || it != v->it)) bad = "index buffer";
    else if (count != v->count || inst != v->inst || (!indexed && first != v->first) || (indexed && (base_vertex != v->base_vertex || first_inst != v->first_inst))) bad = "draw arguments";
    else { for (auto &x : vbs) if (x.first < 16 && (v->vbmask >> x.first & 1) && is_zc_buffer(x.second->buffer) && (x.second->buffer != v->vb[x.first] || x.second->offset != v->vbo[x.first])) { bad = "vertex buffer"; snprintf(detail, sizeof detail, "binding %u", x.first); break; }
        if (!bad) { if (d.payload.size() != v->pay.size()) bad = "set-0 size";
            else for (size_t i = 0; i < v->pay.size(); i++) { const uint8_t k = v->pay_kind[i]; if (k == S_DRV0 || k == S_DRV2) continue; const VkDescriptorBufferInfo &o = d.payload[i].buffer, &m = v->pay[i];
                if (k == S_BDA) {   // the two paths keep their blocks in different buffers: the contents must agree (base, limit, slot)
                    const Buffer *ob = nullptr; for (auto &x : d.buffers) if (x.buffer == o.buffer && x.offset == o.offset && x.mapped) { ob = &x; break; }
                    if (!ob) { ++v_unread; continue; }
                    XbgBdaPointerBlock pb; memcpy(&pb, ob->mapped, sizeof pb); const PKey &n = v->pb[i];
                    if (pb.base != n.base || pb.limit_words != n.limit || pb.slot != n.slot) { bad = "pointer block"; snprintf(detail, sizeof detail, "element %zu old base %#llx limit %u slot %u nrec base %#llx limit %u slot %u", i, (unsigned long long)pb.base, pb.limit_words, pb.slot, (unsigned long long)n.base, n.limit, n.slot); break; }
                    continue; }
                if (o.buffer != m.buffer && !is_zc_buffer(o.buffer)) { ++v_copied; continue; }   // the old path copied these bytes (sticky / snapshot): nrec reads them in place (ZC_STICKY=2)
                if (o.buffer != m.buffer || o.offset != m.offset || (o.range != m.range && o.range != VK_WHOLE_SIZE)) { bad = "set-0 buffer"; snprintf(detail, sizeof detail, "element %zu kind %u old %p+%llu/%llu nrec %p+%llu/%llu", i, unsigned(k), (void*)o.buffer, (unsigned long long)o.offset, (unsigned long long)o.range, (void*)m.buffer, (unsigned long long)m.offset, (unsigned long long)m.range); break; } } } }
    if (bad) { ++v_bad; if (v_bad_total++ < 16) xbg_logf("【红】NVN nrec verify: draw %llu: %s differs %s (vs=%s ps=%s)", (unsigned long long)stats.draws.load(), bad, detail, state.shader[0] ? state.shader[0]->key.c_str() : "-", state.shader[4] ? state.shader[4]->key.c_str() : "-"); } }
void report(double f) {
    init(); const double rh = double(r_handles.exchange(0)); if (mode <= 0 && !rh && !s_runs) return;
    const double rns = double(r_ns.exchange(0)), rd = double(r_draws.exchange(0)), rn = double(r_native.exchange(0)), rr = double(r_runs.exchange(0));
    char def[400]; int at = 0; for (unsigned i = 0; i < D_N; i++) { const double x = double(r_def[i].exchange(0)); if (x) at += snprintf(def + at, sizeof def - size_t(at), " %s=%.1f", def_names[i], x / f); } def[at] = 0;
    char th[200]; int tt = 0; for (unsigned i = 0; i < 8; i++) { const double x = double(r_thread_ns[i].exchange(0)); if (x) tt += snprintf(th + tt, sizeof th - size_t(tt), " t%u=%.2f", i, x / 1e6 / f); } th[tt] = 0;
    char fbs[300]; int fa = 0; for (unsigned i = 0; i < F_N; i++) if (s_fb[i]) fa += snprintf(fbs + fa, sizeof fbs - size_t(fa), " %s=%.1f", fb_names[i], s_fb[i] / f); fbs[fa] = 0;
    size_t cb_idle = 0; { std::lock_guard<std::mutex> l(tls_mu); for (TL *t : tls) { std::lock_guard<std::mutex> l2(t->cbs.mu); cb_idle += t->cbs.returned.size(); } }   // returned and not yet reused (a thread's own free list is its own to read)
    char gl[300]; int ga = 0; gl[0] = 0; for (unsigned i = 1; i < 18; i++) if (s_global[i]) ga += snprintf(gl + ga, sizeof gl - size_t(ga), "%s%s=%.1f", ga ? " " : " global: ", global_names[i - 1], s_global[i] / f);
    xbg_logf("NVN PERF nrec mode=%d per_frame rec handles=%.1f draws=%.1f native=%.1f runs=%.1f (%.1f draws/run) defer:%s | rec_ms=%.2f by_thread:%s | recipes=%zu new=%.1f pub_checks=%.1f | submit runs=%.1f draws=%.1f front_us/draw=%.2f cond runs=%.1f skipped runs=%.1f (draws %.1f) fallback runs:%s (draws %.1f)%s | verify runs=%.1f checks=%.1f bad=%.1f old_copied=%.1f blocks_unread=%.1f | q queries=%.1f resets=%.1f reports=%.1f (in skipped runs %.1f) read=%.1f unavail=%llu verify reports=%.1f bad=%.1f | cond sets=%.1f predicate_skipped_draws=%.1f verify bad=%.1f | req syncs=%.1f | cb total=%u idle=%zu cap=%u refused=%llu | ops=%#x run_min=%u ring_mb=%.1f",
        mode, rh / f, rd / f, rn / f, rr / f, rr ? rn / rr : 0.0, def, rns / 1e6 / f, th, recipes.size(), pub_new / f, pub_n / f, s_runs / f, s_draws / f, s_draws ? double(s_ns) / 1e3 / double(s_draws) : 0.0, s_cond_runs / f, s_skip_runs / f, s_skip_draws / f, fbs, s_fb_draws / f, gl, v_runs / f, v_checks / f, v_bad / f, v_copied / f, v_unread / f, q_n[0] / f, q_n[1] / f, q_n[2] / f, q_skipped_reports / f, nrec_q_read / f, (unsigned long long)nrec_q_unavail, v_qchecks / f, v_qbad / f, c_sets / f, c_pred_skipped / f, v_cbad / f, s_req / f, cb_budget.total.load(), cb_idle, cb_budget.cap.load(), (unsigned long long)cb_budget.refused.load(), unsigned(ops_mask.load()), run_min.load(), double(ring_chunks.load()) * double(RING_CHUNK) / 1048576.0);
    s_runs = s_draws = s_ns = s_fb_draws = v_checks = v_bad = v_copied = pub_new = pub_n = s_skip_runs = s_skip_draws = s_cond_runs = v_runs = v_unread = q_skipped_reports = v_qchecks = v_qbad = nrec_q_read = c_sets = c_pred_skipped = v_cbad = s_req = 0; for (auto &x : q_n) x = 0; for (auto &x : s_fb) x = 0; for (auto &x : s_global) x = 0; }
} // namespace nrec
void nrec_report(double f) { nrec::report(f); }
void nrec_recipes_clear() { nrec::recipes_clear(); }
