// [ETERNAL route B, ghost6 29.11] DM_VK_NATIVE_LOADCLEAR - the scene's colour targets cleared once at every level load
// (docs/GHOST_MAP_HANDOFF_2026-11-28.md, «ghost6»). The ghost: on the first frames of a level the gate glass (EMISSIVE_BLEND
// cb7e869856ee86af into #38) refracts the TAA output of the previous frame (#1e16 / #1e67, ping-pong), and on the first level frame that
// is still the save-slot menu's frame (written ~2000 frames before, across the load); the loop «glass reads the last TAA output -> TAA ->
// next output» keeps the menu's Doomguy in the gate until the door moves or the automap redraws everything. The same census (stale
// [pic29]) shows more targets the menu wrote and the level reads before writing them: #38, #1eb8, #124d, ... The old path shows no ghost
// although its history holds the menu frame too (proven in the handoff); the exact cause of that difference is not found yet. This is
// the pragmatic fix the owner asked for (29.11 «призрака почини»): at each level load nothing of the previous map may be on screen, as
// after the engine's own camera cut.
//
// Rule: SetRenderTargets in a scene context (DEPTH_OCCLUSION 5 .. POST_PROCESS_GUI 11) marks each colour target (vkn_img.lclr); the
// scene's size is that of OPAQUE's (7) first colour target (else the largest marked image). At every present the level-load anchor
// (idLoadScreen::LevelLoadCompleted, hle_eternal_ui.c dm_anchor_get; the Printf hook is installed for this when the switch is on) is
// polled; a new one clears, in the frame prologue (vkn_mtf_prologue: before every context buffer of the next submit, so before the
// level's first frame), every marked colour image of the scene's size that is bound, in its resting layout already, clearable
// (TRANSFER_DST, not compressed) and NOT written in the last 4 frames (the loading screen's own GUI target stays as it is): to zero,
// which is black / no motion / no history - what a fresh target holds; whole image, every level and layer; then back to its resting
// layout. The images are found by their creation descriptor (size, format, usage) and their writers, never by run tags. Depth images are
// never touched. One line per load names every image cleared (tag, format, age) and what was skipped and why.
// DM_VK_NATIVE_LOADCLEAR: 1 (default at DM_VK_NATIVE=1) / 0 off (the old behaviour: targets keep the menu's content across the load).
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
uint32_t etr_vkn_tex_lclr_imgs(struct vkn_img **out, uint32_t cap) __attribute__((weak));

#define RLX memory_order_relaxed
enum { CTX_FIRST = 5, CTX_LAST = 11, CTX_OPAQUE = 7, RECENT = 4, CAP = 64 };
static int g_on = -1;
static _Atomic uint32_t g_sw, g_sh;               // the scene's size (OPAQUE's first colour target)
static long long g_loads_seen;                    // anchors handled (present thread only)
static _Atomic uint64_t c_events, c_cleared, c_recent, c_size, c_notready, c_marked;

int etr_vkn_loadclr_install(void) {
    if (g_on < 0) {
        const char *e = getenv("DM_VK_NATIVE_LOADCLEAR");
        g_on = e && *e ? atoi(e) != 0 : 1;
        g_loads_seen = dm_anchor_get ? dm_anchor_get(1, 0) : -1; if (g_loads_seen < 0) g_loads_seen = 0;
        LOG("[vkn] loadclear [ghost6 29.11]: DM_VK_NATIVE_LOADCLEAR=%d (%s)%s", g_on,
            g_on ? "at each level load (LevelLoadCompleted) the scene's colour targets not written in the last 4 frames are cleared to zero in the frame prologue, before the level's first frame"
                 : "off: the scene's targets keep the menu's content across a level load (fast43)",
            g_on && !dm_anchor_get ? "; NO load anchor in this build: never fires" : "");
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
    uint32_t sw = atomic_load_explicit(&g_sw, RLX), sh = atomic_load_explicit(&g_sh, RLX); const int from_opaque = sw && sh;
    if (!from_opaque) for (uint32_t i = 0; i < n; i++) {   // no OPAQUE pass yet: the largest marked colour image
        const vkn_img *im = imgs[i]; if (!im || vkn_fmt_is_depth(im->d.format)) continue;
        if ((uint64_t)im->d.w * im->d.h > (uint64_t)sw * sh) { sw = im->d.w; sh = im->d.h; }
    }
    const uint32_t now = frame + 1;   // the stamp of this frame (vkn_img_stamp_by: frame + 1)
    clr_arg a; a.n = 0;
    uint32_t recent = 0, size = 0, notready = 0, depth = 0;
    char b[2400]; int k = 0; b[0] = 0;
    for (uint32_t i = 0; i < n; i++) {
        vkn_img *im = imgs[i]; if (!im) continue;
        if (vkn_fmt_is_depth(im->d.format)) { depth++; continue; }
        if (im->d.w != sw || im->d.h != sh || im->d.type != VK_IMAGE_TYPE_2D) { size++; continue; }
        const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
        if (lw && now - lw < RECENT) { recent++; continue; }   // written lately: the loading screen's own (or a level frame already)
        if (!im->bound || __atomic_load_n(&im->rp_state, __ATOMIC_ACQUIRE) != 2 || vkn_fmt_is_compressed(im->d.format) || !(im->d.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { notready++; continue; }
        int dup = 0; for (uint32_t j = 0; j < a.n; j++) if (a.im[j] == im) dup = 1;
        if (dup || a.n >= CAP) continue;
        a.im[a.n++] = im;
        if (k < (int)sizeof b - 120) {
            if (lw) k += snprintf(b + k, sizeof b - (size_t)k, " #%llx fmt %d (written %u frames before)", (unsigned long long)im->tag, (int)im->d.format, now - lw);
            else k += snprintf(b + k, sizeof b - (size_t)k, " #%llx fmt %d (never written)", (unsigned long long)im->tag, (int)im->d.format);
        }
    }
    int ok = a.n ? vkn_mtf_prologue(rec_fn, &a) == 0 : 1;
    if (ok) for (uint32_t i = 0; i < a.n; i++) vkn_img_stamp_by(a.im[i], -1, VKN_WK_CLEAR);
    const uint32_t done = ok ? a.n : 0;
    atomic_fetch_add_explicit(&c_cleared, done, RLX); atomic_fetch_add_explicit(&c_recent, recent, RLX);
    atomic_fetch_add_explicit(&c_size, size, RLX); atomic_fetch_add_explicit(&c_notready, notready, RLX);
    LOG("[vkn] loadclear [ghost6 29.11]: level load #%u at frame %u: %s%u colour target(s) of the scene's size %ux%u (%s) cleared to zero in the frame prologue:%s; "
        "skipped: written in the last %d frames %u, other size %u, depth %u, not clearable / not in its resting layout yet %u (of %u marked); DM_VK_NATIVE_LOADCLEAR=1",
        load_n, frame, ok ? "" : "PROLOGUE REFUSED, ", done, sw, sh, from_opaque ? "OPAQUE's target" : "the largest marked", a.n ? b : " none", RECENT, recent, size, depth, notready, n);
    return done;
}

void etr_vkn_loadclr_frame(uint64_t frame) {
    if (g_on <= 0 || !dm_anchor_get) return;
    const long long c = dm_anchor_get(1, 0);
    if (c <= g_loads_seen) return;
    g_loads_seen = c;
    static vkn_img *list[1024];   // the present thread only
    const uint32_t n = etr_vkn_tex_lclr_imgs ? etr_vkn_tex_lclr_imgs(list, 1024) : 0;
    etr_vkn_loadclr_run((uint32_t)frame, list, n, (uint32_t)c);
}

void etr_vkn_loadclr_test_reset(int on) {
    g_on = on; g_loads_seen = 0; atomic_store(&g_sw, 0); atomic_store(&g_sh, 0);
    atomic_store(&c_events, 0); atomic_store(&c_cleared, 0); atomic_store(&c_recent, 0); atomic_store(&c_size, 0); atomic_store(&c_notready, 0); atomic_store(&c_marked, 0);
}
uint64_t etr_vkn_loadclr_stat(const char *w) {
    if (!strcmp(w, "events")) return atomic_load(&c_events);
    if (!strcmp(w, "cleared")) return atomic_load(&c_cleared);
    if (!strcmp(w, "recent")) return atomic_load(&c_recent);
    if (!strcmp(w, "size")) return atomic_load(&c_size);
    if (!strcmp(w, "notready")) return atomic_load(&c_notready);
    if (!strcmp(w, "marked")) return atomic_load(&c_marked);
    if (!strcmp(w, "scene_w")) return atomic_load(&g_sw);
    if (!strcmp(w, "scene_h")) return atomic_load(&g_sh);
    return 0;
}
#endif
