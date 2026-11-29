// [ghost5 28.11] nvn_texsum.c (DM_VK_NATIVE_TEXSUM / DM_GFX_TEXSUM): the crc32, the id list, which events log, release stops the reads,
// a changed storage is reported by the frame check, an unwatched path logs nothing; 4 threads at once (TSan).
// gcc -std=c11 -D_GNU_SOURCE -O1 -g dm/gfx/nvn/tests/nvn_texsum_test.c dm/gfx/nvn/nvn_texsum.c -lpthread -o t && ./t 2> log
#include "../nvn_texsum.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
static char g_log[1 << 20]; static size_t g_n;
static int count(const char *needle) { int n = 0; for (const char *p = g_log; (p = strstr(p, needle)); p++) n++; return n; }
static uint8_t g_mem[4][256];
static void *thr(void *a) {
    const int k = (int)(intptr_t)a;
    for (int i = 0; i < 200; i++) {
        dm_texsum_fill(1, "filled", 0x100 + (uint64_t)k, g_mem[k], sizeof g_mem[k], g_mem[k], 64, 0, 0);
        if (k == 0) dm_texsum_frame(1, 1000 + (uint64_t)i);
    }
    return NULL;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(dm_texsum_crc32("123456789", 9) == 0xcbf43926u);
    setenv("DM_VK_NATIVE_TEXSUM", "546, 30079,0x10", 1);
    // capture stderr into g_log
    FILE *m = fmemopen(g_log, sizeof g_log - 1, "w"); CHECK(m != NULL);
    FILE *old = stderr; stderr = m; setvbuf(m, NULL, _IONBF, 0);
    CHECK(dm_texsum_on(1)); CHECK(!dm_texsum_on(0));
    memset(g_mem, 0, sizeof g_mem);
    dm_texsum_reg(1, 546, 0x100, g_mem[0], sizeof g_mem[0], 0x7a, 5, 5, 1);
    dm_texsum_reg(1, 30079, 0x101, g_mem[1], sizeof g_mem[1], 0x7c, 24, 24, 1);
    dm_texsum_reg(1, 16, 0x102, g_mem[2], sizeof g_mem[2], 0x25, 32, 32, 1);
    dm_texsum_reg(1, 7, 0x103, g_mem[3], sizeof g_mem[3], 0x25, 32, 32, 1);   // not watched
    dm_texsum_reg(0, 546, 0x100, g_mem[0], sizeof g_mem[0], 0x7a, 5, 5, 1);   // the old path is off
    fflush(m); g_n = strlen(g_log);
    CHECK(count("texsum vkn reg") == 3); CHECK(count("ALL ZERO") == 3); CHECK(count("texsum old") == 0); CHECK(count("serial 0x103") == 0);
    for (uint64_t fr = 1; fr <= 15 * 8; fr++) dm_texsum_frame(1, fr);   // the first 8 checks after a registration log
    fflush(m);
    CHECK(count("texsum vkn frame") == 3 * 8);
    g_mem[1][3] = 0x55;
    dm_texsum_frame(1, 15 * 9); fflush(m);
    CHECK(count("CHANGED from") == 1);
    dm_texsum_fill(1, "filled (CPU copy)", 0x101, g_mem[1], sizeof g_mem[1], g_mem[1], 16, 2, 0); fflush(m);
    CHECK(count("into the image (level 2 layer 0) 0x10 bytes") == 1);
    dm_texsum_release(1, 0x101); dm_texsum_release(1, 0x999); fflush(m);
    CHECK(count("texsum vkn release") == 1);
    const int before = count("id 30079 serial 0x101 storage");
    g_mem[1][4] = 0x66; dm_texsum_frame(1, 15 * 10); fflush(m);
    CHECK(count("id 30079 serial 0x101 storage") == before);   // released: not read any more
    pthread_t t[4];
    for (int k = 0; k < 4; k++) pthread_create(&t[k], NULL, thr, (void *)(intptr_t)k);
    for (int k = 0; k < 4; k++) pthread_join(t[k], NULL);
    fflush(m); stderr = old; fclose(m);
    printf("nvn_texsum_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
