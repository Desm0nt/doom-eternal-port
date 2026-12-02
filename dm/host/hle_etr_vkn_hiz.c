// [ETERNAL route B 5.4г 1.12] The two-phase pre-pass: which draw is phase 2, its world box, the view, the boundary at a loop call's end -
// see hle_etr_vkn_hiz.h (what, why exact, the switches) and dm/gfx/vkn/vkn_hiz.h (the GPU side).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_hiz.h"
#include "../gfx/vkn/vkn_mt.h"
#include "../gfx/vkn/vkn_vis.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_heap.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_pc16.h"
#include "hle_etr_vkn_policy.h"
#include "hle_etr_vkn_pre2.h"
#include "hle_etr_vkn_hiz.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
#pragma weak etr_vkn_rec_cur
#pragma weak etr_vkn_rec_ctx_index
#pragma weak etr_vkn_rec_rp
#pragma weak etr_vkn_rec_outside_pass
#pragma weak etr_vkn_rec_inside_pass_rect
#pragma weak etr_vkn_pre2_flush
#pragma weak etr_vkn_pre2_hz_pending
#pragma weak etr_vkn_pre2_hz_emit
#pragma weak etr_vkn_pre2_min_mode
void etr_vkn_draw_forget_binds(int ctx) __attribute__((weak));      // hle_etr_vkn_draw.c: the next draw binds everything again
void etr_vkn_comp_new_recording(int ctx) __attribute__((weak));     // hle_etr_vkn_comp.c: its cache of the compute binds
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
extern int dm_vk_indirect_count __attribute__((weak));              // android/vulkan_present.cpp: VK_KHR_draw_indirect_count enabled

enum { CTX_N = ETR_CTX_REC, VCTX_N = ETR_CTX_ALL, ENT_N = 1 << 16, SURF_N = 1 << 18, FB_MAX = 1 << 16,
       V_OFF = 0x2d0, V_WORLD = 0x30, V_LIST = 0x250, V_MVP = 0x13c,                     // the frontend view (0x32829c0: base + 0x695040 = arg[1] + 0x2d0)
       W_ENT_BOX = 0x30, W_ENT_FLAGS = 0xa8, W_ENT_XF = 0x108, W_SURF_BOX = 0x2438 };    // the render world's tables (0x33223f0 / 0x331f420)
static int g_inst, g_mode, g_min = 32, g_spot;
static _Atomic int g_off;   // the test turned off at run time (a BAD of a spot check)
int etr_vkn_hiz_mode(void) { return g_inst && !atomic_load_explicit(&g_off, RLX) ? g_mode : 0; }

// ---------------------------------------------------------------- statistics
enum { C_LOOPS, C_NOVIEW, C_SURF, C_P2, C_P1_SEEN, C_P1_NEW, C_P1_NOSTAMP, C_SKIN, C_MOVED, C_BADBOX, C_BND, C_BND_FEW, C_BND_NOVIEW, C_BND_NODEPTH,
       C_BND_REFUSED, C_BND_DRAWS, C_VPDIFF, C_FB_READ, C_FB_VIS, C_FB_HID, C_FB_STALE, C_SPOT, C_RUNS, C_BND_CONV, C_FIT_REV, C_N };
static const char *const k_cn[C_N] = {"loops", "noview", "surf", "p2", "p1_seen", "p1_new", "p1_nostamp", "skin", "moved", "badbox", "bnd", "bnd_few", "bnd_noview", "bnd_nodepth",
                                      "bnd_refused", "bnd_draws", "vpdiff", "fb_read", "fb_vis", "fb_hid", "fb_stale", "spot", "runs", "bnd_conv", "fit_rev"};
static _Atomic uint64_t g_cn[C_N];
_Static_assert(C_BADBOX < 16, "the loop's per-draw counters (hz_tls.cn)");
static inline void CN(int k, uint64_t v) { atomic_fetch_add_explicit(&g_cn[k], v, RLX); }
uint64_t etr_vkn_hiz_stat(const char *n) {
    for (int k = 0; k < C_N; k++) if (!strcmp(n, k_cn[k])) return atomic_load(&g_cn[k]);
    vkn_hiz_stats s; vkn_hiz_stats_get(&s);
    if (!strcmp(n, "gpu_tested")) return s.gpu[0];
    if (!strcmp(n, "gpu_hidden")) return s.gpu[1];
    if (!strcmp(n, "gpu_bad")) return s.gpu[4];
    if (!strcmp(n, "boundaries")) return s.boundaries;
    if (!strcmp(n, "a_recs")) return s.a_recs;   // [5.4д 2.12] the audit
    if (!strcmp(n, "a_cmds")) return s.a_cmds;
    if (!strcmp(n, "a_vis")) return s.a_vis;
    if (!strcmp(n, "a_hid")) return s.a_hid;
    if (!strcmp(n, "a_lost")) return s.a_lost;
    if (!strcmp(n, "a_bad")) return s.a_cnt_bad + s.a_out_bad;
    if (!strcmp(n, "cmds")) return s.cmds;
    return 0;
}

// ---------------------------------------------------------------- the loop's thread state (one TLS block: a dlopen'ed library's __thread is a call)
typedef struct {
    const uint8_t *L; int vok, in_loop, surf, w; float m[16];
    uint32_t lo, idx; uint64_t r1;
    uint32_t bidx; uint64_t bframe; int bwhy; float box[6];   // the last surface's box (a W_Draw_C draws its pieces with the same one)
    uint32_t cn[16];   // the per-draw counters of this thread's loop call (C_SURF .. C_BADBOX), added up at its end (no shared atomics a draw)
} hz_tls;
static __thread hz_tls t_hz;
static int g_tview; static float g_tm[16];   // host tests: a view without the engine's view struct

static inline uint64_t U64(const void *p, size_t o) { uint64_t v; memcpy(&v, (const uint8_t *)p + o, 8); return v; }
static inline const uint8_t *PTR(const void *p, size_t o) { return (const uint8_t *)(uintptr_t)U64(p, o); }
static uint64_t g_tframe;   // host tests: the frame (0 = the presents)
static inline uint64_t frame_now(void) { return g_tframe ? g_tframe : etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0; }

void etr_vkn_hiz_loop_begin(const uint8_t *arg, int w) {
    hz_tls *t = &t_hz;
    t->in_loop = 0; t->vok = 0; t->surf = 0;
    if (!etr_vkn_hiz_mode() || !arg) return;
    t->in_loop = 1; t->w = w; t->L = PTR(arg, 0x18); t->bframe = ~0ull;
    CN(C_LOOPS, 1);
    if (g_tview) { memcpy(t->m, g_tm, sizeof t->m); t->vok = 1; return; }
    // the frontend view of this backend view: arg[1] + 0x2d0 (0x32829c0 fills it), checked by its world and its list
    const uint8_t *a1 = PTR(arg, 8);
    const uint8_t *V = a1 ? a1 + V_OFF : NULL;
    if (!V || U64(V, V_WORLD) != U64(arg, 0x18) || U64(V, V_LIST) != U64(arg, 0x68)) { CN(C_NOVIEW, 1); return; }
    memcpy(t->m, V + V_MVP, sizeof t->m);
    int ok = 1; for (int k = 0; k < 16; k++) if (!isfinite(t->m[k])) ok = 0;
    if (ok && t->m[12] == 0.0f && t->m[13] == 0.0f && t->m[14] == 0.0f && t->m[15] == 0.0f) ok = 0;   // (no w row)
    if (!ok) { CN(C_NOVIEW, 1); return; }
    t->vok = 1;
}
void etr_vkn_hiz_surf(uint32_t lo, uint32_t idx, uint64_t r1) { hz_tls *t = &t_hz; if (!t->in_loop) return; t->surf = 1; t->lo = lo; t->idx = idx & (SURF_N - 1); t->r1 = r1; }
void etr_vkn_hiz_surf_end(void) { t_hz.surf = 0; }

// ---------------------------------------------------------------- the box
// An entity is "still" when its transform and world box are the same as in the last 2 frames: a hash a frame (the first surface of the
// entity in a frame pays it; racing threads only make it look moved for longer)
typedef struct { _Atomic uint64_t h; _Atomic uint32_t chg, seen; } ent_t;
static ent_t *g_ent;
static int still(const uint8_t *L, uint32_t lo, uint64_t now) {
    if (!g_ent || lo >= ENT_N) return 0;
    ent_t *e = &g_ent[lo];
    const uint32_t f = (uint32_t)now + 1;
    if (atomic_load_explicit(&e->seen, memory_order_acquire) != f) {
        uint8_t b[84]; memcpy(b, PTR(L, W_ENT_XF) + 0x3c * (size_t)lo, 60); memcpy(b + 60, PTR(L, W_ENT_BOX) + 0x18 * (size_t)lo, 24);
        uint64_t h = 0xcbf29ce484222325ull; for (int i = 0; i < 84; i++) h = (h ^ b[i]) * 0x100000001b3ull;
        if (h != atomic_load_explicit(&e->h, RLX)) { atomic_store_explicit(&e->chg, f, RLX); atomic_store_explicit(&e->h, h, RLX); }
        atomic_store_explicit(&e->seen, f, memory_order_release);
    }
    const uint32_t c = atomic_load_explicit(&e->chg, RLX);
    return c && f - c >= 2;
}
int etr_vkn_hiz_box_of(const uint8_t *L, uint32_t lo, uint32_t idx, uint64_t r1, float box[6]) {
    if (r1 >> 30 & 1) return ETR_HIZ_B_SKIN;   // (joints: the vertices move inside the frame)
    if (!still(L, lo, frame_now())) return ETR_HIZ_B_MOVED;
    const uint64_t fl = U64(PTR(L, W_ENT_FLAGS), 8 * (size_t)lo);
    float b[6];
    if (fl & 0x11) memcpy(b, PTR(L, W_ENT_BOX) + 0x18 * (size_t)lo, 24);   // (the frontend tests no surface of such an entity: its world box)
    else {   // the surface's local box through the entity's transform (0x331f420: centre / extents x scale, the 3x3 axes, + origin)
        float s[6], x[15];
        memcpy(s, PTR(L, W_SURF_BOX) + 0x18 * (size_t)idx, 24); memcpy(x, PTR(L, W_ENT_XF) + 0x3c * (size_t)lo, 60);
        const float c[3] = {(s[0] + s[3]) * x[12] * 0.5f, (s[1] + s[4]) * x[13] * 0.5f, (s[2] + s[5]) * x[14] * 0.5f};
        const float e[3] = {s[3] * x[12] - c[0], s[4] * x[13] - c[1], s[5] * x[14] - c[2]};
        for (int a = 0; a < 3; a++) {
            const float wc = c[0] * x[3 + a] + c[1] * x[6 + a] + c[2] * x[9 + a] + x[a];
            const float we = fabsf(e[0] * x[3 + a]) + fabsf(e[1] * x[6 + a]) + fabsf(e[2] * x[9 + a]);
            b[a] = wc - we; b[3 + a] = wc + we;
        }
    }
    for (int k = 0; k < 6; k++) if (!isfinite(b[k]) || fabsf(b[k]) > 1.0e7f) return ETR_HIZ_B_BAD;
    for (int a = 0; a < 3; a++) if (!(b[a] <= b[3 + a])) return ETR_HIZ_B_BAD;
    for (int a = 0; a < 3; a++) { const float pad = 1.0e-4f * (fabsf(b[a]) + fabsf(b[3 + a])) + 1.0e-3f; b[a] -= pad; b[3 + a] += pad; }   // (the float rounding of the transform)
    memcpy(box, b, sizeof b);
    return ETR_HIZ_B_OK;
}

// ---------------------------------------------------------------- the predictor: the last verdict of each world surface's "в" flag
static _Atomic uint8_t *g_hist;   // 0 unknown, 1 seen, 2 hidden
typedef struct { uint32_t *v; uint32_t n, cap; } fbl;   // (idx, stamp) pairs of a recording, read at the slot's next begin
typedef struct { void *h; fbl fb[VKN_MT_RING]; uint32_t slot; uint64_t serial; VkCommandBuffer cb; } __attribute__((aligned(64))) vrec;
static vrec g_v[VCTX_N];
static _Atomic int g_cur[CTX_N];   // the visibility context a recorder's draws go to now (a P3 tail has its own)
static vrec *vr_of(int ctx) { if (ctx < 0 || ctx >= CTX_N) return NULL; const int vi = atomic_load_explicit(&g_cur[ctx], RLX); return vi >= 0 && vi < VCTX_N ? &g_v[vi] : NULL; }
static void fb_note(int ctx, uint32_t idx, uint32_t stamp) {
    vrec *v = vr_of(ctx); if (!v) return;
    fbl *f = &v->fb[v->slot];
    if (f->n >= f->cap) {
        if (f->cap >= FB_MAX) return;
        const uint32_t c = f->cap ? 2 * f->cap : 4096; uint32_t *nv = realloc(f->v, 8ull * c);
        if (!nv) return;
        f->v = nv; f->cap = c;
    }
    f->v[2 * f->n] = idx; f->v[2 * f->n + 1] = stamp; f->n++;
}
static void fb_read(fbl *f) {
    const uint32_t *flag = vkn_vis_test_buf("flag");
    if (!flag || !g_hist) { f->n = 0; return; }
    uint64_t vis = 0, hid = 0;
    for (uint32_t i = 0; i < f->n; i++) {
        const uint32_t idx = f->v[2 * i], s = f->v[2 * i + 1];
        const int seen = __atomic_load_n(&flag[s & (VKN_VIS_RING - 1)], __ATOMIC_RELAXED) == s;
        atomic_store_explicit(&g_hist[idx & (SURF_N - 1)], seen ? 1 : 2, RLX);
        if (seen) vis++; else hid++;
    }
    CN(C_FB_READ, f->n); CN(C_FB_VIS, vis); CN(C_FB_HID, hid);
    f->n = 0;
}

// ---------------------------------------------------------------- a held MIN / MAX draw (hle_etr_vkn_pre2.c)
int etr_vkn_hiz_take(int ctx, const etr_vkn_pkt *p, etr_vkn_hzd *hz) {
    hz_tls *t = &t_hz;
    if (!t->surf || !t->in_loop || !p || !hz || !etr_vkn_hiz_mode()) return 0;
    t->cn[C_SURF]++;
    uint32_t stamp = 0;
    if (p->wpl && p->has_pc) memcpy(&stamp, p->pc + ETR_PC16_FS_OFF, 4);   // (the writer's stamp: push constants, VIS_WPC=1)
    if (!stamp) { t->cn[C_P1_NOSTAMP]++; return 0; }
    fb_note(ctx, t->idx, stamp);
    const uint8_t h = g_hist ? atomic_load_explicit(&g_hist[t->idx], RLX) : 0;
    if (h != 2) { t->cn[h ? C_P1_SEEN : C_P1_NEW]++; return 0; }
    if (!t->vok) return 0;
    const uint64_t now = frame_now();
    if (t->bidx != t->idx || t->bframe != now) { t->bidx = t->idx; t->bframe = now; t->bwhy = etr_vkn_hiz_box_of(t->L, t->lo, t->idx, t->r1, t->box); }
    if (t->bwhy != ETR_HIZ_B_OK) { t->cn[t->bwhy == ETR_HIZ_B_SKIN ? C_SKIN : t->bwhy == ETR_HIZ_B_MOVED ? C_MOVED : C_BADBOX]++; return 0; }
    memcpy(hz->box, t->box, sizeof hz->box); hz->stamp = stamp; hz->flags = VKN_HIZ_F_BOX;
    t->cn[C_P2]++;
    return 1;
}

// ---------------------------------------------------------------- the boundary
static _Atomic int g_hold[CTX_N];
static float g_bvp[CTX_N][6];   // the boundary's viewport (its owner thread only)
int etr_vkn_hiz_holding(int ctx) { return ctx >= 0 && ctx < CTX_N && atomic_load_explicit(&g_hold[ctx], RLX); }
static vkn_hiz_rec *hrec(int ctx) { vrec *v = vr_of(ctx); return v ? (vkn_hiz_rec *)v->h : NULL; }
static uint64_t g_recn[VCTX_N];   // recordings begun (the spot check)
void etr_vkn_hiz_loop_end(uint8_t *ctx) {
    hz_tls *t = &t_hz;
    const int was = t->in_loop; t->in_loop = 0; t->surf = 0;
    for (int k = C_SURF; k <= C_BADBOX; k++) if (t->cn[k]) { CN(k, t->cn[k]); t->cn[k] = 0; }
    if (!was || !ctx || !etr_vkn_rec_cur) return;
    etr_vkn_rec *r = etr_vkn_rec_cur((void *)(uintptr_t)U64(ctx, 0x6c8));
    const int i = r && etr_vkn_rec_ctx_index ? etr_vkn_rec_ctx_index(r) : -1;
    if (i < 0 || i >= CTX_N || !etr_vkn_pre2_flush || !etr_vkn_pre2_hz_pending || !etr_vkn_pre2_hz_emit) return;
    etr_vkn_pre2_flush(i, ETR_PRE2_W_HIZ);   // phase 1 recorded, phase 2 kept
    VkCommandBuffer cb = VK_NULL_HANDLE; int cls = 0; etr_vkn_dynv dv;
    const uint32_t n = etr_vkn_pre2_hz_pending(i, &cb, &cls, &dv);
    if (!n) return;
    vkn_hiz_rec *h = hrec(i);
    vkn_rp_rec *rp = etr_vkn_rec_rp ? etr_vkn_rec_rp(r) : NULL;
    if (n < (uint32_t)g_min || !t->vok || !h || !rp) { CN(n < (uint32_t)g_min ? C_BND_FEW : C_BND_NOVIEW, 1); etr_vkn_pre2_hz_emit(i, 0); return; }
    // the depth of the current targets, sampled single-sample in its resting layout
    uint32_t nc = 0; vkn_rp_att col[VKN_RP_COLORS], dep; int has = 0;
    VkImageView view = VK_NULL_HANDLE; uint32_t dw = 0, dh = 0; VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
    if (!vkn_rp_cur(rp, &nc, col, &dep, &has) && has && dep.img && dep.img->img && dep.img->d.samples == VK_SAMPLE_COUNT_1_BIT && (dep.img->d.usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
        dep.level < dep.img->d.levels && dep.layer < dep.img->d.layers) {
        vkn_view_desc vd; memset(&vd, 0, sizeof vd);
        vd.type = VK_IMAGE_VIEW_TYPE_2D; vd.format = dep.img->d.format; vd.base_level = dep.level; vd.levels = 1; vd.base_layer = dep.layer; vd.layers = 1;
        vd.swz = (VkComponentMapping){VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
        vd.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        view = vkn_img_view(dep.img, &vd);
        dw = dep.img->d.w >> dep.level; dh = dep.img->d.h >> dep.level; if (!dw) dw = 1; if (!dh) dh = 1;
        lay = vkn_rp_rest(dep.img);
    }
    if (!view) { CN(C_BND_NODEPTH, 1); etr_vkn_pre2_hz_emit(i, 0); return; }
    vkn_hiz_view v; memset(&v, 0, sizeof v);
    memcpy(v.m, t->m, sizeof v.m);
    v.vp[0] = dv.vp.x; v.vp[1] = dv.vp.y; v.vp[2] = dv.vp.width; v.vp[3] = dv.vp.height; v.dr[0] = dv.vp.minDepth; v.dr[1] = dv.vp.maxDepth;
    v.flip = cls == ETR_SORT_C_MIN;   // (LESS: the farthest depth is the largest)
    v.pctx = i;   // [Р14] (the profiler's compute group of the boundary)
    // [Р14 2.12] the frontend's matrix is a FORWARD one (near 0), the pre-pass buffer REVERSE (GREATER): s65 hid 0 of 2650 a frame - the
    // box's depth into the buffer's convention (vkn_hiz_view_fit: d = K / w, an upper bound), or no boundary when it cannot be told
    const float z0[4] = {v.m[8], v.m[9], v.m[10], v.m[11]};
    double fa = 0, fb = 0; const int fit = vkn_hiz_view_fit(&v, &fa, &fb);
    { static _Atomic int told; if (!atomic_exchange_explicit(&told, 1, RLX))   // [5.4д 2.12] once: what the test works with (HIDDEN 0 on fast63 - the conventions)
        LOG("[vkn] pre2 hiz [5.4д]: the first boundary: view rows z (%g %g %g %g) w (%g %g %g %g); viewport %g %g %g %g, depth %g..%g; class %s (flip %d); depth %ux%u format %d; "
            "[Р14] z = %.7g w %+.7g: a %s matrix (depth 0 at w %.6g, 1 at w %.6g) -> %s (the test's z row now %g %g %g %g)",
            z0[0], z0[1], z0[2], z0[3], v.m[12], v.m[13], v.m[14], v.m[15], v.vp[0], v.vp[1], v.vp[2], v.vp[3], v.dr[0], v.dr[1], cls == ETR_SORT_C_MIN ? "MIN (LESS)" : "MAX (GREATER)",
            v.flip, dw, dh, (int)dep.img->d.format, fa, fb, fb < 0 ? "FORWARD (d = A + B / w rises with the depth)" : "REVERSE (d falls with the depth)",
            fa != 0.0 ? -fb / fa : INFINITY, fa != 1.0 ? fb / (1.0 - fa) : INFINITY,
            fit == VKN_HIZ_FIT_SAME ? "the buffer's convention: kept" : fit == VKN_HIZ_FIT_REV ? "REMAPPED to the reverse buffer: d = K / w (K = -B (1 + rel))" : RED "convention unknown: no boundary",
            v.m[8], v.m[9], v.m[10], v.m[11]); }
    if (fit == VKN_HIZ_FIT_NO) { CN(C_BND_CONV, 1); etr_vkn_pre2_hz_emit(i, 0); return; }
    if (fit == VKN_HIZ_FIT_REV) CN(C_FIT_REV, 1);
    const int vi = atomic_load_explicit(&g_cur[i], RLX);
    v.verify = g_mode == VKN_HIZ_VERIFY || (g_spot > 0 && vi >= 0 && vi < VCTX_N && g_recn[vi] % (uint64_t)g_spot == (uint64_t)(g_spot - 1));
    if (v.verify && g_mode != VKN_HIZ_VERIFY) CN(C_SPOT, 1);
    memcpy(g_bvp[i], v.vp, 16); memcpy(g_bvp[i] + 4, v.dr, 8);
    atomic_store_explicit(&g_hold[i], 1, RLX);
    etr_vkn_rec_outside_pass(r);   // (the flush hook: the held lists - none; the phase-2 list stays)
    const int rc = vkn_hiz_boundary(h, view, lay, dw, dh, &v);
    if (etr_vkn_draw_forget_binds) etr_vkn_draw_forget_binds(i);   // (the compute bound its own; the next graphics draw binds everything)
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(i);
    vkn_rp_draw_ds(rp, 1);
    if (!etr_vkn_rec_inside_pass_rect || etr_vkn_rec_inside_pass_rect(r, NULL)) {   // (no pass: dropped, as the draw path drops a draw without its pass)
        atomic_store_explicit(&g_hold[i], 0, RLX);
        if (!rc) vkn_hiz_boundary_done(h);
        CN(C_BND_REFUSED, 1);
        etr_vkn_pre2_hz_emit(i, -1);
        return;
    }
    atomic_store_explicit(&g_hold[i], 0, RLX);
    if (rc) CN(C_BND_REFUSED, 1); else { CN(C_BND, 1); CN(C_BND_DRAWS, n); }
    etr_vkn_pre2_hz_emit(i, rc == 0);
    if (!rc) vkn_hiz_boundary_done(h);
    vkn_rp_note_depth_write(rp);
}
int etr_vkn_hiz_cmd_take(int ctx, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first) {
    vkn_hiz_rec *h = hrec(ctx);
    return h && vkn_hiz_open(h) ? vkn_hiz_take(h, n, buf, off, cmd, first) : -1;
}
void etr_vkn_hiz_cmd_box(int ctx, uint32_t rec, const etr_vkn_pkt *p, const etr_vkn_hzd *hz) {
    vkn_hiz_rec *h = hrec(ctx);
    if (!h || !hz) return;
    uint32_t fl = hz->flags;
    if (p && ctx >= 0 && ctx < CTX_N) {   // (the boundary's viewport maps every box: a draw on another one is not tested)
        const float d[6] = {p->dv.vp.x, p->dv.vp.y, p->dv.vp.width, p->dv.vp.height, p->dv.vp.minDepth, p->dv.vp.maxDepth};
        if (memcmp(d, g_bvp[ctx], sizeof d)) { fl &= ~(uint32_t)VKN_HIZ_F_BOX; CN(C_VPDIFF, 1); }
    }
    vkn_hiz_box(h, rec, fl & VKN_HIZ_F_BOX ? hz->box : NULL, hz->stamp, fl);
}
int etr_vkn_hiz_run(int ctx, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n) {
    vkn_hiz_rec *h = hrec(ctx);
    if (!h) return -1;
    const int r = vkn_hiz_draw_run(h, cb, buf, off, n);
    if (!r) CN(C_RUNS, 1);
    return r;
}

// ---------------------------------------------------------------- recordings
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static void decide(void);
void etr_vkn_hiz_rec_begin(int ctx, int vi, VkCommandBuffer cb, uint32_t slot, uint64_t serial) {
    if (!g_inst || !g_mode) return;
    decide();
    if (!g_mode || ctx < 0 || ctx >= CTX_N || vi < 0 || vi >= VCTX_N) return;
    vrec *v = &g_v[vi];
    atomic_store_explicit(&g_cur[ctx], vi, RLX);
    if (v->h && v->serial == serial && v->cb == cb) { vkn_hiz_rec_resume((vkn_hiz_rec *)v->h, cb); return; }   // (a refused P3 split: the same recording goes on)
    if (!v->h) { pthread_mutex_lock(&g_mu); if (!v->h) v->h = vkn_hiz_rec_new((uint32_t)vi); pthread_mutex_unlock(&g_mu); if (!v->h) return; }
    v->slot = slot < VKN_MT_RING ? slot : 0; v->serial = serial; v->cb = cb; g_recn[vi]++;
    fb_read(&v->fb[v->slot]);   // (the GPU finished this slot's last recording: its flags are final)
    vkn_hiz_rec_begin((vkn_hiz_rec *)v->h, cb, v->slot);
}
void etr_vkn_hiz_rec_end(int ctx) {
    vrec *v = vr_of(ctx);
    if (!g_inst || !g_mode || !v || !v->h) return;
    if (vkn_hiz_rec_end((vkn_hiz_rec *)v->h) && etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(ctx);
}

// ---------------------------------------------------------------- install / census
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
static void tables(void) {
    if (!g_ent) g_ent = calloc(ENT_N, sizeof *g_ent);
    if (!g_hist) g_hist = calloc(SURF_N, sizeof *g_hist);
}
// read at install; the device facts (the class, VK_KHR_draw_indirect_count) at the first recording (decide: the device exists then)
static int g_env = -1, g_decided;
void etr_vkn_hiz_install(void) {
    if (g_inst || etr_vkn_mode() != VKN_NATIVE) return;
    g_env = env_int("DM_VK_NATIVE_PRE2_HIZ", -1); if (g_env > 2) g_env = 1;
    g_mode = g_env >= 0 ? g_env : 1;   // [2.12 s66] default 1: R14 fix - 49 % of phase 2 hidden, lost 0, BAD 0, GPU -0.42 ms (fast63 flicker = Р2, fixed in 5.4д)
    g_min = env_int("DM_VK_NATIVE_PRE2_HIZ_MIN", 32); if (g_min < 1) g_min = 1;
    g_spot = env_int("DM_VK_NATIVE_PRE2_HIZ_SPOT", 0); if (g_spot < 0) g_spot = 0;
    { const int a = env_int("DM_VK_NATIVE_PRE2_HIZ_AUDIT", 8); vkn_hiz_audit_set(a > 0 ? (uint32_t)a : 0); }   // [5.4д 2.12] every n-th recording of a slot audited (0 = none)
    if (g_mode && etr_vkn_pre2_min_mode && !etr_vkn_pre2_min_mode()) { LOG("[vkn] pre2 hiz (5.4г): DM_VK_NATIVE_PRE2_MIN=0 - the two-phase pre-pass needs the held pre-pass: off"); g_mode = 0; }
    if (g_mode) { tables(); if (!g_ent || !g_hist) g_mode = 0; }
    g_inst = 1;
}
static void decide(void) {
    if (__atomic_load_n(&g_decided, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_mu);
    if (!g_decided) {
        const etr_vkn_pol *pi = etr_vkn_pol_info ? etr_vkn_pol_info() : NULL;
        const int tile = pi && pi->resolved && vkn_policy_tile_pass(pi->family, pi->driver);
        if (g_env < 0 && tile) g_mode = 0;
        const int ext = &dm_vk_indirect_count && dm_vk_indirect_count > 0;
        vkn_hiz_config(g_mode, ext);
        static const char *const k_m[3] = {"off (the pre-pass in one phase, as 5.4в)", "the two-phase pre-pass: draws hidden last time tested against the depth pyramid of the others",
                                           "verify (phase 2 drawn whole; the test's verdicts checked against the \"в\" flags: BAD must be 0)"};
        LOG("[vkn] pre2 hiz (5.4г): DM_VK_NATIVE_PRE2_HIZ=%d = %s%s; a boundary from %d phase-2 draws (DM_VK_NATIVE_PRE2_HIZ_MIN); spot check every %d recordings "
            "(DM_VK_NATIVE_PRE2_HIZ_SPOT, 0 = none); compaction %s", g_mode, k_m[g_mode], g_env >= 0 ? " (env)" : tile ? " (a tile GPU: off by default)" : "", g_min, g_spot,
            ext ? "vkCmdDrawIndexedIndirectCountKHR" : "none (no VK_KHR_draw_indirect_count: hidden commands drawn with instanceCount 0)");
        __atomic_store_n(&g_decided, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_mu);
}
void etr_vkn_hiz_census(void) {
    if (!g_inst || !g_mode) return;
    static uint64_t last[C_N], pf; static uint32_t lgpu[VKN_HIZ_ST]; static uint64_t lb;
    uint64_t d[C_N];
    for (int k = 0; k < C_N; k++) { const uint64_t v = atomic_load(&g_cn[k]); d[k] = v - last[k]; last[k] = v; }
    vkn_hiz_stats s; vkn_hiz_stats_get(&s);
    uint32_t g[VKN_HIZ_ST]; for (int k = 0; k < VKN_HIZ_ST; k++) { g[k] = s.gpu[k] - lgpu[k]; lgpu[k] = s.gpu[k]; }
    const uint64_t f = frame_now(), df = f > pf ? f - pf : 0; pf = f;
    const uint64_t db = s.boundaries - lb; lb = s.boundaries;
    if (!d[C_LOOPS] && !d[C_SURF]) return;
    const double fr = df ? (double)df : 1.0;
    if (s.gpu[4] && !atomic_exchange(&g_off, 1)) {
        LOG(RED "[vkn] pre2 hiz [5.4г]: the check found %u phase-2 draws the test called hidden whose \"в\" flag was set (first entries %u %u %u %u): the test is OFF for the rest of the run",
            s.gpu[4], s.gpu[5], s.gpu[6], s.gpu[7], s.gpu[8]);
    }
    LOG("%s[vkn] pre2 hiz/10s [5.4г] (HIZ=%d, MIN=%d, SPOT=%d%s): loop calls %.1f a frame (view not found %.1f); held pre-pass surface draws %.1f: phase 2 %.1f, phase 1 - seen last time %.1f, "
        "unknown %.1f, no stamp %.1f; not tested: skinned %.1f, moved %.1f, bad box %.1f; boundaries %.1f a frame (%.1f phase-2 draws a boundary; not made: too few %.1f, no view %.1f, "
        "no depth %.1f, refused %.1f), runs through the region %.1f, another viewport %.1f; GPU: tested %.1f a frame, HIDDEN %.1f (%.1f %%), seen for a corner behind / past "
        "the planes %.1f, too big %.1f; [check] checked %u, hidden %u, BAD %u (spot recordings %llu); predictor: verdicts read %.1f a frame (seen %.1f %%)",
        s.gpu[4] ? RED : "", g_mode, g_min, g_spot, atomic_load(&g_off) ? ", OFF" : "", (double)d[C_LOOPS] / fr, (double)d[C_NOVIEW] / fr, (double)d[C_SURF] / fr,
        (double)d[C_P2] / fr, (double)d[C_P1_SEEN] / fr, (double)d[C_P1_NEW] / fr, (double)d[C_P1_NOSTAMP] / fr, (double)d[C_SKIN] / fr, (double)d[C_MOVED] / fr,
        (double)d[C_BADBOX] / fr, (double)db / fr, d[C_BND] ? (double)d[C_BND_DRAWS] / (double)d[C_BND] : 0.0, (double)d[C_BND_FEW] / fr, (double)d[C_BND_NOVIEW] / fr,
        (double)d[C_BND_NODEPTH] / fr, (double)d[C_BND_REFUSED] / fr, (double)d[C_RUNS] / fr, (double)d[C_VPDIFF] / fr, (double)g[0] / fr, (double)g[1] / fr,
        g[0] ? 100.0 * (double)g[1] / (double)g[0] : 0.0, (double)g[13] / fr, (double)g[14] / fr, g[2], g[3], g[4], (unsigned long long)atomic_load(&g_cn[C_SPOT]),
        (double)d[C_FB_READ] / fr, d[C_FB_READ] ? 100.0 * (double)d[C_FB_VIS] / (double)d[C_FB_READ] : 0.0);
    // [Р14 2.12] the conventions: boundaries whose matrix was remapped (forward matrix, reverse buffer) / not made (convention unknown); how
    // far behind the pyramid the hidden boxes are (q = the tile's farthest d' / the box's nearest d': what a larger margin K would keep); the
    // largest q of a BAD one (the check: the margin K would have needed at least that factor)
    {   const uint32_t gq = g[27] + g[28] + g[29] + g[30]; float bq = 0; memcpy(&bq, &s.gpu[26], 4);
        LOG("%s[vkn] pre2 hiz conv/10s [Р14]: boundaries a frame %.1f with the matrix remapped (forward matrix, reverse buffer), %.1f not made (convention unknown); hidden boxes "
            "by q = tile's farthest / box's nearest d': <= 1.01 %.1f %%, <= 1.05 %.1f %%, <= 1.25 %.1f %%, more %.1f %% (of %.1f a frame); BAD %u, their largest q %.4g (1 = none; "
            "> 1: the margin K too small by that factor)", s.gpu[4] ? RED : "", (double)d[C_FIT_REV] / fr, (double)d[C_BND_CONV] / fr, gq ? 100.0 * g[27] / gq : 0.0,
            gq ? 100.0 * g[28] / gq : 0.0, gq ? 100.0 * g[29] / gq : 0.0, gq ? 100.0 * g[30] / gq : 0.0, (double)gq / fr, s.gpu[4], s.gpu[4] ? (double)bq : 1.0); }
    // [5.4д 2.12] what became of phase 2: commands put into the region's runs (the CPU), gone through by the test (the GPU; behind by at most
    // the frames in flight), visible / hidden; the audit of every DM_VK_NATIVE_PRE2_HIZ_AUDIT-th recording of a slot (exact: LOST must be 0);
    // why nothing is hidden: the pyramid's far-plane tiles, the boxes' screen share, boxes touching a far tile
    static uint64_t lc, la[7], lpt;
    const uint64_t a[7] = {s.a_recs, s.a_cmds, s.a_vis, s.a_hid, s.a_lost, s.a_cnt_bad, s.a_out_bad}; uint64_t da[7];
    for (int k = 0; k < 7; k++) { da[k] = a[k] - la[k]; la[k] = a[k]; }
    const uint64_t dc = s.cmds - lc; lc = s.cmds;
    const uint64_t dpt = s.pyr_tiles - lpt; lpt = s.pyr_tiles;
    const uint32_t gt = g[19] + g[20] + g[21] + g[22];
    const int red = da[4] || da[5] || da[6] || (dc > (uint64_t)g[16] + dc / 10 + 64);
    LOG("%s[vkn] pre2 hiz phase 2/10s [5.4д]: commands in the test's runs %.1f a frame, gone through by the test %.1f (visible %.1f, hidden %.1f); [audit] %llu recordings, "
        "commands %llu: drawn %llu, hidden by the test %llu, LOST %llu (must be 0), runs whose count / compacted commands differ %llu / %llu (must be 0); pyramid: far-plane "
        "tiles %.1f %% of %.0f a frame; tested boxes by screen share <1 %% %.1f %%, <10 %% %.1f %%, <50 %% %.1f %%, more %.1f %%, touching a far tile %.1f %%; "
        "depth convention (d' larger = nearer): tested boxes whose nearest d' > 0.5 %.1f %%, whose rectangle's farthest d' > 0.5 %.1f %% (far apart = the view's matrix and the depth buffer disagree)",
        red ? RED : "", (double)dc / fr, (double)g[16] / fr, (double)g[17] / fr, (double)(g[16] >= g[17] ? g[16] - g[17] : 0) / fr, (unsigned long long)da[0],
        (unsigned long long)da[1], (unsigned long long)da[2], (unsigned long long)da[3], (unsigned long long)da[4], (unsigned long long)da[5], (unsigned long long)da[6],
        dpt ? 100.0 * (double)g[18] / (double)dpt : 0.0, (double)dpt / fr, gt ? 100.0 * g[19] / gt : 0.0, gt ? 100.0 * g[20] / gt : 0.0, gt ? 100.0 * g[21] / gt : 0.0,
        gt ? 100.0 * g[22] / gt : 0.0, g[0] ? 100.0 * (double)g[23] / (double)g[0] : 0.0, g[0] ? 100.0 * (double)g[24] / (double)g[0] : 0.0,
        g[0] ? 100.0 * (double)g[25] / (double)g[0] : 0.0);
}
void etr_vkn_hiz_test_set(int mode, int min, int spot) {
    g_mode = mode; g_min = min; g_spot = spot; g_inst = 1; g_env = mode; g_decided = 1; atomic_store(&g_off, 0); g_tview = 0;
    tables();
    if (g_ent) memset(g_ent, 0, sizeof *g_ent * ENT_N);
    if (g_hist) memset((void *)g_hist, 0, SURF_N);
    for (int k = 0; k < C_N; k++) atomic_store(&g_cn[k], 0);
    for (int c = 0; c < CTX_N; c++) { atomic_store(&g_cur[c], c); atomic_store(&g_hold[c], 0); }
    for (int v = 0; v < VCTX_N; v++) { g_v[v].h = NULL; g_v[v].serial = 0; g_v[v].cb = VK_NULL_HANDLE; for (int s = 0; s < VKN_MT_RING; s++) g_v[v].fb[s].n = 0; g_recn[v] = 0; }
    vkn_hiz_config(mode, &dm_vk_indirect_count && dm_vk_indirect_count > 0);
}
void etr_vkn_hiz_test_hist(uint32_t idx, int vis) { tables(); if (g_hist) atomic_store(&g_hist[idx & (SURF_N - 1)], vis < 0 ? 0 : vis ? 1 : 2); }
void etr_vkn_hiz_test_frame(uint64_t f) { g_tframe = f; }
uint32_t *etr_vkn_hiz_test_region(int vi, uint32_t slot, uint32_t *cap) { return vi >= 0 && vi < VCTX_N && g_v[vi].h ? vkn_hiz_test_region((vkn_hiz_rec *)g_v[vi].h, slot, cap) : NULL; }
void etr_vkn_hiz_test_view(const float m[16]) { if (m) { memcpy(g_tm, m, sizeof g_tm); g_tview = 1; } else g_tview = 0; }
#endif
