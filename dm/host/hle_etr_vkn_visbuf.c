// [ETERNAL route B 5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the id target of the pre-pass (hle_etr_vkn_visbuf.h has what and why). This file:
// the switch, the id images (one per size), the target set of the pre-pass, the id writer modules, the counters and the census line.
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_vis.h"
#include "hle_etr_vkn_visbuf.h"
#include "hle_etr_vkn_merge.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

int etr_vkn_ceil_pass(int ctx) __attribute__((weak));   // hle_etr_vkn_ceil.c: 0 = the pre-pass (context 5 and its P3 chunks)
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));

enum { NIMG = 4 };
static _Atomic int g_mode; static int g_inst, g_refused;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { vkn_img *im; uint32_t w, h; } g_img[NIMG]; static _Atomic int g_nimg;
static _Atomic uint64_t g_n[ETR_VB_N];

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_visbuf_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const int v = env_int("DM_VK_NATIVE_VISBUF", 0);
    g_mode = v == 3 ? 3 : 0;
    if (v && v != 3) LOG(RED "[vkn] visbuf [5.20]: DM_VK_NATIVE_VISBUF=%d - only 3 (the price of the id target, step V0) is built; 1 / 2 are step V1: off", v);
    if (g_mode)
        LOG(RED "[vkn] visbuf [5.20 V0]: DM_VK_NATIVE_VISBUF=3 - DIAGNOSTICS: the pre-pass also writes the draw / triangle number into an R32UI target nobody reads "
            "(DEPTH_OCCLUSION's depth-only passes >= %dx%d get it as colour slot 0; the \"в\" writer writes it); compare DEPTH_OCCLUSION with the base", ETR_VISBUF_MIN_W, ETR_VISBUF_MIN_H);
}
int etr_vkn_visbuf_mode(void) { return g_mode; }
static uint32_t g_minw = ETR_VISBUF_MIN_W, g_minh = ETR_VISBUF_MIN_H;
void etr_vkn_visbuf_test_set(int mode, uint32_t min_w, uint32_t min_h) {
    g_inst = 1; g_mode = mode == 3 ? 3 : 0; g_refused = 0; g_minw = min_w; g_minh = min_h;
    for (int k = 0; k < ETR_VB_N; k++) atomic_store(&g_n[k], 0);
}
void etr_vkn_visbuf_note(int what, uint32_t n) { if (what >= 0 && what < ETR_VB_N) atomic_fetch_add_explicit(&g_n[what], n, RLX); }
uint64_t etr_vkn_visbuf_stat(int what) { return what >= 0 && what < ETR_VB_N ? atomic_load_explicit(&g_n[what], RLX) : 0; }

int etr_vkn_visbuf_is(const vkn_img *im) {
    if (!im) return 0;
    const int n = atomic_load_explicit(&g_nimg, memory_order_acquire);
    for (int i = 0; i < n && i < NIMG; i++) if (g_img[i].im == im) return 1;
    return 0;
}
static void refuse(const char *why) {   // (under g_mu)
    if (!g_refused) LOG(RED "[vkn] visbuf [5.20 V0]: DM_VK_NATIVE_VISBUF=3 refused: %s - the mode is off", why);
    g_refused = 1; g_mode = 0;
}
static vkn_img *img_of(uint32_t w, uint32_t h) {
    const int n = atomic_load_explicit(&g_nimg, memory_order_acquire);
    for (int i = 0; i < n && i < NIMG; i++) if (g_img[i].w == w && g_img[i].h == h) return g_img[i].im;
    pthread_mutex_lock(&g_mu);
    vkn_img *im = NULL;
    const int m = atomic_load_explicit(&g_nimg, RLX);
    for (int i = 0; i < m; i++) if (g_img[i].w == w && g_img[i].h == h) im = g_img[i].im;
    const vkn_dev *d = vkn_device();
    if (!im && g_mode && d && !d->feat.geometryShader) refuse("the device has no geometryShader (gl_PrimitiveID in the fragment stage)");
    if (!im && g_mode && m < NIMG) {
        const vkn_img_desc dd = {.type = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R32_UINT, .w = w, .h = h, .d = 1, .layers = 1, .levels = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};   // (sampled: step V1 reads it; the resting layout needs it)
        const char *why = NULL; vkn_img *ni = vkn_img_create(&dd, 0x56495342ull + (uint64_t)m, &why);
        if (ni && vkn_img_bind(ni)) {
            g_img[m].im = ni; g_img[m].w = w; g_img[m].h = h; atomic_store_explicit(&g_nimg, m + 1, memory_order_release); im = ni;
            LOG("[vkn] visbuf [5.20 V0]: id image %ux%u R32UI made (%.1f MB)", w, h, (double)w * h * 4 / 1048576.0);
        }
    }
    pthread_mutex_unlock(&g_mu);
    if (!im) etr_vkn_visbuf_note(ETR_VB_N_NOIMG, 1);
    return im;
}
int etr_vkn_visbuf_targets(int ctx, uint32_t *n, vkn_rp_att *color, const vkn_rp_att *depth) {
    if (g_mode != 3 || !n || !color || !depth || !depth->img) return 0;
    if (!etr_vkn_ceil_pass || etr_vkn_ceil_pass(ctx) != 0) return 0;
    for (uint32_t i = 0; i < *n; i++) if (color[i].img) return 0;   // (a colour target of the engine: not a depth-only pass)
    if (depth->level || depth->layer) return 0;
    const uint32_t w = depth->img->d.w, h = depth->img->d.h;
    if (w < g_minw || h < g_minh) return 0;
    vkn_img *im = img_of(w, h);
    if (!im) return 0;
    color[0] = (vkn_rp_att){im, 0, 0, VK_FORMAT_R32_UINT};
    *n = 1;
    etr_vkn_visbuf_note(ETR_VB_N_PASS_SETS, 1);
    return 1;
}
VkShaderModule etr_vkn_visbuf_writer(uint32_t set, int kind) {
    const VkShaderModule m = vkn_vis_v_module_kind(set, kind | VKN_VIS_W_ID);
    if (!m) etr_vkn_visbuf_note(ETR_VB_N_NOMOD, 1);
    return m;
}
VkShaderModule etr_vkn_visbuf_mwriter(int kind, uint32_t set, uint32_t loc) {
    const VkShaderModule m = kind >= 0 && kind < 3 ? etr_vkn_merge_flag_module(kind + 3, set, loc) : VK_NULL_HANDLE;
    if (!m) etr_vkn_visbuf_note(ETR_VB_N_NOMOD, 1);
    return m;
}
void etr_vkn_visbuf_census(void) {
    if (g_mode != 3 && !g_refused) return;
    static uint64_t last[ETR_VB_N], pf; uint64_t d[ETR_VB_N];
    for (int k = 0; k < ETR_VB_N; k++) { const uint64_t v = atomic_load_explicit(&g_n[k], RLX); d[k] = v - last[k]; last[k] = v; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    const double fr = df ? (double)df : 1.0;
    char im[160]; int o = 0; im[0] = 0;
    const int n = atomic_load_explicit(&g_nimg, memory_order_acquire);
    for (int i = 0; i < n && i < NIMG; i++) o += snprintf(im + o, sizeof im - (size_t)o, "%s%ux%u", i ? ", " : "", g_img[i].w, g_img[i].h);
    LOG("%s[vkn] visbuf/10s [5.20 V0] (DM_VK_NATIVE_VISBUF=%d%s): target sets with the id %.1f a frame; draws in them %.1f a frame: the \"в\" writer with the id %.1f, "
        "own fragment stage (no id) %.1f, no fragment stage (no id) %.1f; id writer not made %llu, image not made %llu; id images: %s",
        d[ETR_VB_N_NOMOD] || d[ETR_VB_N_NOIMG] || g_refused ? RED : "", g_mode, g_refused ? ", REFUSED" : "", (double)d[ETR_VB_N_PASS_SETS] / fr, (double)d[ETR_VB_N_DRAWS] / fr,
        (double)d[ETR_VB_N_WRITER] / fr, (double)d[ETR_VB_N_OWNFS] / fr, (double)d[ETR_VB_N_NOFS] / fr, (unsigned long long)d[ETR_VB_N_NOMOD], (unsigned long long)d[ETR_VB_N_NOIMG], n ? im : "none");
}
