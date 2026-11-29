// [ETERNAL route B 0.5 / 0.7 27.11] Host test of the pure parts of roadmap steps 0.5 and 0.7 (docs/NATIVE_ROADMAP_2026-11-27.md):
// the host name of a guest thread (hle_thread_name.h) and the texture memory census report (hle_etr_vkn_texmem.c) on a mock table.
// (0.6, "read by pass", is checked inside etr_vkn_prof_test.c: it needs the recorder and the mock Vulkan.)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_thread_name.h"
#include "../hle_etr_vkn_texmem.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static char g_out[1 << 16]; static int g_lines;
static void sink(const char *ln, void *u) { (void)u; strncat(g_out, ln, sizeof g_out - strlen(g_out) - 2); strcat(g_out, "\n"); g_lines++; }
#define HAS(s) do { const int h_ = strstr(g_out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)

static void t_names(void) {
    char b[16];
    dm_thread_comm("RenderThread", 0x1a3, 28, 1, b); CHECK(!strcmp(b, "RenderThread"));
    dm_thread_comm("idJobListWorker_12", 0x1a3, 28, 1, b); CHECK(!strcmp(b, "idJobListW~r_12") && strlen(b) == 15);
    dm_thread_comm("exactly15chars_", 1, 0, 0, b); CHECK(!strcmp(b, "exactly15chars"));   // (a trailing blank goes)
    dm_thread_comm("Audio Mixer", 1, 0, 0, b); CHECK(!strcmp(b, "Audio_Mixer"));
    dm_thread_comm("\xe4\xb8\xbb", 0x1001, 44, 0, b); CHECK(!strcmp(b, "g1001p44c0"));   // non-ASCII only: unknown
    dm_thread_comm("?", 0x2b, 16, 2, b); CHECK(!strcmp(b, "g2bp16c2"));
    dm_thread_comm(NULL, 0x2b, 16, -2, b); CHECK(!strcmp(b, "g2bp16c-2"));
    dm_thread_comm("", 0xffff8000u, 59, 3, b); CHECK(strlen(b) <= 15 && !strncmp(b, "gffff8000p59c", 13));
    printf("names: %s\n", b);
}

static void t_texmem(void) {
    const uint64_t M = 1048576;
    etr_texmem_rec r[8]; memset(r, 0, sizeof r);
    // 0: big BC7 2048^2 12 levels, drawn, all filled, pool 3
    r[0] = (etr_texmem_rec){.bytes = 6 * M, .serial = 10, .storage = 5 * M, .w = 2048, .h = 2048, .d = 1, .levels = 12, .layers = 1, .fills = 12, .vf = 145, .ptype = 3,
                            .has_img = 1, .bound = 1, .in_heap = 1, .drawn = 1};
    // 1: ASTC 4x4 decoded into RGBA8 (substitute), in a heap only, part filled, lazy
    r[1] = (etr_texmem_rec){.bytes = 16 * M, .serial = 11, .storage = 4 * M, .w = 2048, .h = 2048, .d = 1, .levels = 12, .layers = 1, .fills = 1, .vf = 37, .ptype = 3,
                            .has_img = 1, .sub = 2, .in_heap = 1};
    // 2: never selected, never filled RGBA8 256^2
    r[2] = (etr_texmem_rec){.bytes = 256 * 1024, .serial = 12, .storage = 256 * 1024, .w = 256, .h = 256, .d = 1, .levels = 1, .layers = 1, .vf = 37, .ptype = 1, .has_img = 1, .bound = 1};
    // 3: a render target (not a fill), RGBA16F 1280x720
    r[3] = (etr_texmem_rec){.bytes = 7 * M, .serial = 13, .w = 1280, .h = 720, .d = 1, .levels = 1, .layers = 1, .vf = 97, .ptype = 5, .has_img = 1, .bound = 1, .rt = 1, .drawn = 1};
    // 4: a storage image, virtual pool
    r[4] = (etr_texmem_rec){.bytes = 2 * M, .serial = 14, .w = 512, .h = 512, .d = 1, .levels = 1, .layers = 4, .vf = 98, .ptype = 8, .has_img = 1, .bound = 1, .storage_img = 1};
    // 5: alias over 0's storage (no bytes of its own); 6: no image (buffer texture); 7: tiny ASTC 8x8 sRGB, unknown pool, drawn, filled
    r[5] = (etr_texmem_rec){.serial = 15, .w = 2048, .h = 2048, .d = 1, .levels = 12, .layers = 1, .vf = 145, .ptype = 3, .has_img = 1, .alias = 1, .bound = 1};
    r[6] = (etr_texmem_rec){.serial = 16, .w = 64, .h = 1, .d = 1, .levels = 1, .vf = 0, .ptype = 2};
    r[7] = (etr_texmem_rec){.bytes = 32 * 1024, .serial = 17, .w = 64, .h = 64, .d = 1, .levels = 1, .layers = 1, .fills = 1, .vf = 172, .ptype = -1, .has_img = 1, .bound = 1, .drawn = 1};
    g_out[0] = 0; g_lines = 0;
    const int n = etr_vkn_texmem_report(r, 8, sink, NULL);
    printf("%s", g_out);
    CHECK(n == 5 && g_lines == 5);   // summary, formats, sizes, top (6 images: two lines of five)
    HAS("[vkn] tex mem: textures 8, images 6 = 31.3 MB (bound 15.3, lazy 16.0; no image 1, over another texture's storage 1; [3.1] on shared target memory 0 in 0 groups 0.0 MB)");
    HAS("kind: sampled 22.3 MB (4), render targets 7.0 MB (1), storage 2.0 MB (1)");
    HAS("selected: by a draw's set 13.0 MB (3), in a heap only (bindless reads unseen) 16.0 MB (1), NEVER 2.2 MB (2)");
    HAS("sampled filled: none 0.2 MB (1), part 16.0 MB (1), all 6.0 MB (2)");
    HAS("substitutes: BC 0.0 MB (0), ASTC 16.0 MB (1)");
    HAS("pool types 1:0.2 MB (1) 3:22.0 MB (2) 5:7.0 MB (1) virtual:2.0 MB (1) unknown:0.0 MB (1)");
    {   // [3.1 29.11] a row of three targets in one group: the group's bytes on one of them, the others 0 -> counted once
        etr_texmem_rec q[3]; memset(q, 0, sizeof q);
        for (int i = 0; i < 3; i++) q[i] = (etr_texmem_rec){.serial = 20 + (uint64_t)i, .w = 1280u - 8u * (uint32_t)i, .h = 720, .d = 1, .levels = 1, .layers = 1, .vf = 122, .ptype = 3, .has_img = 1, .bound = 1, .rt = 1, .grp = 1};
        q[2].bytes = 4 * M;
        char keep[sizeof g_out]; memcpy(keep, g_out, sizeof keep); g_out[0] = 0;
        etr_vkn_texmem_report(q, 3, sink, NULL);
        const int h1 = strstr(g_out, "textures 3, images 1 = 4.0 MB") != NULL, h2 = strstr(g_out, "[3.1] on shared target memory 3 in 1 groups 4.0 MB") != NULL;
        CHECK(h1); CHECK(h2); if (!h1 || !h2) printf("  group report: %s\n", g_out);
        memcpy(g_out, keep, sizeof keep);
    }
    HAS("[vkn] tex mem by format (MB, images): RGBA8 16.2 (2), RGBA16F 7.0 (1), BC7 6.0 (1), R32U 2.0 (1), ASTC8x8s 0.0 (1)");
    HAS("[vkn] tex mem by size of one image (MB, images): <=64K 0.0 (1), <=256K 0.2 (1), <=1M 0.0 (0), <=4M 2.0 (1), <=16M 29.0 (3), <=64M 0.0 (0), >64M 0.0 (0)");
    HAS("[vkn] tex mem top 6 (1..5): 1. #11 2048x2048x1 L12 A1 RGBA8 16.0 MB (storage 4.0) pool 3 sampled, filled 1/12 heap lazy; 2. #13 1280x720x1 L1 A1 RGBA16F 7.0 MB");
    HAS("3. #10 2048x2048x1 L12 A1 BC7 6.0 MB (storage 5.0) pool 3 sampled, filled 12/12 drawn;");
    char fb[16];
    CHECK(!strcmp(etr_vkn_texmem_fmt_name(146, fb), "BC7s") && !strcmp(etr_vkn_texmem_fmt_name(131, fb), "BC1") && !strcmp(etr_vkn_texmem_fmt_name(157, fb), "ASTC4x4"));
    CHECK(!strcmp(etr_vkn_texmem_fmt_name(147, fb), "ETC2") && !strcmp(etr_vkn_texmem_fmt_name(9999, fb), "f9999"));
    // empty table: the three lines, no top
    g_out[0] = 0; g_lines = 0; CHECK(etr_vkn_texmem_report(r, 0, sink, NULL) == 3);
    HAS("[vkn] tex mem: textures 0, images 0 = 0.0 MB");
    // the period: off without the switch; on: first report once images exist, then every 30 s (N >= 5: N s)
    unsetenv("DM_VK_NATIVE_TEXMEM");
    CHECK(etr_vkn_texmem_period() == 0 && !etr_vkn_texmem_due(1, 10));
}
static void t_due(void) {   // (a fresh process state: the period is read once)
    setenv("DM_VK_NATIVE_TEXMEM", "1", 1);
    CHECK(etr_vkn_texmem_period() == 30);
    CHECK(!etr_vkn_texmem_due(1000000000ull, 0));   // no images yet
    CHECK(etr_vkn_texmem_due(2000000000ull, 5));
    CHECK(!etr_vkn_texmem_due(12000000000ull, 5) && !etr_vkn_texmem_due(31000000000ull, 5));
    CHECK(etr_vkn_texmem_due(32000000000ull, 5));
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "due")) { t_due(); printf("%s: %d of %d\n", argv[0], g_checks - g_fails, g_checks); return g_fails != 0; }
    t_names(); t_texmem();
    char cmd[600]; snprintf(cmd, sizeof cmd, "%s due", argv[0]); const int r = system(cmd); CHECK(r == 0); g_checks += 5;
    if (g_fails) { printf("etr_vkn_r05_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_r05_test: %d checks passed\n", g_checks);
    return 0;
}
