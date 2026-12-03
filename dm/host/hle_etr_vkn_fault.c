// [ETERNAL route B] [С4/1 fast28 26.11] Faults of our driver: crumbs per context, the first failing submit's report, DM_VK_NATIVE_FAULTCHECK,
// DM_VK_NATIVE_ZEROSINK, the submit / fault census lines. What and why: hle_etr_vkn_fault.h.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "hle_etr_vkn_fault.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
void etr_vkn_view_census(void) __attribute__((weak));   // hle_etr_vkn_view.c (the report adds its counts)
extern int dm_nvn_depth_mode __attribute__((weak));     // gfx/nvn/nvn_host.c (7.3б; set by nvnDeviceSetDepthMode) (1 NEAR_IS_ZERO, 0 NEAR_IS_MINUS_W, -1 never)
extern int dm_nvn_window_origin __attribute__((weak));  // gfx/nvn/nvn_host.c (7.3б; set by nvnDeviceSetWindowOriginMode) (1 UPPER_LEFT)

static int g_fc = -1, g_sink = -1;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
static void read_switches(void) {
    pthread_mutex_lock(&g_mu);
    if (g_fc < 0) { g_fc = env_int("DM_VK_NATIVE_FAULTCHECK", ETR_FC_ALL) & ETR_FC_ALL; g_sink = env_int("DM_VK_NATIVE_ZEROSINK", 1) ? 1 : 0; }
    pthread_mutex_unlock(&g_mu);
}
int etr_vkn_faultcheck(void) { if (__atomic_load_n(&g_fc, __ATOMIC_ACQUIRE) < 0) read_switches(); return __atomic_load_n(&g_fc, __ATOMIC_ACQUIRE); }
int etr_vkn_zero_sink(void) { if (__atomic_load_n(&g_sink, __ATOMIC_ACQUIRE) < 0) read_switches(); return __atomic_load_n(&g_sink, __ATOMIC_ACQUIRE); }

// ---------------------------------------------------------------- crumbs
enum { CTXS = 13, LAST = 8 };
static const char *const k_ctx[CTXS] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES", "OPAQUE",
                                         "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
typedef struct { _Atomic uint64_t rid, draws, disp, ind_draws, ind_disp; _Atomic uint64_t key[LAST], arg[LAST]; _Atomic uint32_t kind[LAST]; _Atomic uint32_t pos; } crumb;
typedef struct { crumb cur, prev; } ccr;
static ccr g_cr[CTXS];
static void cr_copy(crumb *d, const crumb *s) {
    atomic_store_explicit(&d->rid, atomic_load_explicit(&s->rid, RLX), RLX); atomic_store_explicit(&d->draws, atomic_load_explicit(&s->draws, RLX), RLX);
    atomic_store_explicit(&d->disp, atomic_load_explicit(&s->disp, RLX), RLX); atomic_store_explicit(&d->ind_draws, atomic_load_explicit(&s->ind_draws, RLX), RLX);
    atomic_store_explicit(&d->ind_disp, atomic_load_explicit(&s->ind_disp, RLX), RLX); atomic_store_explicit(&d->pos, atomic_load_explicit(&s->pos, RLX), RLX);
    for (int i = 0; i < LAST; i++) { atomic_store_explicit(&d->key[i], atomic_load_explicit(&s->key[i], RLX), RLX); atomic_store_explicit(&d->arg[i], atomic_load_explicit(&s->arg[i], RLX), RLX);
                                     atomic_store_explicit(&d->kind[i], atomic_load_explicit(&s->kind[i], RLX), RLX); }
}
static crumb *cr_of(int ctx, uint64_t rid) {   // the writer: a new recording moves the current one to `prev`
    if (ctx < 0 || ctx >= CTXS) return NULL;
    ccr *c = &g_cr[ctx];
    if (atomic_load_explicit(&c->cur.rid, RLX) != rid) {
        cr_copy(&c->prev, &c->cur);
        atomic_store_explicit(&c->cur.draws, 0, RLX); atomic_store_explicit(&c->cur.disp, 0, RLX); atomic_store_explicit(&c->cur.ind_draws, 0, RLX);
        atomic_store_explicit(&c->cur.ind_disp, 0, RLX); atomic_store_explicit(&c->cur.pos, 0, RLX);
        for (int i = 0; i < LAST; i++) atomic_store_explicit(&c->cur.kind[i], 0, RLX);
        atomic_store_explicit(&c->cur.rid, rid, RLX);
    }
    return &c->cur;
}
static void cr_push(crumb *c, uint32_t kind, uint64_t key, uint64_t arg) {
    const uint32_t p = atomic_load_explicit(&c->pos, RLX) % LAST;
    atomic_store_explicit(&c->key[p], key, RLX); atomic_store_explicit(&c->arg[p], arg, RLX); atomic_store_explicit(&c->kind[p], kind, RLX);
    atomic_store_explicit(&c->pos, p + 1, RLX);
}
void etr_vkn_fault_dispatch(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t x, uint32_t y, uint32_t z) {
    crumb *c = cr_of(ctx, rid); if (!c) return;
    atomic_fetch_add_explicit(&c->disp, 1, RLX); if (indirect) atomic_fetch_add_explicit(&c->ind_disp, 1, RLX);
    cr_push(c, indirect ? 2 : 1, key, (uint64_t)(x & 0xfffff) | (uint64_t)(y & 0xfffff) << 20 | (uint64_t)(z & 0xfffff) << 40);
}
void etr_vkn_fault_draw(int ctx, uint64_t rid, uint64_t key, int indirect, uint32_t count) {
    crumb *c = cr_of(ctx, rid); if (!c) return;
    atomic_fetch_add_explicit(&c->draws, 1, RLX); if (indirect) atomic_fetch_add_explicit(&c->ind_draws, 1, RLX);
    cr_push(c, indirect ? 4 : 3, key, count);
}
static int cr_text(const crumb *c, char *b, size_t n) {
    int o = snprintf(b, n, "recording #%llu: dispatches %llu (indirect %llu), draws %llu (indirect %llu); last:", (unsigned long long)atomic_load_explicit(&c->rid, RLX),
                     (unsigned long long)atomic_load_explicit(&c->disp, RLX), (unsigned long long)atomic_load_explicit(&c->ind_disp, RLX),
                     (unsigned long long)atomic_load_explicit(&c->draws, RLX), (unsigned long long)atomic_load_explicit(&c->ind_draws, RLX));
    const uint32_t pos = atomic_load_explicit(&c->pos, RLX);
    for (uint32_t k = 0; k < LAST && o > 0 && (size_t)o < n; k++) {
        const uint32_t i = (pos + k) % LAST, kind = atomic_load_explicit(&c->kind[i], RLX);
        if (!kind) continue;
        const uint64_t key = atomic_load_explicit(&c->key[i], RLX), a = atomic_load_explicit(&c->arg[i], RLX);
        if (kind <= 2) o += snprintf(b + o, n - (size_t)o, " %s %016llx (%llu,%llu,%llu)", kind == 2 ? "dispatch-indirect" : "dispatch", (unsigned long long)key,
                                     (unsigned long long)(a & 0xfffff), (unsigned long long)(a >> 20 & 0xfffff), (unsigned long long)(a >> 40 & 0xfffff));
        else o += snprintf(b + o, n - (size_t)o, " %s %016llx (%llu)", kind == 4 ? "draw-indirect" : "draw", (unsigned long long)key, (unsigned long long)a);
    }
    return o;
}

// ---------------------------------------------------------------- the first failing submit
static _Atomic uint64_t c_reports, c_note[ETR_FN_N], c_refill_refused, c_written;
void etr_vkn_fault_report(int result, uint32_t ctx_mask, int what) {
    atomic_fetch_add_explicit(&c_reports, 1, RLX);
    LOG(RED "[vkn] FAULT [С4/1 fast28]: the first failing %s: %s (VkResult %d), contexts %#x; what the contexts recorded last (the GPU fault / hang is in one of these "
        "or the frame before; key = compute bundle / the draw's fragment (else vertex) bundle):", what ? "present" : "vkQueueSubmit", vkn_mtf_result_name(result), result, ctx_mask);
    char b[1536];
    for (int i = 0; i < CTXS; i++) {
        if (ctx_mask && !(ctx_mask >> i & 1)) continue;
        const crumb *c = &g_cr[i].cur, *p = &g_cr[i].prev;
        if (!atomic_load_explicit(&c->rid, RLX) && !atomic_load_explicit(&p->rid, RLX)) continue;
        cr_text(c, b, sizeof b); LOG(RED "[vkn] FAULT ctx %d %s: %s", i, k_ctx[i], b);
        if (atomic_load_explicit(&p->rid, RLX)) { cr_text(p, b, sizeof b); LOG(RED "[vkn] FAULT ctx %d %s (previous): %s", i, k_ctx[i], b); }
    }
    if (etr_vkn_view_census) etr_vkn_view_census();
}
static void hook(int result, uint32_t ctx_mask, int what) { etr_vkn_fault_report(result, ctx_mask, what); }
void etr_vkn_fault_install(void) {
    const int fc = etr_vkn_faultcheck(), sink = etr_vkn_zero_sink();
    vkn_mtf_set_fail_hook(hook, (fc & ETR_FC_LOST) != 0);
    LOG("[vkn] faults [С4/1 fast28]: DM_VK_NATIVE_FAULTCHECK=%d (%s%s%s), DM_VK_NATIVE_ZEROSINK=%d (storage blocks without a resource: %s); the first failing submit prints "
        "its VkResult and the last dispatches / draws of every context it carried", fc, fc & ETR_FC_FINALIZE ? "finalized textures leave the heap" : "",
        fc & ETR_FC_REFILL ? ", GPU-written images not refilled by range / census" : "", fc & ETR_FC_LOST ? ", DEVICE_LOST stops submits and presents" : "", sink,
        sink ? "a zeroed block of the recording" : "the shared zero block, as fast28");
}

// ---------------------------------------------------------------- GPU-written images
void etr_vkn_fault_mark_written(vkn_img *im) {
    if (!im || __atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&im->gpu_written, 1, __ATOMIC_RELAXED); atomic_fetch_add_explicit(&c_written, 1, RLX);
}
int etr_vkn_fault_refill_refused(const vkn_img *im, int range_or_census) {
    if (!im || !__atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED)) return 0;
    if (!range_or_census || !(etr_vkn_faultcheck() & ETR_FC_REFILL)) { atomic_fetch_add_explicit(&c_note[ETR_FN_REFILL_ALLOWED], 1, RLX); return 0; }
    const uint64_t n = atomic_fetch_add_explicit(&c_refill_refused, 1, RLX);
    if (n < 8) LOG(RED "[vkn] faults: a range / census refill of an image the GPU wrote (#%llx, format %d %ux%u): refused (its storage does not hold its texels)",
                   (unsigned long long)im->tag, (int)im->d.format, im->d.w, im->d.h);
    return 1;
}
void etr_vkn_fault_note(int what, uint64_t n) { if (what >= 0 && what < ETR_FN_N) atomic_fetch_add_explicit(&c_note[what], n, RLX); }

// ---------------------------------------------------------------- census
static uint64_t g_last_sig; static int g_depth_told;
void etr_vkn_fault_census(void) {
    if (!g_depth_told && &dm_nvn_depth_mode && dm_nvn_depth_mode >= 0) {   // [С4/1 fast28] once: the clip-space conventions the game chose against what our pipelines do
        g_depth_told = 1;
        const int near0 = dm_nvn_depth_mode == 1, upper = &dm_nvn_window_origin && dm_nvn_window_origin == 1;
        LOG("%s[vkn] depth [С4/1 fast28]: the game set NVN depth mode %s and window origin %s; route B's pipelines: viewport (x, y + h, w, -h) with the game's depth range as given "
            "(= the translator's xbg_nvn_viewport), no clip-space z rewrite - %s", near0 && upper ? "" : RED, near0 ? "NEAR_IS_ZERO (z in [0, w], Vulkan's)" : "NEAR_IS_MINUS_W (GL: z in [-w, w])",
            upper ? "UPPER_LEFT" : "LOWER_LEFT", near0 && upper ? "the same convention, nothing to convert" : "a DIFFERENT convention: depth / y would need a conversion (not done)");
    }
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    uint64_t v[ETR_FN_N]; for (int i = 0; i < ETR_FN_N; i++) v[i] = atomic_load(&c_note[i]);
    const uint64_t refused = atomic_load(&c_refill_refused), written = atomic_load(&c_written);
    const uint64_t sig = s.submits + s.submit_fail * 3 + s.lost_presents_dropped * 5 + v[ETR_FN_FIN_CLEARED] * 7 + v[ETR_FN_SINK_DRAW] + v[ETR_FN_SINK_COMP] + refused * 11 + written;
    if (sig == g_last_sig) return;
    g_last_sig = sig;
    LOG("%s[vkn] submits [С4/1 fast28] since start: vkQueueSubmit ok %llu, failed %llu (VK_ERROR_DEVICE_LOST %llu, other %llu; last %s), presents refused %llu; device lost latched %d "
        "(submits dropped %llu, presents dropped %llu)", s.submit_fail ? RED : "", (unsigned long long)s.submits, (unsigned long long)s.submit_fail, (unsigned long long)s.submit_lost,
        (unsigned long long)s.submit_other, s.submit_fail ? vkn_mtf_result_name(s.last_fail) : "-", (unsigned long long)s.present_fail, s.lost,
        (unsigned long long)s.lost_submits_dropped, (unsigned long long)s.lost_presents_dropped);
    LOG("%s[vkn] faults [С4/1 fast28] since start (DM_VK_NATIVE_FAULTCHECK=%d, ZEROSINK=%d): storage images marked GPU-written %llu (render targets: marked by the pass); refills of GPU-written images: refused (range / census) %llu, "
        "by an object signal (allowed) %llu; heap entries of finalized textures to the placeholder %llu (scans %llu); storage blocks without a resource on the recording's "
        "zeroed block: draws %llu, dispatches %llu", refused ? RED : "", etr_vkn_faultcheck(), etr_vkn_zero_sink(), (unsigned long long)written, (unsigned long long)refused,
        (unsigned long long)v[ETR_FN_REFILL_ALLOWED], (unsigned long long)v[ETR_FN_FIN_CLEARED], (unsigned long long)v[ETR_FN_FIN_SCANS], (unsigned long long)v[ETR_FN_SINK_DRAW],
        (unsigned long long)v[ETR_FN_SINK_COMP]);
}
uint64_t etr_vkn_fault_stat(const char *n) {
    if (!strcmp(n, "reports")) return atomic_load(&c_reports);
    if (!strcmp(n, "refused")) return atomic_load(&c_refill_refused);
    if (!strcmp(n, "written")) return atomic_load(&c_written);
    if (!strcmp(n, "fin_cleared")) return atomic_load(&c_note[ETR_FN_FIN_CLEARED]);
    if (!strcmp(n, "sink_draw")) return atomic_load(&c_note[ETR_FN_SINK_DRAW]);
    if (!strcmp(n, "sink_comp")) return atomic_load(&c_note[ETR_FN_SINK_COMP]);
    if (!strcmp(n, "allowed")) return atomic_load(&c_note[ETR_FN_REFILL_ALLOWED]);
    if (!strcmp(n, "ctx_draws_0")) return atomic_load(&g_cr[0].cur.draws);
    return ~0ull;
}
void etr_vkn_fault_test_reset(void) {
    pthread_mutex_lock(&g_mu); g_fc = -1; g_sink = -1; pthread_mutex_unlock(&g_mu);
    atomic_store(&c_reports, 0); atomic_store(&c_refill_refused, 0); atomic_store(&c_written, 0); for (int i = 0; i < ETR_FN_N; i++) atomic_store(&c_note[i], 0);
    memset(g_cr, 0, sizeof g_cr); g_last_sig = 0;
}
#endif
