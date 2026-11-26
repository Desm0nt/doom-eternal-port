// [ETERNAL route B, fast33 27.11] Host test of dm/host/hle_etr_vkn_ghost.c (the ghost's storage watch) with hle_etr_vkn_alias.c (the index of
// textures by storage that marks the images over a watched range) on the mock Vulkan:
//   off      DM_VK_NATIVE_GHOSTWATCH=0: nothing is watched, no event counted;
//   watch    a watched texture (#38-like, 1280x720 R11G11B10 sized) marks its image and every live texture image over its storage; a texture
//            made later over it (inside) and one beside it; a pass written hook (etr_vkn_alias_written) names the watched images only; a
//            storage write of a marked image; buffer writes into the range (copy destination ALL / part, ClearBuffer, storage buffers of a
//            draw / dispatch, a bind) and beside it; a CPU fill; the watched id registered to another texture (and again to itself: no
//            event); a pool over it made / finalized; finalize of the texture inside; the census lines; the same storage again = no new
//            watch; the table full at 8 ranges;
//   threads  4 threads post events while one adds watches (TSan).
// Ends with "etr_vkn_ghost_test: N checks passed" (exit 0). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <pthread.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../hle_etr_vkn_alias.h"
#include "../hle_etr_vkn_ghost.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}
int etr_vkn_alias_mark(const void *lo, uint64_t size, uint8_t bit, char *buf, size_t n);

enum { RT = 1280 * 720 * 4 };
static uint8_t g_store[16 << 20] __attribute__((aligned(4096)));
static uint8_t g_obj[32][0x80];
static vkn_img g_img[32];
static etr_al_tex tx(int k, uint64_t off, uint64_t size, uint32_t w, uint32_t h) {
    etr_al_tex t; memset(&t, 0, sizeof t);
    t.obj = g_obj[k]; t.serial = 0x30 + (uint64_t)k; t.lo = g_store + off; t.size = size;
    t.d.target = 1; t.d.format = 0x3f; t.d.flags = 0xc; t.d.width = w; t.d.height = h; t.d.depth = 1; t.d.levels = 1;
    t.vf = VK_FORMAT_B10G11R11_UFLOAT_PACK32; t.has_id = 0;   // (no image description: alias_share never shares, the test's images are plain structs)
    g_img[k].tag = t.serial; g_img[k].d.w = w; g_img[k].d.h = h; g_img[k].d.format = t.vf;
    return t;
}
static etr_gw_tex gw(const etr_al_tex *t, int k) { etr_gw_tex g = {t->obj, t->serial, t->lo, t->size, t->d, &g_img[k]}; return g; }
static int bit(int k) { return (__atomic_load_n(&g_img[k].alias, __ATOMIC_RELAXED) & ETR_GW_BIT) != 0; }

static void test_off(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_ghost_test_reset(0); memset(g_img, 0, sizeof g_img);
    const etr_al_tex a = tx(0, 0, RT, 1280, 720); etr_vkn_alias_own(&a, &g_img[0]);
    const etr_gw_tex g = gw(&a, 0);
    CHECK_EQ(etr_vkn_ghost_watch_range(&g, 33847, "MAIN"), 0);
    CHECK_EQ(etr_vkn_ghost_stat("watches"), 0);
    CHECK_EQ(bit(0), 0);
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_COPY, 3, (uint64_t)(uintptr_t)g_store, 64), 0);
    CHECK_EQ(etr_vkn_ghost_stat("events"), 0);
    etr_vkn_ghost_census();
}
static void test_watch(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_ghost_test_reset(1); memset(g_img, 0, sizeof g_img);
    vkn_img_frame_set(100);
    const etr_al_tex a = tx(0, 0, RT, 1280, 720);                 // the watched texture (#38)
    const etr_al_tex b = tx(1, 0, 1272 * 716 * 4, 1272, 716);     // the ladder: same start, another shape (live before the watch)
    const etr_al_tex far = tx(2, 8 << 20, RT, 1280, 720);         // elsewhere
    etr_vkn_alias_own(&a, &g_img[0]); etr_vkn_alias_own(&b, &g_img[1]); etr_vkn_alias_own(&far, &g_img[2]);
    CHECK_EQ(etr_vkn_ghost_stat("events"), 0);                     // (nothing watched yet: the creations are not events)
    const etr_gw_tex g = gw(&a, 0);
    CHECK_EQ(etr_vkn_ghost_watch_range(&g, 33847, "MAIN"), 1);
    CHECK_EQ(etr_vkn_ghost_watch_range(&g, 33847, "MAIN"), 0);    // the same storage: no second watch
    CHECK_EQ(etr_vkn_ghost_stat("watches"), 1);
    CHECK(etr_vkn_ghost_any());
    CHECK_EQ(bit(0), 1); CHECK_EQ(bit(1), 1); CHECK_EQ(bit(2), 0);
    // a texture made later inside the range, and one beside it
    const etr_al_tex in = tx(3, 4096, 65536, 128, 128), out = tx(4, RT + 4096, 65536, 128, 128);
    etr_vkn_alias_own(&in, &g_img[3]); etr_vkn_alias_own(&out, &g_img[4]);
    CHECK_EQ(etr_vkn_ghost_stat("ev.6"), 1);                       // ETR_GW_TEX_INIT
    CHECK_EQ(bit(3), 1); CHECK_EQ(bit(4), 0);
    // a pass wrote images 0 (watched), 2 (elsewhere), 3 (inside): two events, by context 9
    vkn_img_frame_set(110);
    vkn_img_stamp_by(&g_img[0], 9, VKN_WK_PASS); vkn_img_stamp_by(&g_img[2], 9, VKN_WK_PASS); vkn_img_stamp_by(&g_img[3], 9, VKN_WK_CLEAR);
    vkn_img *const w[3] = {&g_img[0], &g_img[2], &g_img[3]};
    etr_vkn_alias_written((VkCommandBuffer)(uintptr_t)1, 9, w, 3);
    CHECK_EQ(etr_vkn_ghost_stat("ev.0"), 2);
    etr_vkn_alias_written((VkCommandBuffer)(uintptr_t)1, 9, w, 1);  // the same writer again: counted, the same table entry
    CHECK_EQ(etr_vkn_ghost_stat("ev.0"), 3);
    CHECK_EQ(etr_vkn_ghost_img(&g_img[2], 4, VKN_WK_STORAGE_DISPATCH), 0);   // not marked
    CHECK_EQ(etr_vkn_ghost_img(&g_img[1], 4, VKN_WK_STORAGE_DISPATCH), 1);   // the ladder's image (marked at the watch)
    // buffer writes of game memory
    const uint64_t base = (uint64_t)(uintptr_t)g_store;
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_COPY, 2, base, RT), 1);                 // ALL of it
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_COPY, 2, base + RT - 16, 64), 1);       // its tail
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_COPY, 2, base + RT, 64), 0);            // just after it
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_CLEARBUF, 2, base + 256, 256), 1);
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_SSBO_DRAW, 7, base + 1024, 4096), 1);
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_SSBO_DISP, 8, base + 2048, 4096), 1);
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_SSBO_BIND, 8, base + (8 << 20), 4096), 0);
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_TEX_INIT, 8, base, 4096), 0);         // (not a memory event)
    CHECK_EQ(etr_vkn_ghost_mem(ETR_GW_UBO, 0, base + 512, 16), 1);           // an UpdateUniformBuffer into it
    CHECK_EQ(etr_vkn_ghost_stat("ev.12"), 1);
    CHECK_EQ(etr_vkn_ghost_stat("ev.1"), 2);
    CHECK_EQ(etr_vkn_ghost_stat("ev.2"), 1); CHECK_EQ(etr_vkn_ghost_stat("ev.4"), 1); CHECK_EQ(etr_vkn_ghost_stat("ev.5"), 1); CHECK_EQ(etr_vkn_ghost_stat("ev.3"), 0);
    // a CPU fill of the texture inside, and of the one beside
    const etr_gw_tex gi = gw(&in, 3), go = gw(&out, 4);
    CHECK_EQ(etr_vkn_ghost_tex(ETR_GW_FILL, &gi, 2), 1);
    CHECK_EQ(etr_vkn_ghost_tex(ETR_GW_FILL, &go, 2), 0);
    // the watched id registered again: to another texture (event), to itself (none), another id (none)
    CHECK_EQ(etr_vkn_ghost_reg(33847, in.obj, in.serial, &g_img[3]), 1);
    CHECK_EQ(etr_vkn_ghost_reg(33847, a.obj, a.serial, &g_img[0]), 0);
    CHECK_EQ(etr_vkn_ghost_reg(5, in.obj, in.serial, &g_img[3]), 0);
    CHECK_EQ(etr_vkn_ghost_stat("ev.9"), 1);
    // pools
    CHECK_EQ(etr_vkn_ghost_pool(ETR_GW_POOL_FINI, g_store, 1 << 20), 1);
    CHECK_EQ(etr_vkn_ghost_pool(ETR_GW_POOL_INIT, g_store + (8 << 20), 1 << 20), 0);
    CHECK_EQ(etr_vkn_ghost_stat("ev.11"), 1);
    // the texture inside finalized; the one beside
    CHECK_EQ(etr_vkn_alias_drop(in.obj, in.serial, in.lo, &g_img[3]), 1);
    CHECK_EQ(etr_vkn_alias_drop(out.obj, out.serial, out.lo, &g_img[4]), 1);
    CHECK_EQ(etr_vkn_ghost_stat("ev.7"), 1);
    // the mark list names the textures over the storage
    char list[1024]; CHECK_EQ(etr_vkn_alias_mark(g_store, RT, 0, list, sizeof list), 2);
    CHECK(strstr(list, "#30 ") != NULL && strstr(list, "#31 ") != NULL && strstr(list, "written 0 frames ago") != NULL);
    // census: lines written (stderr), unchanged = quiet for 5 calls
    etr_vkn_ghost_census(); etr_vkn_ghost_census();
    const uint64_t kinds = etr_vkn_ghost_stat("kinds");
    CHECK(kinds >= 13);
    CHECK_EQ(etr_vkn_ghost_stat("dropped"), 0);
    // up to 8 ranges
    for (int k = 0; k < 8; k++) { etr_al_tex t = tx(10 + k, (uint64_t)(9 + k) << 20, 4096, 32, 32); etr_gw_tex q = gw(&t, 10 + k); etr_vkn_ghost_watch_range(&q, 100 + (uint32_t)k, "END_FRAME"); }
    CHECK_EQ(etr_vkn_ghost_stat("watches"), 8);
    CHECK_EQ(etr_vkn_ghost_stat("full"), 1);
}
static void *poster(void *p) {
    const int k = (int)(intptr_t)p; const uint64_t base = (uint64_t)(uintptr_t)g_store;
    for (int i = 0; i < 2000; i++) {
        etr_vkn_ghost_mem(ETR_GW_COPY, k, base + (uint64_t)((i * 4096) % (12 << 20)), 64);
        etr_vkn_ghost_img(&g_img[k], k, VKN_WK_PASS);
        if (!(i % 500)) etr_vkn_ghost_census();
    }
    return NULL;
}
static void test_threads(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_ghost_test_reset(1); memset(g_img, 0, sizeof g_img);
    for (int k = 0; k < 4; k++) g_img[k].alias = ETR_GW_BIT;
    pthread_t th[4];
    for (int k = 0; k < 4; k++) pthread_create(&th[k], NULL, poster, (void *)(intptr_t)k);
    for (int k = 0; k < 8; k++) { etr_al_tex t = tx(10 + k, (uint64_t)k << 20, 1 << 20, 512, 512); etr_gw_tex q = gw(&t, 10 + k); etr_vkn_ghost_watch_range(&q, 200 + (uint32_t)k, "MAIN"); }
    for (int k = 0; k < 4; k++) pthread_join(th[k], NULL);
    CHECK_EQ(etr_vkn_ghost_stat("watches"), 8);
    CHECK(etr_vkn_ghost_stat("ev.0") == 8000);
    CHECK(etr_vkn_ghost_stat("ev.1") > 0);
    etr_vkn_ghost_census();
}
static void run(void (*f)(void), const char *name) { const int f0 = g_fails; f(); printf("%s: %s\n", name, g_fails == f0 ? "ok" : "FAILED"); }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    (void)mk_live;
    vkn_set_mode(VKN_NATIVE);
    run(test_off, "off");
    run(test_watch, "watch");
    run(test_threads, "threads");
    if (g_fails) { printf("etr_vkn_ghost_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_ghost_test: %d checks passed\n", g_checks);
    return 0;
}
