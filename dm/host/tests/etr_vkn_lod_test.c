// [lod 29.11] Host test of hle_etr_vkn_lod.c: the census of a fake LOD job parameter block in the image's layout (hle_etr_vkn_lod.c header).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_lod.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)
int main(void) {
    enum { N = 64 };
    static uint64_t P[8], vp[16], world[0x140 / 8];
    static uint8_t lod[N], m3 = 0x07, m1 = 0x01, m5 = 0x1f;
    static const uint8_t *mask[N];
    static uint8_t thr[N * 0x34];
    static uint32_t list[N];
    for (int i = 0; i < N; i++) { lod[i] = 0; mask[i] = NULL; }
    // visible: 0..9; 0..3 no mask (LOD0 only), 4..5 mask 1, 6..7 three levels (6 at LOD 2), 8 five levels at LOD 4, 9 dropped (5)
    for (int i = 0; i < 10; i++) list[i] = (uint32_t)i;
    mask[4] = mask[5] = &m1; mask[6] = mask[7] = &m3; mask[8] = &m5; mask[9] = &m3;
    lod[6] = 2; lod[8] = 4; lod[9] = 5;
    float t[4] = {10, 20, 0, 0}; memcpy(thr + 6 * 0x34 + 0x14, t, sizeof t); memcpy(thr + 8 * 0x34 + 0x14, t, sizeof t);
    P[0] = (uint64_t)(uintptr_t)vp; P[2] = (uint64_t)(uintptr_t)list; *(int *)((char *)P + 0x20) = 10;
    vp[0x30 / 8] = (uint64_t)(uintptr_t)world;
    world[0x48 / 8] = (uint64_t)(uintptr_t)lod; world[0x120 / 8] = (uint64_t)(uintptr_t)mask; world[0x138 / 8] = (uint64_t)(uintptr_t)thr;
    char b[1100];
    int n = etr_vkn_lod_scan((uint64_t)(uintptr_t)P, 1, b, sizeof b);
    printf("%s\n", b);
    CHECK(n == 10, "n %d", n);
    CHECK(strstr(b, "level 0/1/2/3/4 = 7/0/1/0/1 (other 1)"), "levels: %s", b);
    CHECK(strstr(b, "levels per entity 1/2/3/4/5 = 6/0/3/0/1 (no mask = LOD0 only 4)"), "masks: %s", b);
    CHECK(strstr(b, "with levels 4, of them not at LOD0 3, all thresholds 0 2"), "multi: %s", b);
    CHECK(strstr(b, "#6 m07 l2 t10/20/0/0"), "detail: %s", b);
    *(int *)((char *)P + 0x20) = 0;
    n = etr_vkn_lod_scan((uint64_t)(uintptr_t)P, 0, b, sizeof b);
    CHECK(n == 0 && strstr(b, "between frames"), "empty: %d %s", n, b);
    CHECK(etr_vkn_lod_scan(0, 0, b, sizeof b) == -1, "null");
    CHECK(etr_vkn_lod_install(NULL, 0) == 0, "install on the host");
    etr_vkn_lod_census();
    printf("%s\n", fails ? "FAILED" : "OK etr_vkn_lod_test");
    return fails != 0;
}
