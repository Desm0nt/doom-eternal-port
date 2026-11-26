// [ETERNAL route B, fast33 27.11] The ghost's storage watch: see hle_etr_vkn_ghost.h and docs/NATIVE_PLAN_2026-11-25.md «[fast33 27.11] призрак».
// Why: fast33 run 5 dumped the END_FRAME composite (075e875d58d544ba) and viewcolornormal (efbce3f544bfe505) on both paths - the same
// texture handles, constants and blend state. So the difference is what #38 / #270 / #2c1 HOLD, i.e. who writes their storage in the level
// on the old path and not here. Our stale census only follows images that are render targets / storage images of passes; the old path also
// drops an image's content whenever anything writes the guest bytes under it (xbg_game.cpp invalidate_cpu_range: buffer copies, fills,
// storage-buffer write-backs, texture CPU writes -> gpu_written = false, re-upload from the storage). This watch names every such write
// here, by kind, context and range, so the next run shows which one lands on the ghost's storage.
// Cost: nothing until the first dumped draw names a texture; then one atomic load per hooked event and a compare per watched range (<= 8).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn_ghost.h"

int etr_vkn_tex_id_storage(uint32_t id, etr_gw_tex *t) __attribute__((weak));   // hle_etr_vkn_tex.c: the texture registered at id
int etr_vkn_alias_mark(const void *lo, uint64_t size, uint8_t bit, char *buf, size_t n) __attribute__((weak));   // hle_etr_vkn_alias.c
const char *etr_vkn_texfill_kind_name(int kind) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { GW_MAX = 8, EV_MAX = 128, EV_TOLD = 64, IDS = 32 };
static const char *const k_ctx[13] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                      "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_ev[ETR_GW_N] = {"image written", "CopyBufferToBuffer into it", "ClearBuffer over it", "storage buffer bound over it",
                                           "draw storage buffer over it", "dispatch storage buffer over it", "texture made over it", "texture over it finalized",
                                           "CPU fill of a texture over it", "watched id registered again", "memory pool made over it", "memory pool over it finalized",
                                           "UpdateUniformBuffer into it"};
static const char *const k_wk[VKN_WK_N] = {"?", "pass", "clear", "storage (draw)", "storage (dispatch)", "alias copy"};
static const char *ctxn(int c) { return c >= 0 && c < 13 ? k_ctx[c] : "?"; }

typedef struct { uintptr_t lo, hi; uint64_t serial; uint32_t id, frame; const void *obj; nvn_texdesc d; vkn_img *img; char why[32]; } gwatch;
static gwatch g_w[GW_MAX]; static _Atomic uint32_t g_nw;   // entries are written before g_nw publishes them (release) and never change after
typedef struct { uint8_t ev, sub; int8_t ctx, w; uint64_t who, n, count; uint32_t f0, f1; } gev;   // who: image tag / serial / address
static gev g_ev[EV_MAX]; static uint32_t g_nev, g_told;
static _Atomic uint32_t g_ids[IDS]; static _Atomic uint32_t g_nids;   // ids already looked up (draw_dump asks for the same few all the time)
static int g_level = -1;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_ev[ETR_GW_N], c_events, c_full, c_dropped;
static uint64_t g_census_seen; static uint32_t g_census_n;

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_ghost_install(int want) {
    if (g_level >= 0) return;
    g_level = env_int("DM_VK_NATIVE_GHOSTWATCH", want ? 1 : 0) != 0;
    LOG("[vkn] ghostwatch [fast33]: DM_VK_NATIVE_GHOSTWATCH=%d (%s)", g_level,
        g_level ? "the storage of the textures the dumped ghost draws sample is watched: every write / texture / fill / pool / registration over it is named; log only" : "off");
}
int etr_vkn_ghost_level(void) { return g_level > 0; }
int etr_vkn_ghost_any(void) { return atomic_load_explicit(&g_nw, memory_order_acquire) != 0; }
static int hit(uintptr_t lo, uintptr_t hi) {   // the first watch [lo, hi) overlaps; -1 none
    const uint32_t n = atomic_load_explicit(&g_nw, memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) if (lo < g_w[i].hi && g_w[i].lo < hi) return (int)i;
    return -1;
}
static void record(int ev, int sub, int ctx, int w, uint64_t who, uint64_t n, const char *what) {
    const uint32_t f = vkn_img_frame();
    atomic_fetch_add_explicit(&c_ev[ev], 1, RLX); atomic_fetch_add_explicit(&c_events, 1, RLX);
    int tell = 0;
    pthread_mutex_lock(&g_mu);
    uint32_t i = 0;
    for (; i < g_nev; i++) { gev *e = &g_ev[i]; if (e->ev == ev && e->sub == sub && e->ctx == ctx && e->w == w && e->who == who && e->n == n) break; }
    if (i < g_nev) { g_ev[i].count++; g_ev[i].f1 = f; }
    else if (g_nev < EV_MAX) { g_ev[g_nev++] = (gev){(uint8_t)ev, (uint8_t)sub, (int8_t)ctx, (int8_t)w, who, n, 1, f, f}; tell = g_told < EV_TOLD ? (int)++g_told : 0; }
    else atomic_fetch_add_explicit(&c_dropped, 1, RLX);
    pthread_mutex_unlock(&g_mu);
    if (tell) { char on[48]; if (w >= 0) snprintf(on, sizeof on, "watch %d (%s)", w, g_w[w].why); else snprintf(on, sizeof on, "a watched storage");
                LOG("%s[vkn] ghostwatch [fast33] new event (frame %u): %s, on %s, by %s: %s", ev == ETR_GW_IMG && sub == VKN_WK_PASS ? "" : RED, f, k_ev[ev], on, ctxn(ctx), what); }
}

// ---------------------------------------------------------------- watches
int etr_vkn_ghost_watch_range(const etr_gw_tex *t, uint32_t id, const char *why) {
    if (g_level <= 0 || !t || !t->lo || !t->size) return 0;
    const uintptr_t lo = (uintptr_t)t->lo, hi = lo + t->size;
    pthread_mutex_lock(&g_mu);
    const uint32_t n = atomic_load_explicit(&g_nw, RLX);
    for (uint32_t i = 0; i < n; i++) if (g_w[i].lo == lo && g_w[i].hi == hi) { pthread_mutex_unlock(&g_mu); return 0; }
    if (n >= GW_MAX) { pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_full, 1, RLX); return -1; }
    gwatch *w = &g_w[n];
    memset(w, 0, sizeof *w);
    w->lo = lo; w->hi = hi; w->serial = t->serial; w->id = id; w->obj = t->obj; w->d = t->d; w->img = t->img; w->frame = vkn_img_frame();
    snprintf(w->why, sizeof w->why, "%s", why ? why : "?");
    atomic_store_explicit(&g_nw, n + 1, memory_order_release);
    pthread_mutex_unlock(&g_mu);
    if (t->img) __atomic_or_fetch(&t->img->alias, (uint8_t)ETR_GW_BIT, __ATOMIC_RELAXED);
    char list[1600]; list[0] = 0;
    const int over = etr_vkn_alias_mark ? etr_vkn_alias_mark(t->lo, t->size, (uint8_t)ETR_GW_BIT, list, sizeof list) : -1;
    const vkn_img *im = t->img; const uint32_t lw = im ? __atomic_load_n(&im->last_write, __ATOMIC_RELAXED) : 0, now = vkn_img_frame() + 1;
    char age[96];
    if (lw) snprintf(age, sizeof age, "last written %u frames ago by %s %s", now - lw, ctxn((int)__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) - 1),
                     k_wk[__atomic_load_n(&im->wkind, __ATOMIC_RELAXED) % VKN_WK_N]);
    else snprintf(age, sizeof age, "never written");
    LOG("[vkn] ghostwatch [fast33] watch %u (%s): id %u = texture serial %#llx (nvn fmt %#x flags %#x %ux%ux%u levels %u) storage %p+%#llx; image #%llx %ux%u "
        "fmt %d, %s; textures over the storage now %d:%s", n, w->why, id, (unsigned long long)t->serial, t->d.format, t->d.flags, t->d.width, t->d.height,
        t->d.depth, t->d.levels, (const void *)t->lo, (unsigned long long)t->size, (unsigned long long)(im ? im->tag : 0), im ? im->d.w : 0, im ? im->d.h : 0,
        im ? (int)im->d.format : 0, age, over, list);
    return 1;
}
void etr_vkn_ghost_watch_id(uint32_t id, const char *why) {
    if (g_level <= 0 || !id) return;
    const uint32_t k = atomic_load_explicit(&g_nids, memory_order_acquire);
    for (uint32_t i = 0; i < k && i < IDS; i++) if (atomic_load_explicit(&g_ids[i], RLX) == id) return;
    pthread_mutex_lock(&g_mu);
    const uint32_t k2 = atomic_load_explicit(&g_nids, RLX); int known = 0;
    for (uint32_t i = 0; i < k2 && i < IDS; i++) known |= atomic_load_explicit(&g_ids[i], RLX) == id;
    if (!known && k2 < IDS) { atomic_store_explicit(&g_ids[k2], id, RLX); atomic_store_explicit(&g_nids, k2 + 1, memory_order_release); }
    pthread_mutex_unlock(&g_mu);
    if (known) return;
    etr_gw_tex t; memset(&t, 0, sizeof t);
    if (!etr_vkn_tex_id_storage || !etr_vkn_tex_id_storage(id, &t)) { LOG("[vkn] ghostwatch [fast33] id %u (%s): no texture of ours is registered there", id, why ? why : "?"); return; }
    etr_vkn_ghost_watch_range(&t, id, why);
}

// ---------------------------------------------------------------- events
int etr_vkn_ghost_img(vkn_img *im, int ctx, int kind) {
    if (!im || !(__atomic_load_n(&im->alias, __ATOMIC_RELAXED) & ETR_GW_BIT) || g_level <= 0) return 0;
    const uint32_t n = atomic_load_explicit(&g_nw, memory_order_acquire); int w = -1;
    for (uint32_t i = 0; i < n && w < 0; i++) if (g_w[i].img == im) w = (int)i;
    char b[160]; snprintf(b, sizeof b, "image #%llx %ux%u fmt %d (%s%s)", (unsigned long long)im->tag, im->d.w, im->d.h, (int)im->d.format, k_wk[kind % VKN_WK_N],
                          w >= 0 ? ", the watched texture's own image" : ", another texture's image over the storage");
    record(ETR_GW_IMG, kind % VKN_WK_N, ctx, w, im->tag, 0, b);
    return 1;
}
int etr_vkn_ghost_mem(int ev, int ctx, uint64_t addr, uint64_t n) {
    if (g_level <= 0 || !n || ((ev < ETR_GW_COPY || ev > ETR_GW_SSBO_DISP) && ev != ETR_GW_UBO) || !atomic_load_explicit(&g_nw, memory_order_acquire)) return 0;
    const int w = hit((uintptr_t)addr, (uintptr_t)(addr + n)); if (w < 0) return 0;
    const int full = addr <= g_w[w].lo && addr + n >= g_w[w].hi;
    char b[200]; snprintf(b, sizeof b, "game memory %#llx+%#llx (%+lld from the watched storage start, %s of its %#llx bytes)", (unsigned long long)addr,
                          (unsigned long long)n, (long long)((int64_t)addr - (int64_t)g_w[w].lo), full ? "ALL" : "part", (unsigned long long)(g_w[w].hi - g_w[w].lo));
    record(ev, (uint8_t)full, ctx, w, addr, n, b);
    return 1;
}
int etr_vkn_ghost_tex(int ev, const etr_gw_tex *t, int detail) {
    if (g_level <= 0 || !t || !t->lo || !t->size || ev < ETR_GW_TEX_INIT || ev > ETR_GW_FILL || !atomic_load_explicit(&g_nw, memory_order_acquire)) return 0;
    const int w = hit((uintptr_t)t->lo, (uintptr_t)t->lo + t->size); if (w < 0) return 0;
    if (ev == ETR_GW_TEX_INIT && t->img) __atomic_or_fetch(&t->img->alias, (uint8_t)ETR_GW_BIT, __ATOMIC_RELAXED);
    char b[260];
    snprintf(b, sizeof b, "texture serial %#llx (nvn fmt %#x flags %#x %ux%ux%u levels %u, %+lld from the watched start, %#llx bytes) image #%llx%s%s",
             (unsigned long long)t->serial, t->d.format, t->d.flags, t->d.width, t->d.height, t->d.depth, t->d.levels, (long long)((intptr_t)t->lo - (intptr_t)g_w[w].lo),
             (unsigned long long)t->size, (unsigned long long)(t->img ? t->img->tag : 0), ev == ETR_GW_FILL ? ", signal " : "",
             ev == ETR_GW_FILL ? (etr_vkn_texfill_kind_name ? etr_vkn_texfill_kind_name(detail) : "?") : "");
    record(ev, (uint8_t)(ev == ETR_GW_FILL ? detail : 0), -1, w, t->serial, (uint64_t)((intptr_t)t->lo - (intptr_t)g_w[w].lo), b);
    return 1;
}
int etr_vkn_ghost_reg(uint32_t id, const void *obj, uint64_t serial, const vkn_img *img) {
    if (g_level <= 0 || !atomic_load_explicit(&g_nw, memory_order_acquire)) return 0;
    const uint32_t n = atomic_load_explicit(&g_nw, memory_order_acquire);
    for (uint32_t i = 0; i < n; i++) {
        if (g_w[i].id != id || (g_w[i].obj == obj && g_w[i].serial == serial)) continue;
        char b[200]; snprintf(b, sizeof b, "id %u -> texture serial %#llx image #%llx (the watched one was serial %#llx)", id, (unsigned long long)serial,
                              (unsigned long long)(img ? img->tag : 0), (unsigned long long)g_w[i].serial);
        record(ETR_GW_REG, 0, -1, (int)i, serial, 0, b);
        return 1;
    }
    return 0;
}
int etr_vkn_ghost_pool(int ev, const void *lo, uint64_t size) {
    if (g_level <= 0 || !lo || !size || (ev != ETR_GW_POOL_INIT && ev != ETR_GW_POOL_FINI) || !atomic_load_explicit(&g_nw, memory_order_acquire)) return 0;
    const int w = hit((uintptr_t)lo, (uintptr_t)lo + size); if (w < 0) return 0;
    char b[160]; snprintf(b, sizeof b, "pool %p+%#llx (the watched storage at %+lld in it)", lo, (unsigned long long)size, (long long)((intptr_t)g_w[w].lo - (intptr_t)lo));
    record(ev, 0, -1, w, (uint64_t)(uintptr_t)lo, size, b);
    return 1;
}

// ---------------------------------------------------------------- census
void etr_vkn_ghost_census(void) {
    if (g_level <= 0) return;
    const uint32_t n = atomic_load_explicit(&g_nw, memory_order_acquire); if (!n) return;
    const uint64_t ev = atomic_load(&c_events);
    pthread_mutex_lock(&g_mu);
    const int quiet = ev == g_census_seen && (++g_census_n % 6);   // unchanged: once a minute
    g_census_seen = ev;
    pthread_mutex_unlock(&g_mu);
    if (quiet) return;
    const uint32_t now = vkn_img_frame() + 1;
    for (uint32_t i = 0; i < n; i++) {
        const gwatch *w = &g_w[i]; const vkn_img *im = w->img;
        const uint32_t lw = im ? __atomic_load_n(&im->last_write, __ATOMIC_RELAXED) : 0;
        char age[96];
        if (lw) snprintf(age, sizeof age, "last written %u frames ago by %s %s", now - lw, ctxn((int)__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) - 1),
                         k_wk[__atomic_load_n(&im->wkind, __ATOMIC_RELAXED) % VKN_WK_N]);
        else snprintf(age, sizeof age, "never written");
        LOG("[vkn] ghostwatch [fast33] watch %u (%s): id %u serial %#llx storage %p+%#llx, image #%llx %s; watched since frame %u", i, w->why, w->id,
            (unsigned long long)w->serial, (const void *)w->lo, (unsigned long long)(w->hi - w->lo), (unsigned long long)(im ? im->tag : 0), age, w->frame);
    }
    char b[1800]; int k = 0, lines = 0;
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < g_nev; i++) {
        const gev *e = &g_ev[i];
        const int w_ = snprintf(b + k, sizeof b - (size_t)k, "%s%s%s%s [w%d] %s %#llx+%#llx x%llu (frames %u..%u)", k ? "; " : "", k_ev[e->ev],
                                e->ev == ETR_GW_IMG ? " " : "", e->ev == ETR_GW_IMG ? k_wk[e->sub % VKN_WK_N] : "", e->w, ctxn(e->ctx), (unsigned long long)e->who,
                                (unsigned long long)e->n, (unsigned long long)e->count, e->f0, e->f1);
        if (w_ > 0) k += w_;
        if (k > (int)sizeof b - 260 || i + 1 == g_nev) { LOG("[vkn] ghostwatch [fast33] events (%u kinds, %llu since the watch began, dropped %llu): %s", g_nev,
                                                             (unsigned long long)ev, (unsigned long long)atomic_load(&c_dropped), b); k = 0; b[0] = 0; if (++lines >= 6) break; }
    }
    const uint32_t ne = g_nev;
    pthread_mutex_unlock(&g_mu);
    if (!ne) LOG("[vkn] ghostwatch [fast33] events: none since the watch began (nothing over the watched storage was written, made, filled or freed)");
}
uint64_t etr_vkn_ghost_stat(const char *s) {
    if (!strcmp(s, "watches")) return atomic_load(&g_nw);
    if (!strcmp(s, "events")) return atomic_load(&c_events);
    if (!strcmp(s, "full")) return atomic_load(&c_full);
    if (!strcmp(s, "dropped")) return atomic_load(&c_dropped);
    if (!strcmp(s, "kinds")) { pthread_mutex_lock(&g_mu); const uint64_t v = g_nev; pthread_mutex_unlock(&g_mu); return v; }
    if (!strncmp(s, "ev.", 3)) { const int i = atoi(s + 3); return i >= 0 && i < ETR_GW_N ? atomic_load(&c_ev[i]) : 0; }
    return 0;
}
void etr_vkn_ghost_test_reset(int level) {
    pthread_mutex_lock(&g_mu);
    memset(g_w, 0, sizeof g_w); atomic_store(&g_nw, 0); memset(g_ev, 0, sizeof g_ev); g_nev = g_told = 0;
    for (int i = 0; i < IDS; i++) atomic_store(&g_ids[i], 0);
    atomic_store(&g_nids, 0);
    for (int i = 0; i < ETR_GW_N; i++) atomic_store(&c_ev[i], 0);
    atomic_store(&c_events, 0); atomic_store(&c_full, 0); atomic_store(&c_dropped, 0); g_census_seen = 0; g_census_n = 0;
    pthread_mutex_unlock(&g_mu);
    g_level = level;
}
#endif
