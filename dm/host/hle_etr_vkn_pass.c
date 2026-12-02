// [ETERNAL route B] Package 2.4 (docs/NATIVE_PLAN_2026-11-25.md 3.8; ETR-MAP-2 7, ETR-MAP-3 7): the engine's targets and clears on our own
// driver, DM_VK_NATIVE=1 only. The game side of dm/gfx/vkn/vkn_rpass.c (the rules are written there: resting layouts, lazy begin,
// clears folded into load ops, zero-fill at the first use).
//   nvnCommandBufferSetRenderTargets  W_SetRT 0x3288d9c (116 sites) calls it with ctx+0x198 / +0x1d8 / +0x298 / +0x2a0: the textures ->
//                                      our images (hle_etr_vkn_tex.c), the 16-byte NVNtextureView -> level / layer; vkn_rp_targets.
//   nvnCommandBufferClearColor        44 sites (target 0 or a variable, mask 0xf): vkn_rp_clear_color.
//   nvnCommandBufferClearDepthStencil 11 sites ((depth, depth mask, stencil, stencil mask) = (0,1,0xff), (1,0,0), (0,0,0xff), (1,1,0xff)).
// A buffer without a recorder (not a context buffer) keeps the HLE function.
// Switch DM_VK_NATIVE_PASSLOG (diagnostics, default 0): 1 = a census line every 10 s (pass begins a frame against the target of
// package 4.2, clears folded / as commands / clear-only passes, reopens of the same targets inside a context, neighbouring contexts that
// end and begin on the same targets, begins by context); k >= 2 = that, plus the whole list of passes of one frame every k seconds.
// [4.2 27.11] Switch DM_VK_NATIVE_PLAN (vkn_rpass.h "the pass plan"): 1 default on every GPU class (exact: only the render area
// changes, proven at every draw / clear), 0 = every pass on the whole target as package 2.4, 2 = verify (whole target, the prediction
// checked against every draw). The census line names why passes end and why the same set reopens, and the tile-traffic model MB.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_tex.h"
#include "hle_etr_vkn_shcache.h"   // [4.6 27.11] the shadow cache hears what else is recorded (weak: a link without it)
#pragma weak etr_vkn_shc_event
#pragma weak etr_vkn_shc_targets
#pragma weak etr_vkn_shc_clear
#pragma weak etr_vkn_shc_clear_ds   // [Р10 2.12]
#pragma weak etr_vkn_shc_frame_end
#include "hle_etr_vkn_rtdump.h"   // [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT (weak)
// [ghost5 28.11] DM_VK_NATIVE_TEXSUM: ../gfx/nvn/nvn_texsum.c (weak: the host tests link without it; the header is not copied with them)
void dm_texsum_frame(int path, uint64_t frame) __attribute__((weak));
#pragma weak etr_vkn_rtdump_install
#include "hle_etr_vkn_loadclr.h"   // [ghost6 29.11] DM_VK_NATIVE_LOADCLEAR (weak: links without it)
#pragma weak etr_vkn_loadclr_install
#pragma weak etr_vkn_loadclr_target
#pragma weak etr_vkn_loadclr_frame
#include "hle_etr_vkn_fxpass.h"   // [5.8 2.12] DM_VK_NATIVE_FXPASS (weak: links without it)
#pragma weak etr_vkn_fx_install
#pragma weak etr_vkn_fx_census
static int g_lclr;   // [ghost6] etr_vkn_loadclr_install said on
// [5.3а 30.11] the front end enabled a STORE_OP_NONE extension (android/vulkan_present.cpp: 1 VK_KHR_load_store_op_none, 2 VK_EXT_load_store_op_none,
// 3 VK_QCOM_render_pass_store_ops; 0 none listed; absent in links without the front end)
extern int dm_vk_store_none __attribute__((weak));
static const char *const k_sn_name[4] = {"none listed", "VK_KHR_load_store_op_none", "VK_EXT_load_store_op_none", "VK_QCOM_render_pass_store_ops"};
#pragma weak etr_vkn_rtdump_frame
#define SHC_EV(r, ev) do { if (etr_vkn_shc_event && (r)) etr_vkn_shc_event(etr_vkn_rec_ctx_index(r), (ev)); } while (0)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { CTX_N = 13, PASS_TARGET = 15 };
static const char *const k_ctx_name[CTX_N] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION",
                                              "CLUSTER_SETUP_TILES", "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND",
                                              "POST_PROCESS_GUI", "END_FRAME"};
static int g_log, g_on, g_plan_vp;
int etr_vkn_pass_plan_vp(void) { return g_plan_vp; }   // [4.2] DM_VK_NATIVE_PLAN_VP
static _Atomic uint64_t c_rt_other, c_rt_noimg, c_clear_other, c_cross_same, c_frames;
int etr_vkn_pass_log_level(void) { return g_log; }

// the guest's 16-byte NVNtextureView (hle_nvn.c view16_t, DM_GAME_ETERNAL; the same as hle_etr_vkn_tex.c etr_view16)
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } etr_view16;
_Static_assert(sizeof(etr_view16) == 16, "packed NVNtextureView");
static vkn_rp_att att_of(const void *tex, const void *view) {
    vkn_rp_att a = {NULL, 0, 0, VK_FORMAT_UNDEFINED};
    if (!tex) return a;
    a.img = etr_vkn_tex_img_fmt(tex, &a.fmt);   // [С4/1 fast30] an alias of another format renders in its own
    if (!a.img) { atomic_fetch_add_explicit(&c_rt_noimg, 1, memory_order_relaxed); return a; }
    if (view) { const etr_view16 *v = view; if (v->flags & 1) a.level = v->base_level; if (v->flags & 2) a.layer = v->min_layer; }
    if (a.level >= a.img->d.levels) a.level = a.img->d.levels - 1;
    if (a.layer >= a.img->d.layers) a.layer = a.img->d.layers - 1;   // (a 3D target's slice is not a layer: level 0 slice 0 for now)
    return a;
}

// ---- the recorder interface (hle_etr_vkn_rec.h) ----
void etr_vkn_rec_outside_pass(etr_vkn_rec *r) { SHC_EV(r, ETR_SHC_EV_OUTSIDE); if (r) vkn_rp_outside(etr_vkn_rec_rp(r)); }
int etr_vkn_rec_inside_pass(etr_vkn_rec *r) { SHC_EV(r, ETR_SHC_EV_DRAW); return r ? vkn_rp_inside(etr_vkn_rec_rp(r), NULL) : -1; }
int etr_vkn_rec_inside_pass_rect(etr_vkn_rec *r, const VkRect2D *rect) { SHC_EV(r, ETR_SHC_EV_DRAW); return r ? vkn_rp_inside_rect(etr_vkn_rec_rp(r), NULL, rect) : -1; }   // [4.2]
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why) { SHC_EV(r, why == VKN_RP_WHY_BARRIER ? ETR_SHC_EV_BARRIER : ETR_SHC_EV_OUTSIDE); if (r) vkn_rp_outside_why(etr_vkn_rec_rp(r), why); }   // [4.2]; [4.6] a barrier keeps the shadow cache's draws held
const vkn_rp_info *etr_vkn_rec_pass(etr_vkn_rec *r) { return vkn_rp_open_info(etr_vkn_rec_rp(r)); }
void etr_vkn_rec_scissor(etr_vkn_rec *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    vkn_rp_rec *p = etr_vkn_rec_rp(r); if (!p) return;
    if (w < 0 || h < 0) vkn_rp_scissor_reset(p); else vkn_rp_scissor(p, x, y, w, h);
}
static void shc_targets(etr_vkn_rec *r, uint32_t n, const vkn_rp_att *color, const vkn_rp_att *depth) {   // [4.6] before the set changes
    if (!etr_vkn_shc_targets || !r) return;
    uint32_t nc = 0; for (uint32_t i = 0; color && i < n; i++) nc += color[i].img != NULL;
    etr_vkn_shc_targets(etr_vkn_rec_ctx_index(r), nc, depth ? depth->img : NULL);
}
void etr_vkn_rec_targets(etr_vkn_rec *r, uint32_t n, const vkn_rp_att *color, const vkn_rp_att *depth) { shc_targets(r, n, color, depth); vkn_rp_targets(etr_vkn_rec_rp(r), n, color, depth); }

int etr_vkn_visbuf_targets(int ctx, uint32_t *n, vkn_rp_att *color, const vkn_rp_att *depth) __attribute__((weak));   // [5.20 V0 1.12] hle_etr_vkn_visbuf.c
void etr_vkn_visbuf_depth_cleared(vkn_rp_rec *rp, int depth_on) __attribute__((weak));   // [5.20 V0b 2.12] (=4 / 5: the id slot cleared with the depth)
// ---- the native entries ----
typedef void (*fn_setrt)(NVNcommandBuffer *, int, const NVNtexture *const *, const NVNtextureView *const *, const NVNtexture *, const NVNtextureView *);
typedef void (*fn_clearc)(NVNcommandBuffer *, int, const float *, int);
typedef void (*fn_cleards)(NVNcommandBuffer *, float, uint32_t, int, int);
static void n_setrt(NVNcommandBuffer *c, int n, const NVNtexture *const *ct, const NVNtextureView *const *cv, const NVNtexture *dt, const NVNtextureView *dv) {
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r) { atomic_fetch_add_explicit(&c_rt_other, 1, memory_order_relaxed); fn_setrt o = (fn_setrt)etr_vkn_old("nvnCommandBufferSetRenderTargets"); if (o) o(c, n, ct, cv, dt, dv); return; }
    if (n < 0) n = 0;
    if (n > VKN_RP_COLORS) n = VKN_RP_COLORS;
    vkn_rp_att col[VKN_RP_COLORS], dep;
    for (int i = 0; i < n; i++) col[i] = att_of(ct ? ct[i] : NULL, cv ? cv[i] : NULL);
    dep = att_of(dt, dv);
    shc_targets(r, (uint32_t)n, col, &dep);   // [4.6]
    if (g_lclr) { const int cx = etr_vkn_rec_ctx_index(r); for (int i = 0; i < n; i++) if (col[i].img) etr_vkn_loadclr_target(col[i].img, cx, i); }   // [ghost6]
    if (etr_vkn_visbuf_targets) { uint32_t nn = (uint32_t)n; if (etr_vkn_visbuf_targets(etr_vkn_rec_ctx_index(r), &nn, col, &dep)) n = (int)nn; }   // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the id target
    vkn_rp_targets(etr_vkn_rec_rp(r), (uint32_t)n, col, &dep);
}
static void n_clearc(NVNcommandBuffer *c, int idx, const float *rgba, int mask) {
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r) { atomic_fetch_add_explicit(&c_clear_other, 1, memory_order_relaxed); fn_clearc o = (fn_clearc)etr_vkn_old("nvnCommandBufferClearColor"); if (o) o(c, idx, rgba, mask); return; }
    if (etr_vkn_shc_clear) etr_vkn_shc_clear(etr_vkn_rec_ctx_index(r), r, 0);   // [4.6]
    VkClearColorValue v; memset(&v, 0, sizeof v); if (rgba) memcpy(v.float32, rgba, 16);
    vkn_rp_clear_color(etr_vkn_rec_rp(r), idx < 0 ? ~0u : (uint32_t)idx, &v, (uint32_t)mask);
}
static void n_cleards(NVNcommandBuffer *c, float depth, uint32_t dmask, int stencil, int smask) {
    etr_vkn_rec *r = etr_vkn_rec_cur(c);
    if (!r) { atomic_fetch_add_explicit(&c_clear_other, 1, memory_order_relaxed); fn_cleards o = (fn_cleards)etr_vkn_old("nvnCommandBufferClearDepthStencil"); if (o) o(c, depth, dmask, stencil, smask); return; }
    // [4.6] [Р10 2.12] a page clear of the shadow atlas may be held by the cache (recorded at its decision); else decided + counted as before
    if (etr_vkn_shc_clear_ds) { if (etr_vkn_shc_clear_ds(etr_vkn_rec_ctx_index(r), r, (dmask & 0xff) != 0, depth, (smask & 0xff) != 0)) return; }
    else if (etr_vkn_shc_clear) etr_vkn_shc_clear(etr_vkn_rec_ctx_index(r), r, 1);
    vkn_rp_clear_ds(etr_vkn_rec_rp(r), (dmask & 0xff) != 0, depth, (smask & 0xff) != 0, (uint32_t)stencil);
    if (etr_vkn_visbuf_depth_cleared) etr_vkn_visbuf_depth_cleared(etr_vkn_rec_rp(r), (dmask & 0xff) != 0);   // [5.20 V0b 2.12]
}

int etr_vkn_pass_install(void) {
    if (g_on) return 0;
    const char *e = getenv("DM_VK_NATIVE_PASSLOG");
    g_log = e && *e ? atoi(e) : 0; if (g_log < 0) g_log = 0;
    const char *pe = getenv("DM_VK_NATIVE_PLAN");   // [4.2 27.11] (1 on every GPU class: exact)
    { const int pv = pe && *pe ? atoi(pe) : etr_vkn_pol_defv(VKN_RB_PLAN, VKN_RP_PLAN_ON); vkn_rp_plan_set(pv); etr_vkn_pol_notev(VKN_RB_PLAN, pv, pe && *pe); }   // [4.1]
    const char *pv = getenv("DM_VK_NATIVE_PLAN_VP"); g_plan_vp = pv && *pv ? atoi(pv) != 0 : 0;   // (0: the scissor alone bounds a draw)
    {   // [4.1 29.11] DM_VK_NATIVE_SHADOWAREA (1 on every class: exact): the shadow atlas pass by its pages (vkn_rpass.h "the area of an ATLAS pass")
        const char *se = getenv("DM_VK_NATIVE_SHADOWAREA");
        int sv = se && *se ? atoi(se) : etr_vkn_pol_defv(VKN_RB_SHADOWAREA, VKN_RP_SA_ON);
        if (sv < 0 || sv > VKN_RP_SA_VERIFY) sv = VKN_RP_SA_ON;
        vkn_rp_shadowarea_set(sv, 1ull << 20); etr_vkn_pol_notev(VKN_RB_SHADOWAREA, sv, se && *se);
        LOG("[vkn] passes [4.1 29.11]: DM_VK_NATIVE_SHADOWAREA=%d (%s)%s", sv, sv == VKN_RP_SA_ON ? "the shadow atlas pass takes the area of its pages: no history, a page outside the area splits the pass (not the whole atlas)"
            : sv == VKN_RP_SA_VERIFY ? "verify: 4.2's areas, the page rule counted alongside (shadow area/10s at PASSLOG >= 1)" : "off: 4.2's areas", vkn_rp_plan() == VKN_RP_PLAN_ON || !sv ? "" : " - acts only with DM_VK_NATIVE_PLAN=1");
    }
    { const char *ge = getenv("DM_VK_NATIVE_GHOST"); vkn_rp_ghost_set(ge && *ge ? atoi(ge) != 0 : 1);   // [ghost 27.11] (1: a remembered clear is never replaced by one that does not cover it)
      LOG("[vkn] passes [ghost 27.11]: DM_VK_NATIVE_GHOST=%d (%s)", vkn_rp_ghost(), vkn_rp_ghost() ? "a remembered clear that a later clear of the same target does not cover runs first, as the old path runs every clear"
                                                                                       : "off: a later clear REPLACES a remembered one (fast35)"); }
    if (etr_vkn_rtdump_install) etr_vkn_rtdump_install();   // [ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT
    g_lclr = etr_vkn_loadclr_install && etr_vkn_loadclr_target && etr_vkn_loadclr_install() > 0;   // [ghost6 29.11] DM_VK_NATIVE_LOADCLEAR
    { const char *fe = getenv("DM_VK_NATIVE_FBBREAK"); vkn_rp_fbbreak_set(fe && *fe ? atoi(fe) != 0 : 1);   // [ghost2 27.11]
      LOG("[vkn] passes [ghost2 27.11]: DM_VK_NATIVE_FBBREAK=%d (%s)", vkn_rp_fbbreak(), vkn_rp_fbbreak() ? "a draw reading a target its pass already wrote ends the pass first, as the old path's prepare_read"
                                                                                          : "off: such a read sees the target as of the pass begin (fast36)"); }
    { const char *fe = getenv("DM_VK_NATIVE_FBDEPTH"); vkn_rp_fbdepth_set(fe && *fe ? atoi(fe) != 0 : 1);   // [ghost5 28.11]
      LOG("[vkn] passes [ghost5 28.11]: DM_VK_NATIVE_FBDEPTH=%d (%s)", vkn_rp_fbdepth(), !vkn_rp_fbdepth() ? "off: a draw reading the depth of its own pass that the pass has not written reads it in place (fast38)"
          : vkn_rp_fbbreak() ? "a draw reading the depth of its own pass in place ends the pass first when the pass holds another draw; it reopens with LOAD"
                             : "set, but FBBREAK=0: no effect"); }
    { const char *de = getenv("DM_VK_NATIVE_DEPTH_GENERAL"); vkn_rp_depth_general_set(de && *de ? atoi(de) != 0 : 1);   // [ghostfix]
      LOG("[vkn] passes [ghostfix]: DM_VK_NATIVE_DEPTH_GENERAL=%d (%s)", vkn_rp_depth_general(),
          vkn_rp_depth_general() ? "depth images rest in GENERAL, depth subpass layout GENERAL, dep[0] includes FRAGMENT_SHADER/SHADER_READ"
                                 : "off: legacy SHADER_READ_ONLY / DEPTH_STENCIL_ATTACHMENT_OPTIMAL"); }
    { const char *re = getenv("DM_VK_NATIVE_RODEPTH"); vkn_rp_rodepth_set(re && *re ? atoi(re) : 1);   // [5.17 30.11] (vkn_rpass.h)
      LOG("[vkn] passes [5.17 30.11]: DM_VK_NATIVE_RODEPTH=%d (%s)", vkn_rp_rodepth(),
          vkn_rp_rodepth() == 2 ? "count only: FBDEPTH as it was; the census says how many in-place depth reads =1 would keep in their pass"
          : !vkn_rp_rodepth() ? "off: FBDEPTH (ghost5) as it was"
          : !vkn_rp_depth_general() ? "set, but DEPTH_GENERAL=0: no effect (an in-place read needs the GENERAL depth layout)"
          : vkn_rp_fbdepth() && vkn_rp_fbbreak() ? "a pass whose draws all say they write neither depth nor stencil keeps reading its depth in place (GENERAL: the feedback-loop layout, read-only); a writer after such a read ends the pass first"
          : "FBDEPTH / FBBREAK off: in-place reads are kept anyway; a writer after such a read ends the pass first"); }
    if (etr_vkn_fx_install) etr_vkn_fx_install();   // [5.8 2.12] DM_VK_NATIVE_FXPASS (after RODEPTH: the aspects of its rules)
    {   // [5.3а 30.11] DM_VK_NATIVE_ONCHIP (vkn_rpass.h "store part"): 1 (the table's default on every class) / 2 count only / 0 off
        const char *oe = getenv("DM_VK_NATIVE_ONCHIP");
        int ov = oe && *oe ? atoi(oe) : etr_vkn_pol_defv(VKN_RB_ONCHIP, VKN_RP_WS_ON);
        if (ov < 0 || ov > VKN_RP_WS_COUNT) ov = VKN_RP_WS_ON;
        const int have = &dm_vk_store_none ? dm_vk_store_none : 0;
        vkn_rp_wstore_set(ov, have > 0); etr_vkn_pol_notev(VKN_RB_ONCHIP, ov, oe && *oe);
        LOG("[vkn] passes [5.3а 30.11]: DM_VK_NATIVE_ONCHIP=%d (%s); STORE_OP_NONE on the device: %s%s", ov,
            ov == VKN_RP_WS_COUNT ? "count only: every attachment stored, the census says what =1 would not store"
            : !ov ? "off: every attachment stored (package 2.4)"
            : have > 0 ? "an attachment a pass never writes is not stored (predicted from its last instances, proven at every draw and clear: a write of it splits the pass first)"
                       : "set, but the device takes no STORE_OP_NONE: counted as =2",
            k_sn_name[have > 0 && have < 4 ? have : 0], vkn_rp_plan() ? "" : " (DM_VK_NATIVE_PLAN=0: no history - only clear-only passes)");
    }
    {   // [5.5f.9 2.12] DM_VK_NATIVE_FBCACHE (vkn_rpass.h): 1 a framebuffer per (render pass, views, size) per context, found again; 0 one a pass begin
        const char *fe = getenv("DM_VK_NATIVE_FBCACHE"); vkn_rp_fbcache_set(fe && *fe ? atoi(fe) != 0 : 1);
        LOG("[vkn] passes [5.5f.9 2.12]: DM_VK_NATIVE_FBCACHE=%d (%s)", vkn_rp_fbcache(), vkn_rp_fbcache() ? "a framebuffer per (render pass, views, size) in each context, "
            "found again at the next begins; kept while a recording in flight uses it, gone after 8 recordings unused" : "off: one framebuffer a pass begin, destroyed with its ring slot");
    }
    int bad = etr_vkn_native("nvnCommandBufferSetRenderTargets", (void *)n_setrt) | etr_vkn_native("nvnCommandBufferClearColor", (void *)n_clearc) |
              etr_vkn_native("nvnCommandBufferClearDepthStencil", (void *)n_cleards);
    g_on = 1;
    LOG("%s[vkn] passes (package 2.4): SetRenderTargets / ClearColor / ClearDepthStencil native; render pass objects, resting layouts, lazy begin, "
        "clears folded into load ops; DM_VK_NATIVE_PASSLOG=%d%s; [4.2] DM_VK_NATIVE_PLAN=%d (%s), _VP=%d", bad ? RED : "", g_log, g_log >= 2 ? " (+ the passes of one frame every k s)" : g_log ? " (census)" : " (off)",
        vkn_rp_plan(), vkn_rp_plan() == VKN_RP_PLAN_ON ? "render area by what the draws touch, proven at every draw" : vkn_rp_plan() == VKN_RP_PLAN_VERIFY ? "verify: whole targets, the prediction checked" : "off: whole targets", g_plan_vp);
    return bad ? -1 : 0;
}

// ---- frame end (every present): neighbouring contexts on the same targets; the PASSLOG=k frame dump ----
static uint64_t g_next_dump_ns; static int g_armed;
void etr_vkn_pass_frame_end(uint64_t frame) {
    if (!g_on) return;
    vkn_img_frame_set((uint32_t)frame);   // [pic29] the frame of the write stamps (hle_etr_vkn_stale.c)
    if (dm_texsum_frame) dm_texsum_frame(1, frame);   // [ghost5 28.11] DM_VK_NATIVE_TEXSUM
    if (etr_vkn_rtdump_frame) etr_vkn_rtdump_frame(frame);   // [ghost 27.11] the pictures of DM_VK_NATIVE_DRAWDUMP_RT
    if (etr_vkn_shc_frame_end) etr_vkn_shc_frame_end(frame);   // [4.6] the GPU-write registry's frame
    if (g_lclr && etr_vkn_loadclr_frame) etr_vkn_loadclr_frame(frame);   // [ghost6 29.11] a level load: the scene's targets cleared
    atomic_store(&c_frames, frame);
    if (!g_log) return;
    uint64_t prev = 0; uint32_t same = 0;
    for (int i = 0; i < CTX_N; i++) {
        vkn_rp_rec *p = etr_vkn_rec_rp(etr_vkn_rec_of(i)); if (!p) continue;
        const uint64_t f = vkn_rp_first_set(p), l = vkn_rp_last_set(p);
        if (!f) continue;   // no pass in this context: the neighbour is the next one with passes
        if (prev && prev == f) same++;
        prev = l;
    }
    atomic_fetch_add(&c_cross_same, same);
    if (g_log < 2) return;
    const uint64_t now = vkn_now_ns();
    if (g_armed) {
        vkn_rp_log lg[256]; const uint32_t n = vkn_rp_log_take(lg, 256);
        g_armed = 0; g_next_dump_ns = now + (uint64_t)g_log * 1000000000ull;
        LOG("[vkn] PASSLOG frame %llu: %u pass begins (target of package 4.2: <= %d; the PC build: 34)", (unsigned long long)frame, n, PASS_TARGET);
        for (uint32_t i = 0; i < n && i < 256; i++)
            LOG("[vkn] PASSLOG   #%u %s: %u colour (first fmt %d) + depth fmt %d, %ux%u, LOAD mask %#x, CLEAR mask %#x (bit 8 = depth), %s%u; area %d,%d %ux%u%s; ended by %s", i, lg[i].ctx < CTX_N ? k_ctx_name[lg[i].ctx] : "?",
                lg[i].ncolor, (int)lg[i].color0, (int)lg[i].depth, lg[i].w, lg[i].h, lg[i].loads, lg[i].clears, lg[i].draws == UINT32_MAX ? "clear-only" : "draws ", lg[i].draws == UINT32_MAX ? 0 : lg[i].draws,
                lg[i].area.offset.x, lg[i].area.offset.y, lg[i].area.extent.width, lg[i].area.extent.height, lg[i].grow ? " (grow reopen)" : "", lg[i].why < VKN_RP_WHY_N ? vkn_rp_why_name[lg[i].why] : "?");
    } else if (now >= g_next_dump_ns) { vkn_rp_log_arm(256); g_armed = 1; }
}
void etr_vkn_pass_census(void) {
    if (!g_on) return;
    if (etr_vkn_fx_census) etr_vkn_fx_census(atomic_load(&c_frames), k_ctx_name, CTX_N);   // [5.8 2.12] why passes end, by context and drawing key
    {   // [ghost 27.11] the census of replaced remembered clears (every 10 s while it grows; PASSLOG not needed)
        static uint64_t last; vkn_rp_stats gs; vkn_rp_stats_get(&gs);
        if (gs.clears_replaced != last) {
            LOG("%s[vkn] passes [ghost 27.11]: remembered clears met by a later clear of the same target that does not cover them %llu (+%llu in 10 s), run first %llu; "
                "DM_VK_NATIVE_GHOST=%d (0: they were lost - their texels kept the old picture)", vkn_rp_ghost() ? "" : RED, (unsigned long long)gs.clears_replaced,
                (unsigned long long)(gs.clears_replaced - last), (unsigned long long)gs.clears_replaced_run, vkn_rp_ghost());
            last = gs.clears_replaced;
        }
        static vkn_rp_stats pfc; static uint64_t pfcf;   // [5.5f.9 2.12] the framebuffers (every 10 s while passes begin; PASSLOG not needed)
        if (gs.begins != pfc.begins) {
            const uint64_t f = atomic_load(&c_frames), df = f > pfcf ? f - pfcf : 0; const double n = df ? (double)df : 1.0;
            LOG("%s[vkn] fbcache/10s [5.5f.9]: DM_VK_NATIVE_FBCACHE=%d; a frame: pass begins %.1f, framebuffers made %.2f, found again %.2f, destroyed by age %.2f; "
                "vkCreate / vkDestroyFramebuffer %.1f us a frame; alive %llu; refused %llu", gs.fb_fail != pfc.fb_fail ? RED : "", vkn_rp_fbcache(), (gs.begins - pfc.begins) / n,
                (gs.fb_made - pfc.fb_made) / n, (gs.fb_hits - pfc.fb_hits) / n, (gs.fb_evicted - pfc.fb_evicted) / n, (double)(gs.fb_ns - pfc.fb_ns) / 1000.0 / n,
                (unsigned long long)gs.fb_live, (unsigned long long)(gs.fb_fail - pfc.fb_fail));
            pfc = gs; pfcf = f;
        }
        static uint64_t lastfb;   // [ghost2 27.11]
        if (gs.fb_reads != lastfb) {
            LOG("%s[vkn] passes [ghost2 27.11]: draws reading a target of their own set %llu (+%llu in 10 s): in place (the pass had not written it) %llu, "
                "pass ended first %llu, read stale %llu; depth read in place -> pass ended first %llu [ghost5]; DM_VK_NATIVE_FBBREAK=%d FBDEPTH=%d", vkn_rp_fbbreak() || !gs.fb_stale ? "" : RED, (unsigned long long)gs.fb_reads,
                (unsigned long long)(gs.fb_reads - lastfb), (unsigned long long)gs.fb_in_place, (unsigned long long)gs.fb_breaks, (unsigned long long)gs.fb_stale,
                (unsigned long long)gs.fb_dep_breaks, vkn_rp_fbbreak(), vkn_rp_fbdepth());
            lastfb = gs.fb_reads;
        }
        static vkn_rp_stats pr; static uint64_t prf;   // [5.17 30.11] DM_VK_NATIVE_RODEPTH, a frame (every 10 s while draws say what they write)
        if (gs.ro_decl_w + gs.ro_decl_n + gs.ro_wr_left != pr.ro_decl_w + pr.ro_decl_n + pr.ro_wr_left) {
            const uint64_t f = atomic_load(&c_frames), df = f > prf ? f - prf : 0; const double n = df ? (double)df : 1.0, M = 1048576.0 * n;
            const uint64_t left = gs.ro_wr_left - pr.ro_wr_left;
            LOG("%s[vkn] passes [5.17 30.11]: DM_VK_NATIVE_RODEPTH=%d, a frame: depth reads in place kept in their pass %.2f (the reopens saved %.1f MB of the tile model), "
                "=2 would keep %.2f (%.1f MB); depth ends by FBDEPTH %.2f; a depth / stencil writer or a draw that did not say after an in-place depth read: ended the pass %.2f "
                "(of them loops - the draw samples the depth it writes %.2f), LEFT in it %.2f (a sampled depth written in the same subpass); draws said: write %.1f, neither %.1f, "
                "did not say %.1f", left && vkn_rp_rodepth_acts() ? RED : "", vkn_rp_rodepth(), (gs.ro_kept - pr.ro_kept) / n, (double)(gs.ro_saved_bytes - pr.ro_saved_bytes) / M,
                (gs.ro_would - pr.ro_would) / n, (double)(gs.ro_would_bytes - pr.ro_would_bytes) / M, (gs.fb_dep_breaks - pr.fb_dep_breaks) / n,
                (gs.ro_wr_ends - pr.ro_wr_ends) / n, (gs.ro_loops - pr.ro_loops) / n, left / n, (gs.ro_decl_w - pr.ro_decl_w) / n, (gs.ro_decl_n - pr.ro_decl_n) / n,
                (gs.ro_undecl - pr.ro_undecl) / n);
            pr = gs; prf = f;
        }
        static vkn_rp_stats pw; static uint64_t pwf;   // [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores, a frame (every 10 s while passes begin)
        if (vkn_rp_wstore() && gs.begins != pw.begins) {
            const uint64_t f = atomic_load(&c_frames), df = f > pwf ? f - pwf : 0; const double n = df ? (double)df : 1.0, M = 1048576.0 * n;
            const uint64_t late = gs.ws_late - pw.ws_late;
            LOG("%s[vkn] passes [5.3а 30.11]: DM_VK_NATIVE_ONCHIP=%d%s, a frame: pass pieces begun with STORE_OP_NONE %.2f of %.2f (attachments not stored: colour %.2f, "
                "depth / stencil %.2f), the tile model's stores saved %.1f MB; splits (a write of such an attachment) %.2f, back-off begins %.2f; =2 would: pieces %.2f, "
                "%.1f MB, splits %.2f; draws said their colour writes %.1f, did not %.1f; a depth write after \"neither\" %llu", late ? RED : "", vkn_rp_wstore(),
                vkn_rp_wstore_acts() ? "" : vkn_rp_wstore() == VKN_RP_WS_ON ? " (no STORE_OP_NONE on the device: counted)" : " (count only)",
                (gs.ws_pieces - pw.ws_pieces) / n, (gs.begins - pw.begins) / n, (gs.ws_none_col - pw.ws_none_col) / n, (gs.ws_none_ds - pw.ws_none_ds) / n,
                (double)(gs.ws_saved_bytes - pw.ws_saved_bytes) / M, (gs.ws_splits - pw.ws_splits) / n, (gs.ws_backoff - pw.ws_backoff) / n,
                (gs.ws_would_pieces - pw.ws_would_pieces) / n, (double)(gs.ws_would_bytes - pw.ws_would_bytes) / M, (gs.ws_would_splits - pw.ws_would_splits) / n,
                (gs.ws_cw_said - pw.ws_cw_said) / n, (gs.ws_cw_unsaid - pw.ws_cw_unsaid) / n, (unsigned long long)late);
            pw = gs; pwf = f;
        }
    }
    if (!g_log) return;
    static vkn_rp_stats p; static uint64_t pf, pcross;
    vkn_rp_stats s; vkn_rp_stats_get(&s);
    const uint64_t f = atomic_load(&c_frames), df = f - pf, cross = atomic_load(&c_cross_same);
    if (!df) return;
    const double n = (double)df;
    char ctxs[600]; int k = 0;
    for (int i = 0; i < CTX_N && k < (int)sizeof ctxs - 40; i++) k += snprintf(ctxs + k, sizeof ctxs - (size_t)k, "%s%s %.1f", i ? ", " : "", k_ctx_name[i], (s.begins_ctx[i] - p.begins_ctx[i]) / n);
    LOG("[vkn] passes/10s: %.1f begins a frame (package 4.2 target <= %d, PC 34, old path 73.6), %.1f draws inside; target sets %.1f; reopens of the same targets "
        "in a context %.1f; neighbouring contexts on the same targets %.1f; clears: folded %.1f, in a pass %.1f, image clears %.1f, clear-only passes %.1f, lost %.1f, "
        "flushed by an outside call %.1f; images entered rest %llu (zero-filled %llu); refused: no targets %llu, no view %llu, no memory %llu, size %llu, "
        "render pass %llu, framebuffer %llu; render passes %llu, framebuffers made %.1f; SetRenderTargets of no recorder %llu (textures without our image %llu); "
        "begins by context: %s", (s.begins - p.begins) / n, PASS_TARGET, (s.draws_inside - p.draws_inside) / n, (s.sets - p.sets) / n, (s.reopen_same - p.reopen_same) / n,
        (cross - pcross) / n, (s.clears_folded - p.clears_folded) / n, (s.clears_att - p.clears_att) / n, (s.clears_img - p.clears_img) / n,
        (s.clear_only_passes - p.clear_only_passes) / n, (s.clears_lost - p.clears_lost) / n, (s.clears_flushed_outside - p.clears_flushed_outside) / n,
        (unsigned long long)s.inits, (unsigned long long)s.zero_fills, (unsigned long long)(s.no_targets - p.no_targets), (unsigned long long)(s.no_view - p.no_view),
        (unsigned long long)(s.no_memory - p.no_memory), (unsigned long long)(s.size_mismatch - p.size_mismatch), (unsigned long long)(s.rp_fail - p.rp_fail),
        (unsigned long long)(s.fb_fail - p.fb_fail), (unsigned long long)s.rp_made, (s.fb_made - p.fb_made) / n, (unsigned long long)atomic_load(&c_rt_other),
        (unsigned long long)atomic_load(&c_rt_noimg), ctxs);
    {   // [4.2 27.11] why passes end, why the same set reopens, the plan, the tile-traffic model (MB a frame)
        char why[400], rew[400]; int a = 0, b = 0;
        for (int i = 0; i < VKN_RP_WHY_N; i++) {
            a += snprintf(why + a, sizeof why - (size_t)a, "%s%s %.1f", i ? ", " : "", vkn_rp_why_name[i], (s.ends_why[i] - p.ends_why[i]) / n);
            b += snprintf(rew + b, sizeof rew - (size_t)b, "%s%s %.1f", i ? ", " : "", vkn_rp_why_name[i], (s.reopen_why[i] - p.reopen_why[i]) / n);
        }
        const double M = 1048576.0 * n;
        LOG("[vkn] pass plan/10s [4.2]: DM_VK_NATIVE_PLAN=%d; ends by: %s; reopens of the same set after: %s; narrowed %.1f a frame (clear-only %.1f), grows %.1f, "
            "backing off %.1f; =2: would narrow %.1f, would grow %.1f, would save %.1f MB; model MB a frame: load %.1f + store %.1f (on whole targets %.1f + %.1f, saved %.1f)",
            vkn_rp_plan(), why, rew, (s.plan_narrowed - p.plan_narrowed) / n, (s.plan_clear_only_narrowed - p.plan_clear_only_narrowed) / n, (s.plan_grows - p.plan_grows) / n,
            (s.plan_backoff - p.plan_backoff) / n, (s.plan_would - p.plan_would) / n, (s.plan_would_grow - p.plan_would_grow) / n, (double)(s.model_would_saved - p.model_would_saved) / M,
            (double)(s.model_load - p.model_load) / M, (double)(s.model_store - p.model_store) / M, (double)(s.model_full_load - p.model_full_load) / M,
            (double)(s.model_full_store - p.model_full_store) / M,
            (double)((s.model_full_load - p.model_full_load) + (s.model_full_store - p.model_full_store) - (s.model_load - p.model_load) - (s.model_store - p.model_store)) / M);
    }
    if (s.sa_inst != p.sa_inst || vkn_rp_shadowarea()) {   // [4.1 29.11] the shadow atlas passes (MB a frame: the tile-traffic model, LOAD + STORE over the area)
        const double M = 1048576.0 * n; char last[640]; vkn_rp_sa_last(last, sizeof last);
        const int m = vkn_rp_shadowarea();
        LOG("[vkn] shadow area/10s [4.1]: DM_VK_NATIVE_SHADOWAREA=%d (PLAN=%d); atlas passes %.1f a frame, begins %.1f (splits %.1f, over the cap %.1f, on the whole atlas %.1f, with the "
            "shadow cache's hint %.1f); draws %.1f (no rectangle %.1f, the viewport would cut %.1f); model MB a frame: ran %.2f, %s %.2f, the whole atlas %.2f; last: %s",
            m, vkn_rp_plan(), (s.sa_inst - p.sa_inst) / n, (s.sa_begins - p.sa_begins) / n, (s.sa_splits - p.sa_splits) / n, (s.sa_split_cap - p.sa_split_cap) / n,
            (s.sa_whole - p.sa_whole) / n, (s.sa_hint - p.sa_hint) / n, (s.sa_draws - p.sa_draws) / n, (s.sa_draw_norect - p.sa_draw_norect) / n,
            (s.sa_draw_vp - p.sa_draw_vp) / n, (double)(s.sa_bytes - p.sa_bytes) / M, m == VKN_RP_SA_VERIFY ? "by pages (=1) would be" : "4.2's areas would be",
            (double)(s.sa_alt_bytes - p.sa_alt_bytes) / M, (double)(s.sa_full_bytes - p.sa_full_bytes) / M, last[0] ? last : "-");
    }
    p = s; pf = f; pcross = cross;
}
#endif
