// [ETERNAL route B, ghost6 29.11] DM_VK_NATIVE_LOADCLEAR - render targets of the previous map cleared once at every level load
// (docs/GHOST_MAP_HANDOFF_2026-11-28.md, «ghost6» / «ghost6b»). The ghost: on the first seconds of a level the gate shows the save-slot
// menu's frame (Doomguy on the sky) until the door moves or the automap redraws. The level reads images the menu wrote ~2000 frames
// before (stale census [pic29]). The old path shows no ghost; the exact cause of the difference is not found yet. The owner asked
// (29.11 «призрака почини») for the pragmatic fix: at each level load nothing the previous map rendered may reach the new one.
//
// ghost6 (phone g6-1-lc1): clearing the scene-size targets (TAA history #1e16 / #1e67, #38, #270, #1eb8, #124d, G-buffer, velocity: 11
// images 1280x720) did NOT remove the ghost - the menu's picture sits in an image of another size / kind (the candidates:
// an environment / reflection probe, the 1024x512 #33 that LIGHTATLAS writes rarely and EMISSIVE reads, half-size targets, arrays, cubes).
// ghost6b: DM_VK_NATIVE_LOADCLEAR -
//   1 (default at DM_VK_NATIVE=1) WIDE: every GPU-written colour image (render target or storage image of a recording: vkn_img.gpu_written;
//     any size, 2D / array / cube / 3D, every level and layer) whose last write is AFTER the previous level-load anchor (= written by the
//     map being left - the menu) and NOT in the last 4 frames (the loading screen's own GUI targets stay); the first anchor (boot -> shell)
//     only notes its frame (what boot made - lookup tables - is never touched);
//   2 the ghost6 rule: the colour targets that scene contexts (DEPTH_OCCLUSION 5 .. POST_PROCESS_GUI 11) set, of OPAQUE's target size;
//   0 off (targets keep the menu's content across the load).
// The clear goes into the frame prologue (vkn_mtf_prologue: before every context buffer of the next submit, so before the level's first
// frame): rest -> TRANSFER_DST, vkCmdClearColorImage to zero (black / no motion / no history - what a fresh image holds), back to rest.
// Depth / stencil, compressed and non-TRANSFER_DST images are never touched (named as skipped). Found by creation descriptor and writer,
// never by run tags. Lines: one summary per load, then the cleared images (tag, size, kind, format, levels / layers, last writer, age),
// and for DM_VK_NATIVE_LOADCLEAR_WATCH (600) frames after the load every texture binding that samples a cleared image is counted
// (hle_etr_vkn_stale.c calls etr_vkn_loadclr_read: draws / dispatches binding it as a texture, not the bindless heap): one line per read
// image at the window's end - its readers (contexts, up to 4 program keys, the gate glass cb7e869856ee86af named) - so the image that
// held the menu's picture is the one the glass (or whatever draws the ghost) reads.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_loadclr.h"

long long dm_anchor_get(int kind, int n) __attribute__((weak));   // hle_eternal_ui.c: kind 1 = load; n 0 = how many so far
uint32_t etr_vkn_tex_lclr_imgs(struct vkn_img **out, uint32_t cap, int wide) __attribute__((weak));
#pragma weak vkn_img_grp_newer   // [3.1 29.11] (vkn_heap.c; weak: test lists without it)

#define RLX memory_order_relaxed
enum { CTX_FIRST = 5, CTX_LAST = 11, CTX_OPAQUE = 7, CTX_N = 13, RECENT = 4, CAP = 192, LIST = 4096, KEYS = 4 };
static const char *const k_ctx[CTX_N] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                         "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_wk[VKN_WK_N] = {"?", "pass", "clear", "storage (draw)", "storage (dispatch)", "alias copy"};
static const uint64_t GLASS = 0xcb7e869856ee86afull;
static int g_on = -1, g_mode;                    // g_mode 1 wide / 2 scene size
static uint32_t g_watch_frames = 600;
static _Atomic uint32_t g_sw, g_sh;               // the scene's size (OPAQUE's first colour target)
static long long g_loads_seen;                    // anchors handled (present thread only)
static uint32_t g_prev_load_frame;                // the frame of the previous anchor (0 = none yet)
static _Atomic uint64_t c_events, c_cleared, c_recent, c_size, c_notready, c_marked, c_old, c_reads, c_newer;
// the readers watch: entry i <-> vkn_img.lclr_w = i + 1 (the image pointer checked on every record: lclr_w of an image of an older load)
typedef struct { _Atomic(const vkn_img *) im; uint64_t tag; uint32_t w, h, layers, levels; int fmt; _Atomic uint32_t ctxs; _Atomic uint64_t draws, disp; _Atomic uint64_t key[KEYS]; } went;
static went g_w[CAP]; static _Atomic uint32_t g_nw; static _Atomic int g_watch; static uint32_t g_watch_end;

int etr_vkn_loadclr_install(void) {
    if (g_on < 0) {
        const char *e = getenv("DM_VK_NATIVE_LOADCLEAR");
        g_mode = e && *e ? atoi(e) : 1; if (g_mode < 0 || g_mode > 2) g_mode = 1;
        g_on = g_mode != 0;
        const char *w = getenv("DM_VK_NATIVE_LOADCLEAR_WATCH"); if (w && *w && atoi(w) >= 0) g_watch_frames = (uint32_t)atoi(w);
        g_loads_seen = dm_anchor_get ? dm_anchor_get(1, 0) : -1; if (g_loads_seen < 0) g_loads_seen = 0;
        LOG("[vkn] loadclear [ghost6b 29.11]: DM_VK_NATIVE_LOADCLEAR=%d (%s), readers watched %u frames after a load (DM_VK_NATIVE_LOADCLEAR_WATCH)%s", g_mode,
            g_mode == 1 ? "WIDE: at each level load after the first every GPU-written colour image written since the previous load and not in the last 4 frames is cleared to zero in the frame prologue"
            : g_mode == 2 ? "ghost6: the scene's colour targets of OPAQUE's size not written in the last 4 frames are cleared at each level load"
                          : "off: targets keep the menu's content across a level load (fast43)",
            g_watch_frames, g_on && !dm_anchor_get ? "; NO load anchor in this build: never fires" : "");
    }
    return g_on;
}
int etr_vkn_loadclr_on(void) { return g_on > 0; }

void etr_vkn_loadclr_target(vkn_img *im, int ctx, int idx) {
    if (g_on <= 0 || !im || ctx < CTX_FIRST || ctx > CTX_LAST) return;
    if (!__atomic_load_n(&im->lclr, __ATOMIC_RELAXED)) { __atomic_store_n(&im->lclr, 1, __ATOMIC_RELAXED); atomic_fetch_add_explicit(&c_marked, 1, RLX); }
    if (ctx == CTX_OPAQUE && idx == 0) {
        if (atomic_load_explicit(&g_sw, RLX) != im->d.w) atomic_store_explicit(&g_sw, im->d.w, RLX);
        if (atomic_load_explicit(&g_sh, RLX) != im->d.h) atomic_store_explicit(&g_sh, im->d.h, RLX);
    }
}

void etr_vkn_loadclr_read(const vkn_img *im, int ctx, int compute, uint64_t key) {
    if (!atomic_load_explicit(&g_watch, RLX)) return;
    const uint32_t w = __atomic_load_n(&im->lclr_w, __ATOMIC_RELAXED);
    if (!w || w > atomic_load_explicit(&g_nw, memory_order_acquire)) return;
    went *e = &g_w[w - 1];
    if (atomic_load_explicit(&e->im, RLX) != im) return;   // an image of an older load's watch
    atomic_fetch_add_explicit(&c_reads, 1, RLX);
    atomic_fetch_add_explicit(compute ? &e->disp : &e->draws, 1, RLX);
    if (ctx >= 0 && ctx < CTX_N) { const uint32_t b = 1u << ctx; if (!(atomic_load_explicit(&e->ctxs, RLX) & b)) atomic_fetch_or_explicit(&e->ctxs, b, RLX); }
    if (!key) return;
    for (int i = 0; i < KEYS; i++) {
        uint64_t k = atomic_load_explicit(&e->key[i], RLX);
        if (k == key) return;
        if (!k && atomic_compare_exchange_strong_explicit(&e->key[i], &k, key, RLX, RLX)) return;
        if (k == key) return;
    }
}

static const char *kind_of(const vkn_img *im, char *b, size_t n) {
    if (im->d.type == VK_IMAGE_TYPE_3D) snprintf(b, n, "3D x%u", im->d.d);
    else if (im->d.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) snprintf(b, n, im->d.layers > 6 ? "cube array (%u layers)" : "cube", im->d.layers);
    else if (im->d.layers > 1) snprintf(b, n, "2D array (%u layers)", im->d.layers);
    else snprintf(b, n, "2D");
    return b;
}

typedef struct { vkn_img *im[CAP]; uint32_t n; } clr_arg;
static void rec_fn(VkCommandBuffer cb, void *arg) {   // inside vkn_mtf_prologue (the frame queue's lock is held)
    const clr_arg *a = arg;
    for (uint32_t i = 0; i < a->n; i++) {
        vkn_img *im = a->im[i]; const VkImageLayout rest = vkn_rp_rest(im);
        const VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->d.levels, 0, im->d.layers};
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                                  .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = rest, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img, .subresourceRange = sr};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        const VkClearColorValue z = {{0, 0, 0, 0}};
        vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = rest;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    }
}

uint32_t etr_vkn_loadclr_run(uint32_t frame, vkn_img *const *imgs, uint32_t n, uint32_t load_n) {
    if (g_on <= 0) return 0;
    atomic_fetch_add_explicit(&c_events, 1, RLX);
    const int wide = g_mode == 1;
    const uint32_t now = frame + 1, since = g_prev_load_frame + 1;   // stamps are frame + 1 (vkn_img_stamp_by)
    const int first = wide && !g_prev_load_frame;                     // boot -> shell: only the baseline
    g_prev_load_frame = frame ? frame : 1;
    uint32_t sw = atomic_load_explicit(&g_sw, RLX), sh = atomic_load_explicit(&g_sh, RLX); const int from_opaque = sw && sh;
    if (!wide && !from_opaque) for (uint32_t i = 0; i < n; i++) {   // no OPAQUE pass yet: the largest marked colour image
        const vkn_img *im = imgs[i]; if (!im || vkn_fmt_is_depth(im->d.format)) continue;
        if ((uint64_t)im->d.w * im->d.h > (uint64_t)sw * sh) { sw = im->d.w; sh = im->d.h; }
    }
    clr_arg a; a.n = 0;
    uint32_t recent = 0, size = 0, notready = 0, depth = 0, old = 0, newer = 0;
    for (uint32_t i = 0; i < n && !first; i++) {
        vkn_img *im = imgs[i]; if (!im) continue;
        if (vkn_fmt_is_depth(im->d.format)) { depth++; continue; }
        if (!wide && (im->d.w != sw || im->d.h != sh || im->d.type != VK_IMAGE_TYPE_2D)) { size++; continue; }
        const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
        if (lw && now - lw < RECENT) { recent++; continue; }   // written lately: the loading screen's own (or a level frame already)
        if (wide && (!lw || (int32_t)(lw - since) < 0)) { old++; continue; }   // not written since the previous load: boot's / an older map's, kept
        // [3.1 29.11] shared target memory (DM_VK_NATIVE_RTALIAS): an image whose bytes another image wrote later holds nothing of its own any
        // more (as on the Switch); clearing it would wipe the newer one's content - only the newest writer of the bytes is cleared
        if (im->grp && vkn_img_grp_newer && vkn_img_grp_newer(im)) { newer++; continue; }
        if (!im->bound || __atomic_load_n(&im->rp_state, __ATOMIC_ACQUIRE) != 2 || vkn_fmt_is_compressed(im->d.format) || !(im->d.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { notready++; continue; }
        int dup = 0; for (uint32_t j = 0; j < a.n; j++) if (a.im[j] == im) dup = 1;
        if (dup || a.n >= CAP) continue;
        a.im[a.n++] = im;
    }
    const int ok = a.n ? vkn_mtf_prologue(rec_fn, &a) == 0 : 1;
    const uint32_t done = ok ? a.n : 0;
    // the watch of this load: entries for what was cleared (the earlier load's entries are dropped: their images fail the pointer check)
    atomic_store(&g_watch, 0); atomic_store_explicit(&g_nw, 0, memory_order_release);
    for (uint32_t i = 0; i < done; i++) {
        went *e = &g_w[i]; vkn_img *im = a.im[i];
        e->tag = im->tag; e->w = im->d.w; e->h = im->d.h; e->layers = im->d.layers; e->levels = im->d.levels; e->fmt = (int)im->d.format;
        atomic_store(&e->ctxs, 0); atomic_store(&e->draws, 0); atomic_store(&e->disp, 0); for (int k = 0; k < KEYS; k++) atomic_store(&e->key[k], 0);
        atomic_store_explicit(&e->im, im, RLX);
        __atomic_store_n(&im->lclr_w, (uint8_t)(i < 255 ? i + 1 : 0), __ATOMIC_RELAXED);
    }
    atomic_store_explicit(&g_nw, done < 255 ? done : 255, memory_order_release);
    if (done && g_watch_frames) { g_watch_end = frame + g_watch_frames; atomic_store(&g_watch, 1); }
    // the lines (before the stamps: the age is the menu's)
    LOG("[vkn] loadclear [ghost6b 29.11]: level load #%u at frame %u: %s%s%u colour image(s) cleared to zero in the frame prologue (%s); skipped: written in the last %d frames %u, "
        "not written since the previous load (frame %u) %u, other size %u, depth %u, not clearable / not in its resting layout yet %u, shared memory another image wrote later %u (of %u %s); DM_VK_NATIVE_LOADCLEAR=%d",
        load_n, frame, first ? "the first load (boot -> shell): baseline only, " : "", ok ? "" : "PROLOGUE REFUSED, ", done,
        wide ? "wide: every GPU-written colour image the previous map wrote" : "the scene's size", RECENT, recent, since - 1, old, size, depth, notready, newer, n,
        wide ? "GPU-written images" : "marked targets", g_mode);
    if (!wide) LOG("[vkn] loadclear [ghost6b 29.11]:   the scene's size %ux%u (%s)", sw, sh, from_opaque ? "OPAQUE's target" : "the largest marked");
    char b[1000]; int k = 0; b[0] = 0;
    for (uint32_t i = 0; i < done; i++) {
        const vkn_img *im = a.im[i]; const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED); char kd[40];
        const int c = (int)__atomic_load_n(&im->wctx, __ATOMIC_RELAXED) - 1, wk = __atomic_load_n(&im->wkind, __ATOMIC_RELAXED);
        k += snprintf(b + k, sizeof b - (size_t)k, " #%llx %ux%u %s fmt %d levels %u, by %s %s %u frames before;", (unsigned long long)im->tag, im->d.w, im->d.h,
                      kind_of(im, kd, sizeof kd), (int)im->d.format, im->d.levels, c >= 0 && c < CTX_N ? k_ctx[c] : "?", wk < VKN_WK_N ? k_wk[wk] : "?", lw ? now - lw : 0);
        if (k > (int)sizeof b - 160 || i + 1 == done) { LOG("[vkn] loadclear [ghost6b 29.11]:   cleared:%s", b); k = 0; b[0] = 0; }
    }
    if (ok) for (uint32_t i = 0; i < a.n; i++) vkn_img_stamp_by(a.im[i], -1, VKN_WK_CLEAR);
    atomic_fetch_add_explicit(&c_cleared, done, RLX); atomic_fetch_add_explicit(&c_recent, recent, RLX); atomic_fetch_add_explicit(&c_old, old, RLX);
    atomic_fetch_add_explicit(&c_size, size, RLX); atomic_fetch_add_explicit(&c_notready, notready, RLX); atomic_fetch_add_explicit(&c_newer, newer, RLX);
    return done;
}

static void watch_report(uint32_t frame) {
    atomic_store(&g_watch, 0);
    const uint32_t n = atomic_load(&g_nw); uint32_t unread = 0;
    for (uint32_t i = 0; i < n; i++) {
        went *e = &g_w[i]; const uint64_t d = atomic_load(&e->draws), s = atomic_load(&e->disp);
        if (!d && !s) { unread++; continue; }
        char cx[200] = "", ks[120] = ""; int q = 0, glass = 0; const uint32_t m = atomic_load(&e->ctxs);
        for (int c = 0; c < CTX_N; c++) if (m & (1u << c)) q += snprintf(cx + q, sizeof cx - (size_t)q, " %s", k_ctx[c]);
        q = 0; for (int j = 0; j < KEYS; j++) { const uint64_t kk = atomic_load(&e->key[j]); if (!kk) break; if (kk == GLASS) glass = 1;
            q += snprintf(ks + q, sizeof ks - (size_t)q, " %016llx", (unsigned long long)kk); }
        LOG("[vkn] loadclear [ghost6b 29.11]:   read after the load (frames up to %u): #%llx %ux%u fmt %d layers %u levels %u - draws %llu, dispatches %llu, by%s; keys%s%s", frame,
            (unsigned long long)e->tag, e->w, e->h, e->fmt, e->layers, e->levels, (unsigned long long)d, (unsigned long long)s, cx[0] ? cx : " ?", ks[0] ? ks : " -",
            glass ? " <- THE GATE GLASS cb7e869856ee86af reads it" : "");
    }
    LOG("[vkn] loadclear [ghost6b 29.11]: readers watch over at frame %u: %u cleared image(s) read through texture bindings, %u not read (%llu reads)", frame, n - unread, unread,
        (unsigned long long)atomic_load(&c_reads));
}

void etr_vkn_loadclr_frame(uint64_t frame) {
    if (g_on <= 0) return;
    if (atomic_load_explicit(&g_watch, RLX) && (int32_t)((uint32_t)frame - g_watch_end) >= 0) watch_report((uint32_t)frame);
    if (!dm_anchor_get) return;
    const long long c = dm_anchor_get(1, 0);
    if (c <= g_loads_seen) return;
    g_loads_seen = c;
    static vkn_img *list[LIST];   // the present thread only
    const uint32_t n = etr_vkn_tex_lclr_imgs ? etr_vkn_tex_lclr_imgs(list, LIST, g_mode == 1) : 0;
    etr_vkn_loadclr_run((uint32_t)frame, list, n, (uint32_t)c);
}

void etr_vkn_loadclr_test_reset(int mode) {
    g_mode = mode; g_on = mode != 0; g_loads_seen = 0; g_prev_load_frame = 0; atomic_store(&g_sw, 0); atomic_store(&g_sh, 0);
    atomic_store(&g_watch, 0); atomic_store(&g_nw, 0); g_watch_frames = 600;
    atomic_store(&c_events, 0); atomic_store(&c_cleared, 0); atomic_store(&c_recent, 0); atomic_store(&c_size, 0); atomic_store(&c_notready, 0); atomic_store(&c_marked, 0);
    atomic_store(&c_old, 0); atomic_store(&c_reads, 0); atomic_store(&c_newer, 0);
}
uint64_t etr_vkn_loadclr_stat(const char *w) {
    if (!strcmp(w, "events")) return atomic_load(&c_events);
    if (!strcmp(w, "cleared")) return atomic_load(&c_cleared);
    if (!strcmp(w, "recent")) return atomic_load(&c_recent);
    if (!strcmp(w, "old")) return atomic_load(&c_old);
    if (!strcmp(w, "size")) return atomic_load(&c_size);
    if (!strcmp(w, "notready")) return atomic_load(&c_notready);
    if (!strcmp(w, "marked")) return atomic_load(&c_marked);
    if (!strcmp(w, "reads")) return atomic_load(&c_reads);
    if (!strcmp(w, "newer")) return atomic_load(&c_newer);
    if (!strcmp(w, "watch")) return (uint64_t)atomic_load(&g_watch);
    if (!strcmp(w, "scene_w")) return atomic_load(&g_sw);
    if (!strcmp(w, "scene_h")) return atomic_load(&g_sh);
    return 0;
}
uint64_t etr_vkn_loadclr_reader(uint32_t i, int what) {   // tests: watch entry i - 0 draws, 1 dispatches, 2 context mask, 3 first key
    if (i >= atomic_load(&g_nw)) return 0;
    return what == 0 ? atomic_load(&g_w[i].draws) : what == 1 ? atomic_load(&g_w[i].disp) : what == 2 ? atomic_load(&g_w[i].ctxs) : atomic_load(&g_w[i].key[0]);
}
#endif
