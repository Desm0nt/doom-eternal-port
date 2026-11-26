// [ETERNAL route B, pic29 26.11] Stale sampled images (docs/NATIVE_PLAN_2026-11-25.md, С4 «[С4/1 fast29 26.11] картинка уровня»): fast29
// shows a fixed screen-centre rectangle of the LOBBY's frame over every in-game frame and over the menus. Whatever composites it samples an
// image that a pass / clear / compute wrote in the lobby and that nothing has written since. This census names such images: a texture
// binding (draw or dispatch) whose image was a render target / storage image (vkn_img.gpu_written) and whose last write stamp
// (vkn_img.last_write, vkn_img_stamp: pass begins, remembered clears, storage binds) is older than DM_VK_NATIVE_STALE_FRAMES (120) frames.
// Static targets that are legitimately old (a cached shadow page, a LUT made once) show up too: the line lists them all with their size,
// format, age and the contexts that sample them; the ghost is the one sampled by POST_PROCESS_GUI / END_FRAME (the line is red then).
// DM_VK_NATIVE_STALE: 1 (default, counting: two loads and a compare per texture binding) / 0 off. Only at DM_VK_NATIVE=1.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn_stale.h"
int etr_vkn_alias_note(const vkn_img *im, char *buf, size_t n) __attribute__((weak));
int etr_vkn_vis_ctx_cond(int ctx, int *slot) __attribute__((weak));   // [С4/1 fast30] hle_etr_vkn_vis.c: the condition in force on the context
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
                 _Atomic uint64_t cdraws, ndraws, key; _Atomic int32_t cslot; } ent;   // [С4/1 fast30] draws under an applied condition / render disabled, the last key, slot
static ent g_t[ST_N];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_draws, c_disp, c_full, c_checked;

int etr_vkn_stale_on(void) {
    if (g_on < 0) {
        const char *e = getenv("DM_VK_NATIVE_STALE"); const int on = e && *e ? atoi(e) != 0 : 1;
        const char *f = getenv("DM_VK_NATIVE_STALE_FRAMES"); if (f && *f && atoi(f) > 0) g_frames = (uint32_t)atoi(f);
        g_on = on;
        LOG("[vkn] stale [pic29]: DM_VK_NATIVE_STALE=%d (sampled render targets / storage images not written for > %u frames are counted and named "
            "every 10 s; red when POST_PROCESS_GUI / END_FRAME samples one)", on, g_frames);
    }
    return g_on;
}
void etr_vkn_stale_frame(uint64_t frame) { vkn_img_frame_set((uint32_t)frame); }
int etr_vkn_stale_sampled(const vkn_img *im, uint32_t id, int ctx, int compute) {
    if (!im || g_on <= 0) return 0;
    atomic_fetch_add_explicit(&c_checked, 1, RLX);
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
    char b[7200]; int k = 0, red = 0;
    for (int i = 0; i < ST_N && k < (int)sizeof b - 520; i++) {
        const ent *e = &g_t[i]; if (!atomic_load(&e->im)) break;
        const uint32_t cm = atomic_load(&e->ctxs);
        if (cm & ((1u << CTX_GUI) | (1u << CTX_END))) red = 1;
        k += snprintf(b + k, sizeof b - (size_t)k, "; #%llx id %u %ux%u fmt %d levels %u layers %u, written %u frames ago, draws %llu dispatches %llu, by",
                      (unsigned long long)atomic_load(&e->tag), atomic_load(&e->id), e->w, e->h, (int)e->fmt, e->levels, e->layers, atomic_load(&e->age),
                      (unsigned long long)atomic_load(&e->draws), (unsigned long long)atomic_load(&e->disp));
        for (int c = 0; c < CTX_N; c++) if (cm & (1u << c)) k += snprintf(b + k, sizeof b - (size_t)k, " %s", k_ctx[c]);
        k += snprintf(b + k, sizeof b - (size_t)k, ", under a condition %llu (slot %d), render disabled %llu, key %016llx", (unsigned long long)atomic_load(&e->cdraws),
                      (int)atomic_load(&e->cslot), (unsigned long long)atomic_load(&e->ndraws), (unsigned long long)atomic_load(&e->key));   // [С4/1 fast30]
        if (etr_vkn_alias_note) k += etr_vkn_alias_note(atomic_load(&e->im), b + k, 300);   // [С4/1 fast30] the textures over the same storage, when they were written
    }
    LOG("%s[vkn] stale [pic29] (DM_VK_NATIVE_STALE=1, > %u frames): sampled render targets / storage images not written since: draws %llu, dispatches %llu "
        "(of %llu texture bindings checked; table full %llu)%s", red ? RED : "", g_frames, (unsigned long long)d, (unsigned long long)s,
        (unsigned long long)atomic_load(&c_checked), (unsigned long long)atomic_load(&c_full), k ? b : "");
}
void etr_vkn_stale_test_reset(int on, uint32_t frames) {
    g_on = on; g_frames = frames ? frames : 120;
    for (int i = 0; i < ST_N; i++) { atomic_store(&g_t[i].im, NULL); atomic_store(&g_t[i].ctxs, 0); atomic_store(&g_t[i].draws, 0); atomic_store(&g_t[i].disp, 0);
                                     atomic_store(&g_t[i].cdraws, 0); atomic_store(&g_t[i].ndraws, 0); atomic_store(&g_t[i].key, 0); atomic_store(&g_t[i].cslot, -1); }
    atomic_store(&c_draws, 0); atomic_store(&c_disp, 0); atomic_store(&c_full, 0); atomic_store(&c_checked, 0);
}
uint64_t etr_vkn_stale_stat(const char *n) {
    if (!strcmp(n, "draws")) return atomic_load(&c_draws);
    if (!strcmp(n, "disp")) return atomic_load(&c_disp);
    if (!strcmp(n, "full")) return atomic_load(&c_full);
    if (!strcmp(n, "images")) { uint64_t k = 0; while (k < ST_N && atomic_load(&g_t[k].im)) k++; return k; }
    if (!strcmp(n, "ctxs0")) return atomic_load(&g_t[0].ctxs);
    return 0;
}
#endif
