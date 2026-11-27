// [ETERNAL route B 1.5 27.11] The present's plan: where the game's image goes in the swapchain buffer, whether the buffer needs its bars
// cleared and whether a plain copy can stand in for the blit. Header only (C11 and C++: android/vulkan_present.cpp uses it, the host test
// dm/gfx/vkn/tests/vkn_present_test.c checks it); no Vulkan calls, no game addresses.
//
// What the path looked like before (audit 27.11, roadmap step 1.5): END_FRAME's composite (drawviewcolorupsample 075e875d58d544ba: scene
// #270 R11G11B10 + interface layer #2c1, bicubic upsample, lerp, sRGB, pow 0.8333) writes the window texture 1280x720; the presenter
// keeps the window's aspect in the buffer (gfx-present-native: buffer 1600x720 on a 20:9 screen), so every present
//   1) took the swapchain image from UNDEFINED, cleared ALL of it to black (1600x720x4 = 4.6 MB written), then
//   2) blitted the game image NEAREST at scale 1.0 into the middle (dx 160): a 1:1 copy, 3.7 MB read + 3.7 MB written;
// the display controller scales the buffer to the window (2400x1080). There is NO second stretch on the GPU and the game's last pass is
// not a copy (it composites two inputs), so "show the last pass's input directly" does not apply.
// DM_VK_NATIVE_PRESENT_DIRECT=1 (default; route B's presents only) keeps the picture bit for bit and drops the redundant work:
//   - the bars are cleared only when this swapchain image's bars are not known black: first use after the swapchain was made, the
//     content rectangle moved, or the periodic refresh (every VKN_PP_REFRESH presents, in case a presentation engine does not keep the
//     image). Otherwise the image comes from PRESENT_SRC_KHR (its contents are kept: vkAcquireNextImageKHR returns the image "unmodified
//     compared to when it was presented") and only the content rectangle is written;
//   - at scale 1:1 with the same format (and no RCAS stage in between) vkCmdCopyImage instead of vkCmdBlitImage NEAREST (same texels).
// =0 (and every present of the translator, DM_VK_NATIVE=0): as before - full clear when there are bars, blit.
#ifndef DM_VKN_PRESENT_PLAN_H
#define DM_VKN_PRESENT_PLAN_H
#include <stdint.h>
#include <string.h>

enum { VKN_PP_IMAGES = 8, VKN_PP_REFRESH = 512 };
// The old layout the swapchain image is taken from.
enum { VKN_PP_FROM_UNDEFINED = 0, VKN_PP_FROM_PRESENT = 1 };

typedef struct vkn_pp_in {
    int32_t w, h;              // the game image's part that is shown (after the crop)
    uint32_t ext_w, ext_h;     // the swapchain's extent
    uint32_t src_fmt, dst_fmt; // VkFormat of what is copied from (the game image, or RCAS's output) and of the swapchain
    int direct;                // DM_VK_NATIVE_PRESENT_DIRECT on for this present
} vkn_pp_in;
typedef struct vkn_pp_out {
    int32_t dx, dy, dw, dh;    // the content rectangle in the buffer (as the old code computed it)
    int bars;                  // the rectangle does not fill the buffer
    int clear;                 // clear the whole image black before the copy / blit
    int copy;                  // vkCmdCopyImage (1:1, same format) instead of vkCmdBlitImage
    int from;                  // VKN_PP_FROM_*
} vkn_pp_out;

// What one swapchain knows about its images (reset when it is made again).
typedef struct vkn_pp_state {
    uint32_t n;                          // images
    uint8_t presented[VKN_PP_IMAGES];    // went to PRESENT_SRC_KHR through a submitted present of ours
    int32_t bars[VKN_PP_IMAGES][4];      // the content rectangle whose bars are black in that image (w 0 = not known)
    uint32_t since_refresh;
    uint64_t presents, copies, blits, clears, clears_skipped, refreshes, kept;   // census (direct presents only)
} vkn_pp_state;

static inline void vkn_pp_reset(vkn_pp_state *s, uint32_t images) {
    const uint64_t p = s->presents, c = s->copies, b = s->blits, cl = s->clears, sk = s->clears_skipped, rf = s->refreshes, k = s->kept;
    memset(s, 0, sizeof *s);
    s->n = images > VKN_PP_IMAGES ? VKN_PP_IMAGES : images;
    s->presents = p; s->copies = c; s->blits = b; s->clears = cl; s->clears_skipped = sk; s->refreshes = rf; s->kept = k;   // the census runs on
}

// The plan of a present into swapchain image `index` (stateless part + what `s` knows about that image).
static inline void vkn_pp_plan(const vkn_pp_in *in, const vkn_pp_state *s, uint32_t index, vkn_pp_out *o) {
    memset(o, 0, sizeof *o);
    const double sx = (double)in->ext_w / in->w, sy = (double)in->ext_h / in->h, scale = sx < sy ? sx : sy;
    int dw = (int)(in->w * scale), dh = (int)(in->h * scale);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    o->dw = dw; o->dh = dh; o->dx = ((int)in->ext_w - dw) / 2; o->dy = ((int)in->ext_h - dh) / 2;
    o->bars = o->dx || o->dy || o->dw != (int)in->ext_w || o->dh != (int)in->ext_h;
    if (!in->direct) { o->clear = o->bars; o->from = VKN_PP_FROM_UNDEFINED; return; }   // the old way
    o->copy = o->dw == in->w && o->dh == in->h && in->src_fmt == in->dst_fmt && in->src_fmt != 0;
    const int known = s && index < s->n && s->presented[index];
    if (!o->bars) { o->from = VKN_PP_FROM_UNDEFINED; return; }   // the copy / blit writes every texel: nothing to keep
    const int same = known && s->bars[index][2] == o->dw && s->bars[index][3] == o->dh && s->bars[index][0] == o->dx && s->bars[index][1] == o->dy;
    if (same) { o->from = VKN_PP_FROM_PRESENT; o->clear = 0; }
    else { o->from = VKN_PP_FROM_UNDEFINED; o->clear = 1; }
}
// After the present's command buffer was submitted (the image goes to PRESENT_SRC_KHR whatever vkQueuePresentKHR returns).
static inline void vkn_pp_done(vkn_pp_state *s, uint32_t index, const vkn_pp_out *o, int direct) {
    if (!direct) return;
    s->presents++;
    if (o->copy) s->copies++; else s->blits++;
    if (o->bars) { if (o->clear) s->clears++; else { s->clears_skipped++; s->kept++; } }
    if (index < s->n) {
        s->presented[index] = 1;
        if (o->bars) { s->bars[index][0] = o->dx; s->bars[index][1] = o->dy; s->bars[index][2] = o->dw; s->bars[index][3] = o->dh; }
        else s->bars[index][2] = 0;
    }
    if (++s->since_refresh >= VKN_PP_REFRESH) {   // the periodic refresh: every image clears its bars once more
        s->since_refresh = 0; s->refreshes++;
        for (uint32_t i = 0; i < VKN_PP_IMAGES; i++) s->bars[i][2] = 0;
    }
}
// Any image of the swapchain whose state is unknown (a present that did not submit, a lost frame): forget everything.
static inline void vkn_pp_forget(vkn_pp_state *s) { for (uint32_t i = 0; i < VKN_PP_IMAGES; i++) { s->presented[i] = 0; s->bars[i][2] = 0; } }
#endif
