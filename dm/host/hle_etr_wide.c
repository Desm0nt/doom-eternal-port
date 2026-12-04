// [ETERNAL wide 3.12] Hor+ output: the game renders W x 720 at the screen's aspect (20:9 -> 1600 x 720) instead of 1280 x 720 with side bars,
// and 960 x 720 on a 4:3 screen; the vertical FOV stays the Switch's, a wider screen shows more on the sides (as DOOM 2016's DM_DOOM_ASPECT,
// docs/port-kb/widescreen-ui.md WIDE-01 / WIDE-12).
//
// RE (update main v983040, own Ghidra copy work/ghidra-wide, notes work/wide-re):
//   * One display-size global main+0x76adb50 {int w, int h}. It is written once, by the NVN window init main+0x32af3b0 (renderer start):
//       0x32af3f0  mov  x9, #0x500            <- patched: mov x9, #W
//       0x32af3fc  movk x9, #0x2d0, lsl #32   (the height stays 720)
//       0x32af400  str  x9, [x8, #0xb50]
//     then the window builder takes its 3 textures' size from the render device's vtable (vtable main+0x65b0088: +0x1e8 GetWidth
//     0x3293c4c, +0x1f0 GetHeight 0x3293c58, +0x1f8 pixel aspect = 1.0, +0x200 aspect = w * pa / h, +0x208 / +0x210 the same w / h) -
//     all of them read the global. Every other reader takes it too: the backend's full-screen viewport / scissor (0x3299a50, 0x3297924),
//     the GUI size (0xd43e3c, with its own override flag), the per-frame view parameters (game + 0xae250 {w, h, .., pa}, read by every
//     caller of the FOV function). The resolution-scale levels (main+0x65b1358, DRS) are computed at run time from it.
//   * The display mode getter (vtable +0x290, 0x3293d5c: mode 0 -> 1280 x 720, refresh 0) holds its own immediate:
//       0x3293d68  mov  w8, #0x500            <- patched: mov w8, #W   (0x3293d70 mov w8, #0x2d0 stays)
//   * Projection is Hor+ by construction (0x2664fa8, the FOV of the view and of the weapon): vfov = 2 atan(tan(g_fov / 2) * 0.5625) (g_fov =
//     the horizontal FOV at 16:9), fovX = 2 atan(tan(vfov / 2) * clamp(w * pa / h, 1, g_fovAspectRatioRange 80)). Wider -> the same vertical
//     FOV, more on the sides; 4:3 (aspect 1.33 > the floor 1) -> the same vertical FOV, less on the sides (the native 4:3 look).
//   * The SWF UI (0x2c493e0): scale = min(vw / stageW, vh / stageH) * safe frame, the stage centred on both axes, the horizontal offset kept
//     for the scripts' edge anchors (+0x34) - nothing stretched; at 960 x 720 the 1280 x 720 stage is drawn at 0.75 (960 x 540), centred.
//   * Unlike DOOM 2016 there is no fixed render-target heap (nvn_VRAMAllocator* are block allocators), so no pool cvar has to grow; the
//     application pool gets ETR_WIDE_RT_MB * (W / 1280 - 1) more (hle_svc.c app_pool) as headroom for the wider targets.
//   * The LOD jobs select levels by r_lodModeWidth * 0.5 / tan(fovX / 2) (PERF-X63): Hor+ would make every object coarser at 20:9
//     (fovX 90 -> 102.7 deg: k x 0.8) and finer at 4:3; "+set r_lodModeWidth 1.5 W" keeps the Switch's choice at the same vertical FOV.
// Switches:
//   DM_ETERNAL_ASPECT=auto|16:9|4:3|<a>:<b>|<width>  (default 16:9 since owner 3.12 - fewer pixels; "auto" = Hor+ to the screen; the gear's "Aspect ratio"; 16:9 or 0 = 1280 x 720 with bars)
//   DM_ETERNAL_WIDE_LOD=0         r_lodModeWidth left at 1920 (the engine's own: the LOD follows the horizontal FOV)
//   DM_ETERNAL_WIDE_POOL_MB=<n>   the application pool headroom instead of the estimate
// The change needs a restart: the window textures are made once (no resize path in the game).
#include "hle.h"
#include "hle_etr_wide.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
#include <sys/mman.h>
#include <unistd.h>
#endif

#ifdef DM_GAME_ETERNAL
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
// ---------------------------------------------------------------- pure
static unsigned align8(double v) { return (unsigned)((long)(v + 4.0) / ETR_WIDE_ALIGN * ETR_WIDE_ALIGN); }
static unsigned clampu(unsigned v, unsigned lo, unsigned hi) { return v < lo ? lo : v > hi ? hi : v; }
unsigned etr_wide_pick(const char *aspect, const char *game_res, int sw, int sh, int *choice, int *bad) {
    int ch = ETR_WIDE_AUTO, b = 0; double v = 1280;
    if (!aspect || !*aspect) ch = ETR_WIDE_169;   // [owner 3.12] the default is 16:9 (fewer pixels); "auto" = Hor+ to the screen
    else if (strcmp(aspect, "auto")) {
        double x = 0, y = 0; char tail = 0;
        if (!strcmp(aspect, "16:9") || !strcmp(aspect, "0")) ch = ETR_WIDE_169;
        else if ((sscanf(aspect, "%lf:%lf%c", &x, &y, &tail) == 2 || sscanf(aspect, "%lf/%lf%c", &x, &y, &tail) == 2) && x > 0 && y > 0) {
            ch = ETR_WIDE_FIXED; v = ETR_WIDE_H * x / y; }
        else if (sscanf(aspect, "%lf%c", &x, &tail) == 1 && x >= ETR_WIDE_MIN) { ch = ETR_WIDE_FIXED; v = x; }
        else b = 1;   // auto
    }
    unsigned w = 1280;
    if (ch == ETR_WIDE_AUTO) {
        unsigned gw = 0, gh = 0;
        if (game_res && sscanf(game_res, "%ux%u", &gw, &gh) == 2 && gw && gh) { sw = (int)gw; sh = (int)gh; }
        if (sw < sh) { const int t = sw; sw = sh; sh = t; }   // the game is landscape only: a view still portrait at start gives its long side
        if (sw > 0 && sh > 0) {
            v = (double)ETR_WIDE_H * sw / sh;
            if (fabs(v - 1280) < 1280 * 0.05) v = 1280;   // within 5 % of 16:9
            w = v == 1280 ? 1280 : clampu(align8(v), ETR_WIDE_AUTO_MIN, ETR_WIDE_MAX);
        }
    } else if (ch == ETR_WIDE_FIXED) w = clampu(align8(v), ETR_WIDE_MIN, ETR_WIDE_MAX);
    if (choice) *choice = ch;
    if (bad) *bad = b;
    return w;
}
int etr_wide_lod_mode_width(unsigned w) { return (int)((1920.0 * w) / 1280.0 + 0.5); }
int etr_wide_pool_add_mb(unsigned w) {
    if (w <= 1280) return 0;
    const int mb = (int)ceil(ETR_WIDE_RT_MB * (w - 1280.0) / 1280.0);
    return (mb + 15) / 16 * 16;
}
uint32_t etr_wide_word(int site_mode, unsigned w) { return (site_mode ? 0x52800008u : 0xD2800009u) | (uint32_t)(w & 0xffff) << 5; }
static const struct { uint32_t off, word; } k_words[] = {
    {0x32af3f0, 0xd280a009u}, {0x32af3f4, 0xd0021fe8u}, {0x32af3f8, 0xaa1303e0u}, {0x32af3fc, 0xf2c05a09u}, {0x32af400, 0xf905a909u},   // init
    {0x3293d5c, 0x34000061u}, {0x3293d60, 0x2a1f03e0u}, {0x3293d64, 0xd65f03c0u}, {0x3293d68, 0x5280a008u}, {0x3293d6c, 0xb9000048u},   // mode getter
    {0x3293d70, 0x52805a08u}, {0x3293d74, 0x52800020u}, {0x3293d78, 0xb9000068u}};
int etr_wide_check(const uint8_t *base, size_t size) {
    if (!base) return 0;
    for (unsigned i = 0; i < sizeof k_words / sizeof *k_words; i++) {
        uint32_t v; if (k_words[i].off + 4u > size) return 0;
        memcpy(&v, base + k_words[i].off, 4); if (v != k_words[i].word) return 0;
    }
    return 1;
}

// ---------------------------------------------------------------- the module
int front_screen_size(int *w, int *h);   // front_android.c: the game view's size (landscape), as Java reported it
__attribute__((weak)) int front_screen_size(int *w, int *h) { (void)w; (void)h; return 0; }   // other front ends / tests: unknown
static unsigned g_w; static int g_done, g_choice, g_patched;
unsigned dm_etr_wide_w(void) {
    if (g_done) return g_w;
    int sw = 0, sh = 0, bad = 0;
    if (!front_screen_size(&sw, &sh)) sw = sh = 0;
    const char *a = getenv("DM_ETERNAL_ASPECT"), *gr = getenv("DM_GAME_RES");
    g_w = etr_wide_pick(a, gr, sw, sh, &g_choice, &bad);
    g_done = 1;
    if (bad) LOG("[wide] DM_ETERNAL_ASPECT=%s not understood (auto | 16:9 | 4:3 | <a>:<b> | <width>): auto", a);
    LOG("[wide] %s -> output %ux720 (DM_ETERNAL_ASPECT=%s, screen %dx%d%s%s)", g_choice == ETR_WIDE_AUTO ? "auto (the screen's aspect)" : g_choice == ETR_WIDE_169 ? "16:9" : "fixed",
        g_w, a ? a : "-", sw, sh, gr ? ", DM_GAME_RES=" : "", gr ? gr : "");
    return g_w;
}
int dm_etr_wide_patched(void) { return g_patched; }
int dm_etr_wide_pool_add(void) {
    const unsigned w = dm_etr_wide_w();
    const char *e = getenv("DM_ETERNAL_WIDE_POOL_MB");
    if (w <= 1280) return 0;
    return e && *e ? atoi(e) : etr_wide_pool_add_mb(w);
}
// One instruction word of the game's text: RW, write, RX, I-cache (the page is RX again before the game runs); 0 = left alone.
static int poke(uint8_t *base, uint32_t off, uint32_t word) {
#if defined(__aarch64__) && !defined(DM_HOST_TEST)
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(base + off) & ~(pg - 1);
    if (mprotect((void *)lo, pg, PROT_READ | PROT_WRITE)) { LOG(RED "[wide] mprotect RW of main+%#x failed: output stays 1280x720", off); return 0; }
    memcpy(base + off, &word, 4);
    if (mprotect((void *)lo, pg, PROT_READ | PROT_EXEC)) die("[wide] cannot restore RX of patched game text");
    __builtin___clear_cache((char *)base + off, (char *)base + off + 4);
#else
    memcpy(base + off, &word, 4);   // host tests: a plain RW image
#endif
    return 1;
}
void etr_vkn_ops_support_size(float w, float h) __attribute__((weak));   // hle_etr_vkn_comp.c: compute bundles' support block (default 1280 x 720)
void dm_etr_wide_patch(uint8_t *base, size_t size) {
    const unsigned w = dm_etr_wide_w();
    if (w == 1280) { LOG("[wide] 16:9 output 1280x720 (side bars on a wider screen): nothing patched"); return; }
    if (!etr_wide_check(base, size)) { LOG(RED "[wide] main is not the expected update build (window init main+%#x / mode getter main+%#x): output stays 1280x720",
                                        ETR_WIDE_SITE_INIT, ETR_WIDE_SITE_MODE); g_w = 1280; return; }
    const uint32_t wi = etr_wide_word(0, w), wm = etr_wide_word(1, w);
    if (!poke(base, ETR_WIDE_SITE_INIT, wi)) { g_w = 1280; return; }
    if (!poke(base, ETR_WIDE_SITE_MODE, wm)) { poke(base, ETR_WIDE_SITE_INIT, k_words[0].word); g_w = 1280; return; }   // both or neither
    g_patched = 1;
    if (etr_vkn_ops_support_size) etr_vkn_ops_support_size((float)w, (float)ETR_WIDE_H);
    LOG("[wide] window init main+%#x and display mode main+%#x -> %ux720 (%s than 16:9, Hor+: vertical FOV kept; the UI stage centred); "
        "r_lodModeWidth %d (DM_ETERNAL_WIDE_LOD), application pool +%d MB", ETR_WIDE_SITE_INIT, ETR_WIDE_SITE_MODE, w, w > 1280 ? "wider" : "narrower",
        etr_wide_lod_mode_width(w), dm_etr_wide_pool_add());
}
// [lang 4.12] Polish: the game's language table (main+0x347f078: nn::settings code -> sys_lang name) has no Polish row; the Korean row's
// name pointer (adrp x19 main+0x347f280 / add x19, x19, #0x8ea = "korean") is pointed at "polish" (main+0x4ea78e3, right before it), and
// hle_oe.c answers "ko" for DM_LANG pl. Only when Polish is chosen; the words are checked first.
void dm_etr_lang_patch(uint8_t *base, size_t size) {
    const char *l = getenv("DM_LANG");
    if (!l || (l[0] | 0x20) != 'p' || (l[1] | 0x20) != 'l' || (l[2] && l[2] != '-' && l[2] != '_')) return;
    enum { SITE = 0x347f284, NAME = 0x4ea78e3 };
    static const uint32_t k_old = 0x9123aa73u, k_new = 0x91238e73u;   // add x19, x19, #0x8ea -> #0x8e3
    if (size < NAME + 8 || memcmp(base + NAME, "polish\0korean", 14) || memcmp(base + SITE - 4, "\x53\xd1\x00\x90", 4)) {
        LOG(RED "[lang] main is not the expected update build: Polish not available, the game picks its language"); return; }
    uint32_t w; memcpy(&w, base + SITE, 4);
    if (w != k_old) { LOG(RED "[lang] main+%#x holds %#x, not the expected %#x: Polish not available", SITE, w, k_old); return; }
    if (poke(base, SITE, k_new)) LOG("[lang] Polish: the language table's Korean row -> \"polish\" (main+%#x), the console code answered as ko", SITE);
}
void dm_etr_wide_args(void (*add)(const char *)) {
    const char *e = getenv("DM_ETERNAL_WIDE_LOD");
    if (!g_patched || (e && *e == '0')) return;
    char b[16]; snprintf(b, sizeof b, "%d", etr_wide_lod_mode_width(g_w));
    add("+set"); add("r_lodModeWidth"); add(b);
}
#ifdef DM_HOST_TEST
void etr_wide_test_reset(void) { g_done = 0; g_patched = 0; g_w = 0; g_choice = 0; }
#endif
#endif
