// [ETERNAL route B, ghost 27.11] DM_VK_NATIVE_DRAWDUMP_RT=<image tags, hex, comma separated, up to 4> (default off): one whole frame
// every 10 s, everything that frame does to the listed images, one line each (at most 240 a window):
//   pass begin   - context, the set (listed images marked *), each attachment's load op (LOAD / CLEAR + value), the render area (and
//                  whether the 4.2 plan narrowed it), clear-only, a grow reopen;
//   pass end     - why (vkn_rp_why_name);
//   clears       - in a pass (vkCmdClearAttachments: rectangle, value), remembered (the pass not begun yet), run as an image clear, and a
//                  remembered clear REPLACED by a later one that does not cover it (DM_VK_NATIVE_GHOST: run first / lost);
//   draws        - into a set holding a listed image (hle_etr_vkn_draw.c builds the line: program keys, viewport, scissor, state word,
//                  every texture binding -> id -> our image with its last writer and age).
// The images route B writes otherwise (copies, blits, resolves) do not exist here: the game calls none of those NVN entries (ETR-MAP-3).
// Plus a picture of every listed image seen that frame, taken right before the first END_FRAME draw (the composite reads #270 / #2c1
// there): level 0 blitted NEAREST into 320x180 RGBA8 (HDR clamps to 0..1), read back 8 presents later and written as
// <DM_VK_NATIVE_DUMP_DIR | DM_RUNTIME_DIR | dm>/vkn_ghost_<window>_<tag>_<w>x<h>_f<format>.ppm (colour) + _a.pgm (alpha).
// The old path's twin: DM_GFX_DRAWDUMP_RT (xbg_game.cpp, namespace rtdump: passes, clears, draws by NVN serial; no pictures).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_rtdump.h"

#define RLX memory_order_relaxed
enum { RT_MAX = 4, LINES = 240, PW = 320, PH = 180, PB = PW * PH * 4, READ_AFTER = 8 };
static const char *const k_ctx[13] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                      "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_kind[VKN_RP_EV_N] = {"pass begin", "pass end", "clear in the pass", "clear as an image clear", "clear remembered", "remembered clear REPLACED"};
static uint64_t g_tag[RT_MAX]; static int g_n;
static _Atomic uint32_t g_cap;            // the frame (vkn_img_frame) being dumped, 0 = none
static _Atomic uint64_t g_next_ns, g_lines; static _Atomic int g_left; static _Atomic uint32_t g_window;
static _Atomic(vkn_img *) g_seen[RT_MAX]; static _Atomic int g_snap;   // the listed images met in the dumped frame; the picture taken
static char g_dir[256];
static uint64_t g_period_ns = 10000000000ull;   // [28.11] DM_VK_NATIVE_DRAWDUMP_RT_MS (10000): the window period (250: every frame of the first seconds of a level)

static const char *cx(uint32_t c) { return c < 13 ? k_ctx[c] : "?"; }
static int slot_of(const vkn_img *im) { if (!im) return -1; for (int i = 0; i < g_n; i++) if (im->tag == g_tag[i]) return i; return -1; }
int etr_vkn_rtdump_listed(const vkn_img *im) { return slot_of(im) >= 0; }
int etr_vkn_rtdump_on(void) { return g_n > 0; }
uint64_t etr_vkn_rtdump_lines(void) { return atomic_load(&g_lines); }
// the window: armed every 10 s for the NEXT frame (a whole one)
static int capturing(void) {
    const uint32_t f = vkn_img_frame(), c = atomic_load_explicit(&g_cap, RLX);
    if (c && f == c) return 1;
    if (c && f < c) return 0;
    const uint64_t now = vkn_now_ns(); uint64_t nx = atomic_load_explicit(&g_next_ns, RLX);
    if (now >= nx && atomic_compare_exchange_strong(&g_next_ns, &nx, now + g_period_ns)) {
        for (int i = 0; i < RT_MAX; i++) atomic_store(&g_seen[i], NULL);
        atomic_store(&g_snap, 0); atomic_store(&g_left, LINES); atomic_fetch_add(&g_window, 1);
        atomic_store(&g_cap, f + 1);
        LOG("[vkn] rtdump [ghost 27.11] window %u: frame %u (DM_VK_NATIVE_DRAWDUMP_RT, %d image(s); DM_VK_NATIVE_GHOST=%d)", atomic_load(&g_window), f + 1, g_n, vkn_rp_ghost());
    }
    return 0;
}
static int take(void) { if (atomic_fetch_sub(&g_left, 1) <= 0) return 0; atomic_fetch_add(&g_lines, 1); return 1; }
static void seen(vkn_img *im) { const int s = slot_of(im); if (s >= 0) atomic_store(&g_seen[s], im); }
static int set_str(char *b, int cap, const vkn_rp_ev *e) {
    int k = 0;
    for (uint32_t i = 0; i <= VKN_RP_COLORS; i++) {
        if (i == e->natt && i < VKN_RP_COLORS) i = VKN_RP_COLORS;
        const vkn_img *im = e->img[i]; if (!im) continue;
        k += snprintf(b + k, (size_t)(cap - k), "%s%s#%llx%s %ux%u f%d", k ? ", " : "", i == VKN_RP_COLORS ? "depth " : "", (unsigned long long)im->tag, slot_of(im) >= 0 ? "*" : "",
                      im->d.w, im->d.h, (int)im->d.format);
        if (k >= cap - 1) return cap - 1;
    }
    return k;
}
static void cv_str(char *b, size_t n, const VkClearValue *v, int depth) {
    if (depth) snprintf(b, n, "depth %g stencil %u", (double)v->depthStencil.depth, v->depthStencil.stencil);
    else snprintf(b, n, "%g %g %g %g", (double)v->color.float32[0], (double)v->color.float32[1], (double)v->color.float32[2], (double)v->color.float32[3]);
}
static void on_ev(const vkn_rp_ev *e) {
    if (!capturing()) return;
    int hit = 0;
    if (e->kind == VKN_RP_EV_BEGIN || e->kind == VKN_RP_EV_END) { for (uint32_t i = 0; i <= VKN_RP_COLORS; i++) if (slot_of(e->img[i]) >= 0) { hit = 1; seen(e->img[i]); } }
    else { const vkn_img *im = e->att < VKN_RP_COLORS ? (e->att < e->natt ? e->img[e->att] : NULL) : e->img[VKN_RP_COLORS]; if (slot_of(im) >= 0) { hit = 1; seen((vkn_img *)im); } }
    if (!hit || !take()) return;
    char b[1400], s[600], v[96]; int k = 0;
    set_str(s, sizeof s, e);
    k += snprintf(b + k, sizeof b - (size_t)k, "[vkn] rtdump [ghost 27.11] %s ctx %s: set %s", k_kind[e->kind], cx(e->ctx), s);
    if (e->kind == VKN_RP_EV_BEGIN) {
        k += snprintf(b + k, sizeof b - (size_t)k, "; area %d,%d %ux%u of %ux%u%s%s%s; load", e->area.offset.x, e->area.offset.y, e->area.extent.width, e->area.extent.height, e->w, e->h,
                      e->narrowed ? " (NARROWED by the 4.2 plan)" : "", e->clear_only ? ", clear-only" : "", e->grow ? ", grow reopen" : "");
        for (uint32_t i = 0; i < e->natt && i < VKN_RP_COLORS && k < (int)sizeof b - 120; i++) {
            if (!e->img[i]) continue;
            if (e->load[i]) { cv_str(v, sizeof v, &e->lv[i], 0); k += snprintf(b + k, sizeof b - (size_t)k, " c%u CLEAR(%s)", i, v); }
            else k += snprintf(b + k, sizeof b - (size_t)k, " c%u LOAD", i);
        }
        if (e->img[VKN_RP_COLORS] && k < (int)sizeof b - 120) k += snprintf(b + k, sizeof b - (size_t)k, " depth %s stencil %s", e->load[VKN_RP_COLORS] & 1 ? "CLEAR" : "LOAD", e->load[VKN_RP_COLORS] & 2 ? "CLEAR" : "LOAD");
    } else if (e->kind == VKN_RP_EV_END) {
        k += snprintf(b + k, sizeof b - (size_t)k, "; why %s; area %d,%d %ux%u", e->why >= 0 && e->why < VKN_RP_WHY_N ? vkn_rp_why_name[e->why] : "?", e->area.offset.x, e->area.offset.y, e->area.extent.width, e->area.extent.height);
    } else {
        cv_str(v, sizeof v, &e->v, e->att >= VKN_RP_COLORS);
        k += snprintf(b + k, sizeof b - (size_t)k, "; %s %u rect %d,%d %ux%u (scissor %s) value %s", e->att >= VKN_RP_COLORS ? "depth" : "colour", e->att, e->rect.offset.x, e->rect.offset.y,
                      e->rect.extent.width, e->rect.extent.height, e->sc_on ? "set" : "none: the whole target", v);
        if (e->kind == VKN_RP_EV_CLEAR_REPLACED)
            k += snprintf(b + k, sizeof b - (size_t)k, "; the remembered one %d,%d %ux%u %s", e->rect_old.offset.x, e->rect_old.offset.y, e->rect_old.extent.width, e->rect_old.extent.height,
                          e->fixed ? "runs first (DM_VK_NATIVE_GHOST=1)" : "is LOST (DM_VK_NATIVE_GHOST=0)");
        if (e->kind == VKN_RP_EV_CLEAR_ATT && e->fixed) k += snprintf(b + k, sizeof b - (size_t)k, " (a remembered partial clear, run at the pass begin)");
    }
    (void)k;
    LOG("%s", b);
}
int etr_vkn_rtdump_draw_want(etr_vkn_rec *r) {
    if (!g_n || !r || !capturing()) return 0;
    vkn_img *im[VKN_RP_COLORS + 1]; const uint32_t n = vkn_rp_set_imgs(etr_vkn_rec_rp(r), im, VKN_RP_COLORS + 1);
    int hit = 0; for (uint32_t i = 0; i < n; i++) if (slot_of(im[i]) >= 0) { hit = 1; seen(im[i]); }
    return hit && take();
}
void etr_vkn_rtdump_draw_line(const char *s) { LOG("%s", s); }

// ---- the pictures ----
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static VkImage g_pimg; static VkDeviceMemory g_pimem, g_pbmem; static VkBuffer g_pbuf; static uint8_t *g_pcpu; static int g_pready, g_pfail; static VkImageLayout g_play;
static struct { uint32_t n, frame, window; uint64_t tag[RT_MAX]; uint32_t w[RT_MAX], h[RT_MAX]; int fmt[RT_MAX]; } g_pend;
static _Atomic uint32_t g_pictures;
uint32_t etr_vkn_rtdump_pictures(void) { return atomic_load(&g_pictures); }
static int pic_make(void) {   // under g_pmu
    if (g_pready) return 1;
    if (g_pfail) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return 0;
    g_pfail = 1;
    const VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {PW, PH, 1},
                                   .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(d->dev, &ici, NULL, &g_pimg) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(d->dev, g_pimg, &mr);
    int t = vkn_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (t < 0) t = vkn_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)t};
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, &g_pimem) != VK_SUCCESS || vkBindImageMemory(d->dev, g_pimg, g_pimem, 0) != VK_SUCCESS) return 0;
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)PB * RT_MAX, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(d->dev, &bi, NULL, &g_pbuf) != VK_SUCCESS) return 0;
    vkGetBufferMemoryRequirements(d->dev, g_pbuf, &mr);
    t = vkn_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    ai.allocationSize = mr.size; ai.memoryTypeIndex = (uint32_t)t;
    void *cpu = NULL;
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, &g_pbmem) != VK_SUCCESS || vkBindBufferMemory(d->dev, g_pbuf, g_pbmem, 0) != VK_SUCCESS ||
        vkMapMemory(d->dev, g_pbmem, 0, VK_WHOLE_SIZE, 0, &cpu) != VK_SUCCESS) return 0;
    g_pcpu = cpu; g_play = VK_IMAGE_LAYOUT_UNDEFINED; g_pready = 1; g_pfail = 0;
    return 1;
}
static void img_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
void etr_vkn_rtdump_snapshot(etr_vkn_rec *r, int ctx) {
    if (!g_n || !r || ctx != 12 || !capturing() || atomic_exchange(&g_snap, 1)) return;
    const vkn_dev *d = vkn_device(); if (!d) return;
    pthread_mutex_lock(&g_pmu);
    if (g_pend.n || !pic_make()) { pthread_mutex_unlock(&g_pmu); return; }
    VkCommandBuffer cb = VK_NULL_HANDLE; uint32_t n = 0;
    for (int s = 0; s < g_n; s++) {
        vkn_img *im = atomic_load(&g_seen[s]); if (!im || !im->bound || im->d.samples > 1 || im->d.type != VK_IMAGE_TYPE_2D || vkn_fmt_is_depth(im->d.format)) continue;
        VkFormatProperties fp; memset(&fp, 0, sizeof fp); vkGetPhysicalDeviceFormatProperties(d->phys, im->d.format, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { LOG("[vkn] rtdump [ghost 27.11] picture of #%llx: format %d cannot be a blit source", (unsigned long long)im->tag, (int)im->d.format); continue; }
        if (vkn_rp_use(im)) continue;
        if (!cb) { etr_vkn_rec_outside_pass(r); cb = etr_vkn_rec_cb(r); if (!cb) break; }
        const VkImageLayout rest = vkn_rp_rest(im);
        img_barrier(cb, im->img, rest, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        img_barrier(cb, g_pimg, g_play, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, g_play == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)im->d.w, (int32_t)im->d.h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {PW, PH, 1}}};
        vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_pimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
        img_barrier(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rest, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        img_barrier(cb, g_pimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        g_play = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkBufferImageCopy bc = {(VkDeviceSize)PB * n, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {PW, PH, 1}};
        vkCmdCopyImageToBuffer(cb, g_pimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_pbuf, 1, &bc);
        g_pend.tag[n] = im->tag; g_pend.w[n] = im->d.w; g_pend.h[n] = im->d.h; g_pend.fmt[n] = (int)im->d.format; n++;
    }
    if (cb && n) {
        const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        g_pend.n = n; g_pend.frame = vkn_img_frame(); g_pend.window = atomic_load(&g_window);
        LOG("[vkn] rtdump [ghost 27.11] pictures of %u image(s) taken before END_FRAME's first draw (frame %u); written %d presents later", n, g_pend.frame, READ_AFTER);
    }
    pthread_mutex_unlock(&g_pmu);
}
void etr_vkn_rtdump_frame(uint64_t frame) {
    if (!g_n) return;
    pthread_mutex_lock(&g_pmu);
    if (g_pend.n && g_pcpu && frame >= (uint64_t)g_pend.frame + READ_AFTER) {
        for (uint32_t i = 0; i < g_pend.n; i++) {
            const uint8_t *p = g_pcpu + (size_t)PB * i; char fn[400]; FILE *f;
            snprintf(fn, sizeof fn, "%s/vkn_ghost_%u_%llx_%ux%u_f%d.ppm", g_dir, g_pend.window, (unsigned long long)g_pend.tag[i], g_pend.w[i], g_pend.h[i], g_pend.fmt[i]);
            if ((f = fopen(fn, "wb"))) { fprintf(f, "P6\n%d %d\n255\n", PW, PH); for (int q = 0; q < PW * PH; q++) fwrite(p + 4 * q, 1, 3, f); fclose(f); }
            snprintf(fn, sizeof fn, "%s/vkn_ghost_%u_%llx_%ux%u_f%d_a.pgm", g_dir, g_pend.window, (unsigned long long)g_pend.tag[i], g_pend.w[i], g_pend.h[i], g_pend.fmt[i]);
            if ((f = fopen(fn, "wb"))) { fprintf(f, "P5\n%d %d\n255\n", PW, PH); for (int q = 0; q < PW * PH; q++) fputc(p[4 * q + 3], f); fclose(f); }
            atomic_fetch_add(&g_pictures, 1);
        }
        LOG("[vkn] rtdump [ghost 27.11] %u picture(s) of window %u written to %s (vkn_ghost_%u_<tag>_*.ppm / _a.pgm)", g_pend.n, g_pend.window, g_dir, g_pend.window);
        g_pend.n = 0;
    }
    pthread_mutex_unlock(&g_pmu);
}
static void parse(const char *e) {
    g_n = 0;
    if (!e || !*e || !strcmp(e, "0")) return;
    for (const char *q = e; *q && g_n < RT_MAX;) {
        while (*q == '#' || *q == ' ') q++;
        char *end; const unsigned long long v = strtoull(q, &end, 16); if (end == q) break;
        if (v) g_tag[g_n++] = v;
        q = *end ? end + 1 : end;
    }
}
static void dir_of(const char *dir) {
    const char *d = dir; if (!d || !*d) d = getenv("DM_VK_NATIVE_DUMP_DIR"); if (!d || !*d) d = getenv("DM_RUNTIME_DIR"); if (!d || !*d) d = "dm";
    snprintf(g_dir, sizeof g_dir, "%s", d);
}
int etr_vkn_rtdump_install(void) {
    parse(getenv("DM_VK_NATIVE_DRAWDUMP_RT")); dir_of(NULL);
    { const char *pm = getenv("DM_VK_NATIVE_DRAWDUMP_RT_MS"); const long ms = pm && *pm ? strtol(pm, NULL, 0) : 10000; g_period_ns = (uint64_t)(ms > 0 ? ms : 10000) * 1000000ull; }
    vkn_rp_set_ev_hook(g_n ? on_ev : NULL);
    if (g_n) {
        char b[160]; int k = 0; for (int i = 0; i < g_n; i++) k += snprintf(b + k, sizeof b - (size_t)k, "%s#%llx", i ? ", " : "", (unsigned long long)g_tag[i]);
        LOG("[vkn] rtdump [ghost 27.11]: DM_VK_NATIVE_DRAWDUMP_RT=%s: one frame every 10 s, its passes / load ops / render areas / clears / draws on these images, "
            "and their pictures before END_FRAME (into %s; log only)", b, g_dir);
    }
    return g_n;
}
void etr_vkn_rtdump_test_reset(const char *list, const char *dir) {
    parse(list); dir_of(dir); vkn_rp_set_ev_hook(g_n ? on_ev : NULL);
    atomic_store(&g_cap, 0); atomic_store(&g_next_ns, 0); atomic_store(&g_lines, 0); atomic_store(&g_snap, 0); atomic_store(&g_pictures, 0);
    pthread_mutex_lock(&g_pmu); g_pend.n = 0; pthread_mutex_unlock(&g_pmu);
}
#endif
