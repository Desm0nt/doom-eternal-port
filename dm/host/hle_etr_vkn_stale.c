// [ETERNAL route B, pic29 26.11] Stale sampled images (docs/NATIVE_PLAN_2026-11-25.md, С4 «[С4/1 fast29 26.11] картинка уровня»): fast29
// shows a fixed screen-centre rectangle of the LOBBY's frame over every in-game frame and over the menus. Whatever composites it samples an
// image that a pass / clear / compute wrote in the lobby and that nothing has written since. This census names such images: a texture
// binding (draw or dispatch) whose image was a render target / storage image (vkn_img.gpu_written) and whose last write stamp
// (vkn_img.last_write, vkn_img_stamp: pass begins, remembered clears, storage binds) is older than DM_VK_NATIVE_STALE_FRAMES (120) frames.
// Static targets that are legitimately old (a cached shadow page, a LUT made once) show up too: the line lists them all with their size,
// format, age and the contexts that sample them; the ghost is the one sampled by POST_PROCESS_GUI / END_FRAME (the line is red then).
// DM_VK_NATIVE_STALE: 1 (counting: two loads and a compare per texture binding) / 0 off ([5.15ж 1.12] the default: a diagnostic). Only at DM_VK_NATIVE=1.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn_stale.h"
#include "../gfx/vkn/vkn_tcnt.h"   // [3.14] the per-sampled-texture check count per thread
int etr_vkn_alias_note(const vkn_img *im, char *buf, size_t n) __attribute__((weak));
int etr_vkn_vis_ctx_cond(int ctx, int *slot) __attribute__((weak));   // [С4/1 fast30] hle_etr_vkn_vis.c: the condition in force on the context
struct etr_vkn_rec; struct etr_vkn_rec *etr_vkn_rec_of(int i) __attribute__((weak)); struct vkn_rp_rec *etr_vkn_rec_rp(struct etr_vkn_rec *r) __attribute__((weak));
struct vkn_img *vkn_rp_target0(const struct vkn_rp_rec *r) __attribute__((weak));   // [fast31] what the stale read draws into
static __thread uint64_t t_key;   // [С4/1 fast30] the fragment (else vertex) key of the draw being resolved (hle_etr_vkn_draw.c)
void etr_vkn_stale_draw_key(uint64_t key) { t_key = key; }   // [С4/1 fast30] hle_etr_vkn_alias.c: what else lives over its storage

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CTX_N = 13, ST_N = 16, CTX_GUI = 11, CTX_END = 12 };
static const char *const k_ctx[CTX_N] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static int g_on = -1;
static uint32_t g_frames = 120;
typedef struct { _Atomic(const vkn_img *) im; _Atomic uint32_t id, ctxs, age; _Atomic uint64_t draws, disp, tag; VkFormat fmt; uint32_t w, h, levels, layers;
                 _Atomic uint64_t cdraws, ndraws, key; _Atomic int32_t cslot;
                 _Atomic uint64_t dst_tag, dst_desc; } ent;   // [fast31] the first target of the reading draw's pass: tag, w | h << 16 | format << 32   // [С4/1 fast30] draws under an applied condition / render disabled, the last key, slot
static ent g_t[ST_N];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// [5.15е 1.12] the checks counted by context (a context records on one thread at a time: a relaxed load + store of its own line, no
// thread-local - each __thread access of a dlopen'ed library is a call to bionic's TLSDESC resolver, here one per sampled texture)
enum { CHK_CTX = 64 };
typedef struct { _Atomic uint64_t n; } __attribute__((aligned(64))) chk_ctr;
static chk_ctr g_chk[CHK_CTX];
static _Atomic uint64_t c_draws, c_disp, c_full;
static vkn_tc_reg g_tc = VKN_TC_REG_INIT; static __thread uint64_t *t_tc; static _Atomic uint64_t g_checked_base;   // [3.14] checks: one per sampled texture of every draw (was a shared read-modify-write)

int etr_vkn_stale_on(void) {
    if (g_on < 0) {
        const char *e = getenv("DM_VK_NATIVE_STALE"); const int on = e && *e ? atoi(e) != 0 : 0;   // [5.15ж 1.12] default 0: a diagnostic
        const char *f = getenv("DM_VK_NATIVE_STALE_FRAMES"); if (f && *f && atoi(f) > 0) g_frames = (uint32_t)atoi(f);
        g_on = on;
        LOG("[vkn] stale [pic29]: DM_VK_NATIVE_STALE=%d (sampled render targets / storage images not written for > %u frames are counted and named "
            "every 10 s; red when POST_PROCESS_GUI / END_FRAME samples one)", on, g_frames);
    }
    return g_on;
}
void etr_vkn_stale_frame(uint64_t frame) { vkn_img_frame_set((uint32_t)frame); }
// [fast31] CARRIED stale content: a draw that samples a stale image marks its pass's first target (vkn_img.taint = frame + 1); a binding of
// such a target within 4 frames is a read of the stale content one step later (the lobby frame copied into another target, then shown):
// counted per target, with the reading contexts, whether the reading draws are under a visibility condition, their key and their target.
enum { CT_N = 8 };
typedef struct { _Atomic(const vkn_img *) im; _Atomic uint64_t tag, src, draws, disp, cdraws, ndraws, key, dst_tag; _Atomic uint32_t ctxs; _Atomic int32_t cslot; uint32_t w, h; int fmt; } cent;
static cent g_ct[CT_N]; static _Atomic uint64_t c_carried, c_ct_full;
static void carried(const vkn_img *im, int ctx, int compute, uint32_t now) {
    atomic_fetch_add_explicit(&c_carried, 1, RLX);
    cent *e = NULL;
    for (int i = 0; i < CT_N && !e; i++) if (atomic_load_explicit(&g_ct[i].im, memory_order_acquire) == im) e = &g_ct[i];
    if (!e) {
        pthread_mutex_lock(&g_mu);
        for (int i = 0; i < CT_N && !e; i++) { const vkn_img *p = atomic_load_explicit(&g_ct[i].im, memory_order_relaxed); if (p == im) e = &g_ct[i];
            else if (!p) { e = &g_ct[i]; e->w = im->d.w; e->h = im->d.h; e->fmt = (int)im->d.format; atomic_store_explicit(&e->tag, im->tag, RLX); atomic_store_explicit(&e->im, im, memory_order_release); } }
        pthread_mutex_unlock(&g_mu);
        if (!e) { atomic_fetch_add_explicit(&c_ct_full, 1, RLX); return; }
    }
    (void)now;
    atomic_fetch_add_explicit(compute ? &e->disp : &e->draws, 1, RLX);
    if (ctx >= 0 && ctx < CTX_N) atomic_fetch_or_explicit(&e->ctxs, 1u << ctx, RLX);
    if (!compute) {
        int slot = -1; const int cd = etr_vkn_vis_ctx_cond ? etr_vkn_vis_ctx_cond(ctx, &slot) : 0;
        if (cd == 2 || cd == 3) { atomic_fetch_add_explicit(&e->cdraws, 1, RLX); atomic_store_explicit(&e->cslot, slot, RLX); } else if (cd == 1) atomic_fetch_add_explicit(&e->ndraws, 1, RLX);
        if (t_key) atomic_store_explicit(&e->key, t_key, RLX);
        if (etr_vkn_rec_of && etr_vkn_rec_rp && vkn_rp_target0) { struct etr_vkn_rec *rr = etr_vkn_rec_of(ctx); const vkn_img *d = rr ? vkn_rp_target0(etr_vkn_rec_rp(rr)) : NULL; if (d) atomic_store_explicit(&e->dst_tag, d->tag, RLX); }
    }
}
static uint64_t chk_sum(void) { uint64_t s = vkn_tc_sum(&g_tc, 0); for (int i = 0; i < CHK_CTX; i++) s += atomic_load_explicit(&g_chk[i].n, RLX); return s; }
void etr_vkn_loadclr_read(const vkn_img *im, int ctx, int compute, uint64_t key) __attribute__((weak));   // [ghost6b] hle_etr_vkn_loadclr.c
int etr_vkn_stale_sampled(const vkn_img *im, uint32_t id, int ctx, int compute) {
    if (im && __atomic_load_n(&im->lclr_w, __ATOMIC_RELAXED) && etr_vkn_loadclr_read) etr_vkn_loadclr_read(im, ctx, compute, compute ? 0 : t_key);   // [ghost6b] who reads what a level load cleared
    if (!im || g_on <= 0) return 0;
    if (ctx >= 0 && ctx < CHK_CTX) atomic_store_explicit(&g_chk[ctx].n, atomic_load_explicit(&g_chk[ctx].n, RLX) + 1, RLX);   // [5.15е]
    else vkn_tc_add(&g_tc, &t_tc, 0, 1);
    { const uint32_t tn = __atomic_load_n(&im->taint, __ATOMIC_RELAXED);   // [fast31] made from a stale image in the last 4 frames?
      if (tn) { const uint32_t nw = vkn_img_frame() + 1; if (nw - tn <= 4) carried(im, ctx, compute, nw); } }
    if (!__atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED)) return 0;
    const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
    if (!lw) return 0;
    const uint32_t now = vkn_img_frame() + 1, age = now - lw;
    if ((int32_t)age <= (int32_t)g_frames) return 0;
    atomic_fetch_add_explicit(compute ? &c_disp : &c_draws, 1, RLX);
    const uint32_t cbit = ctx >= 0 && ctx < CTX_N ? 1u << ctx : 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < ST_N; i++) {
            const vkn_img *p = atomic_load_explicit(&g_t[i].im, memory_order_acquire);
            if (!p) break;
            if (p != im) continue;
            ent *e = &g_t[i];
            atomic_fetch_add_explicit(compute ? &e->disp : &e->draws, 1, RLX); atomic_fetch_or_explicit(&e->ctxs, cbit, RLX);
            atomic_store_explicit(&e->age, age, RLX); atomic_store_explicit(&e->id, id, RLX);
            if (!compute) {   // [С4/1 fast30] is this draw gated by visibility (on the Switch it may never reach the screen)?
                int slot = -1; const int cd = etr_vkn_vis_ctx_cond ? etr_vkn_vis_ctx_cond(ctx, &slot) : 0;
                if (cd == 2 || cd == 3) { atomic_fetch_add_explicit(&e->cdraws, 1, RLX); atomic_store_explicit(&e->cslot, slot, RLX); }
                else if (cd == 1) atomic_fetch_add_explicit(&e->ndraws, 1, RLX);
                if (t_key) atomic_store_explicit(&e->key, t_key, RLX);
                if (etr_vkn_rec_of && etr_vkn_rec_rp && vkn_rp_target0) {   // [fast31] where the read goes; that target now carries the stale content
                    struct etr_vkn_rec *rr = etr_vkn_rec_of(ctx); vkn_img *d = rr ? vkn_rp_target0(etr_vkn_rec_rp(rr)) : NULL;
                    if (d && d != im) __atomic_store_n(&d->taint, now, __ATOMIC_RELAXED);
                    if (d) { atomic_store_explicit(&e->dst_tag, d->tag, RLX); atomic_store_explicit(&e->dst_desc, (uint64_t)(d->d.w & 0xffff) | (uint64_t)(d->d.h & 0xffff) << 16 | (uint64_t)(uint32_t)d->d.format << 32, RLX); }
                }
            }
            return 1;
        }
        if (pass) break;
        pthread_mutex_lock(&g_mu);   // a new image (rare: the table fills once)
        int k = 0; while (k < ST_N && atomic_load_explicit(&g_t[k].im, memory_order_relaxed) && atomic_load_explicit(&g_t[k].im, memory_order_relaxed) != im) k++;
        if (k < ST_N && !atomic_load_explicit(&g_t[k].im, memory_order_relaxed)) {
            ent *e = &g_t[k]; e->fmt = im->d.format; e->w = im->d.w; e->h = im->d.h; e->levels = im->d.levels; e->layers = im->d.layers;
            atomic_store_explicit(&e->tag, im->tag, RLX);
            atomic_store_explicit(&e->im, im, memory_order_release);
        } else if (k >= ST_N) { pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_full, 1, RLX); return 1; }
        pthread_mutex_unlock(&g_mu);
    }
    return 1;
}
void etr_vkn_stale_census(void) {
    if (g_on <= 0) return;
    static uint64_t last;
    const uint64_t d = atomic_load(&c_draws), s = atomic_load(&c_disp);
    if (d + s == last) return;
    last = d + s;
    char b[3000]; int k = 0, red = 0;
    for (int i = 0; i < ST_N && k < (int)sizeof b - 300; i++) {
        const ent *e = &g_t[i]; if (!atomic_load(&e->im)) break;
        const uint32_t cm = atomic_load(&e->ctxs);
        if (cm & ((1u << CTX_GUI) | (1u << CTX_END))) red = 1;
        k += snprintf(b + k, sizeof b - (size_t)k, "; #%llx id %u %ux%u fmt %d levels %u layers %u, written %u frames ago, draws %llu dispatches %llu, by",
                      (unsigned long long)atomic_load(&e->tag), atomic_load(&e->id), e->w, e->h, (int)e->fmt, e->levels, e->layers, atomic_load(&e->age),
                      (unsigned long long)atomic_load(&e->draws), (unsigned long long)atomic_load(&e->disp));
        for (int c = 0; c < CTX_N; c++) if (cm & (1u << c)) k += snprintf(b + k, sizeof b - (size_t)k, " %s", k_ctx[c]);
    }
    LOG("%s[vkn] stale [pic29] (DM_VK_NATIVE_STALE=1, > %u frames): sampled render targets / storage images not written since: draws %llu, dispatches %llu "
        "(of %llu texture bindings checked; table full %llu)%s", red ? RED : "", g_frames, (unsigned long long)d, (unsigned long long)s,
        (unsigned long long)(chk_sum() - atomic_load(&g_checked_base)), (unsigned long long)atomic_load(&c_full), k ? b : "");
    // [fast31] one line per image (logcat cuts lines near 4 KB): what its reading draw draws into, its own last writer, every texture over its
    // storage with the written ones first (who wrote them, when)
    for (int i = 0; i < ST_N; i++) {
        const ent *e = &g_t[i]; if (!atomic_load(&e->im)) break;
        char dl[1400]; int q = 0;
        q += snprintf(dl + q, sizeof dl - (size_t)q, " draws under a condition %llu (slot %d), render disabled %llu, key %016llx;", (unsigned long long)atomic_load(&e->cdraws),
                      (int)atomic_load(&e->cslot), (unsigned long long)atomic_load(&e->ndraws), (unsigned long long)atomic_load(&e->key));   // [С4/1 fast30]
        const uint64_t dt = atomic_load(&e->dst_tag), dd = atomic_load(&e->dst_desc);
        if (dd) q += snprintf(dl + q, sizeof dl - (size_t)q, " read by a draw into #%llx %ux%u fmt %u;", (unsigned long long)dt, (unsigned)(dd & 0xffff), (unsigned)(dd >> 16 & 0xffff), (unsigned)(dd >> 32));
        if (etr_vkn_alias_note && q < (int)sizeof dl - 2) q += etr_vkn_alias_note(atomic_load(&e->im), dl + q, sizeof dl - (size_t)q);
        LOG("[vkn] stale [fast31]   #%llx (id %u %ux%u fmt %d):%s", (unsigned long long)atomic_load(&e->tag), atomic_load(&e->id), e->w, e->h, (int)e->fmt, q ? dl : " -");
    }
    for (int i = 0; i < CT_N; i++) {   // [fast31] where the stale content went next
        const cent *e = &g_ct[i]; if (!atomic_load(&e->im)) break;
        char ctxs[200]; int q = 0; const uint32_t cm = atomic_load(&e->ctxs); ctxs[0] = 0;
        for (int c = 0; c < CTX_N; c++) if (cm & (1u << c)) q += snprintf(ctxs + q, sizeof ctxs - (size_t)q, " %s", k_ctx[c]);
        LOG("%s[vkn] stale [fast31]   carried: #%llx %ux%u fmt %d, drawn from a stale image, then read by%s: draws %llu (under a condition %llu, slot %d; render disabled %llu), "
            "dispatches %llu, key %016llx, into #%llx", (cm & ((1u << CTX_GUI) | (1u << CTX_END))) ? RED : "", (unsigned long long)atomic_load(&e->tag), e->w, e->h, e->fmt,
            q ? ctxs : " ?", (unsigned long long)atomic_load(&e->draws), (unsigned long long)atomic_load(&e->cdraws), (int)atomic_load(&e->cslot),
            (unsigned long long)atomic_load(&e->ndraws), (unsigned long long)atomic_load(&e->disp), (unsigned long long)atomic_load(&e->key), (unsigned long long)atomic_load(&e->dst_tag));
    }
}
void etr_vkn_stale_test_reset(int on, uint32_t frames) {
    g_on = on; g_frames = frames ? frames : 120;
    for (int i = 0; i < ST_N; i++) { atomic_store(&g_t[i].im, NULL); atomic_store(&g_t[i].ctxs, 0); atomic_store(&g_t[i].draws, 0); atomic_store(&g_t[i].disp, 0);
                                     atomic_store(&g_t[i].cdraws, 0); atomic_store(&g_t[i].ndraws, 0); atomic_store(&g_t[i].key, 0); atomic_store(&g_t[i].cslot, -1);
                                     atomic_store(&g_t[i].dst_tag, 0); atomic_store(&g_t[i].dst_desc, 0); }
    for (int i = 0; i < CT_N; i++) { atomic_store(&g_ct[i].im, NULL); atomic_store(&g_ct[i].ctxs, 0); atomic_store(&g_ct[i].draws, 0); atomic_store(&g_ct[i].disp, 0); atomic_store(&g_ct[i].cdraws, 0); atomic_store(&g_ct[i].ndraws, 0); }
    atomic_store(&c_carried, 0); atomic_store(&c_ct_full, 0);
    atomic_store(&c_draws, 0); atomic_store(&c_disp, 0); atomic_store(&c_full, 0); atomic_store(&g_checked_base, chk_sum());
}
uint64_t etr_vkn_stale_stat(const char *n) {
    if (!strcmp(n, "draws")) return atomic_load(&c_draws);
    if (!strcmp(n, "disp")) return atomic_load(&c_disp);
    if (!strcmp(n, "full")) return atomic_load(&c_full);
    if (!strcmp(n, "images")) { uint64_t k = 0; while (k < ST_N && atomic_load(&g_t[k].im)) k++; return k; }
    if (!strcmp(n, "ctxs0")) return atomic_load(&g_t[0].ctxs);
    if (!strcmp(n, "carried")) return atomic_load(&c_carried);   // [fast31]
    if (!strcmp(n, "carried_imgs")) { uint64_t k = 0; while (k < CT_N && atomic_load(&g_ct[k].im)) k++; return k; }
    return 0;
}
#endif
