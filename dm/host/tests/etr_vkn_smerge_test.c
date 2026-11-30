// [5.4а 30.11] Host test of hle_etr_vkn_smerge.c: the census of a fake render world in the image's layout (hle_etr_vkn_smerge.c header):
// instancing groups by program + mesh (pieces, the 64 KB window, small meshes, equal blocks), distinct programs / meshes, levels of detail,
// occlusion slots, blocks on an unmapped page (read through the pipe: no fault), and the static check against the previous walk.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_smerge.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

enum { NE = 10, NSURF = 100, GEO_SZ = 0x148 };
static uint8_t blk[1 << 20] __attribute__((aligned(256)));
static uint64_t P[8], vp[16];
static uint8_t world[0x2600] __attribute__((aligned(8)));
static uint8_t lod[NE], m_multi = 0x07, m_one = 0x01;
static const uint8_t *mask[NE];
static uint64_t flags[NE];
static uint8_t desc[12 * NSURF], geot[40 * NSURF], pre[12 * NSURF], shade[12 * NSURF], slot[12 * NSURF];
static uint32_t list[NE];
static uint8_t geo_m1[GEO_SZ], geo_m2[5][2 * GEO_SZ], geo_m3[3 * GEO_SZ];

static void W64(void *p, size_t o, uint64_t v) { memcpy((uint8_t *)p + o, &v, 8); }
static void W32(void *p, size_t o, uint32_t v) { memcpy((uint8_t *)p + o, &v, 4); }
static void W16(void *p, size_t o, uint16_t v) { memcpy((uint8_t *)p + o, &v, 2); }
static void mk_geo(uint8_t *g, int pieces, uint32_t voff, uint32_t ioff, uint32_t icount) {
    for (int j = 0; j < pieces; j++, g += GEO_SZ) { W16(g, 0x3c, 3); W32(g, 0x30, voff + 0x100 * (uint32_t)j); W16(g, 0x84, 4); W32(g, 0x78, ioff + 0x80 * (uint32_t)j); W32(g, 0xc4, icount); W32(g, 0xc8, 50); }
}
static void surf(uint32_t idx, int lodslot, const uint8_t *geo, uint32_t pieces, uint32_t wpre, uint32_t wshade, uint32_t a, uint32_t b, int32_t q) {
    W32(desc, 12 * idx + 8, pieces << 4);
    W64(geot, 40 * idx + 8 * (size_t)lodslot, (uint64_t)(uintptr_t)geo);
    W32(pre, 12 * idx, wpre); W32(pre, 12 * idx + 4, a); W32(pre, 12 * idx + 8, b);
    W32(shade, 12 * idx, wshade); W32(shade, 12 * idx + 4, a); W32(shade, 12 * idx + 8, b);
    W32(slot, 12 * idx, (uint32_t)q);
}

int main(void) {
    const uint32_t A8 = (uint32_t)((uint64_t)(uintptr_t)blk >> 8), P1 = 1u << 22 | 5u << 10, P2 = 2u << 22 | 5u << 10, P3 = 3u << 22 | 6u << 10, B = 0x777;
    for (size_t i = 0; i < sizeof blk; i++) blk[i] = (uint8_t)i;
    mk_geo(geo_m1, 1, 0x1000, 0x2000, 100);
    for (int k = 0; k < 5; k++) mk_geo(geo_m2[k], 2, 0x10000 + 0x1000 * (uint32_t)k, 0x20000 + 0x1000 * (uint32_t)k, 1000);
    mk_geo(geo_m3, 3, 0x50000, 0x60000, 500);
    // entities 0..9: surfaces 10 e + s; e9 none
    for (int e = 0; e < NE; e++) { list[e] = (uint32_t)e; flags[e] = (uint64_t)(10 * e) << 44 | (uint64_t)(e == 9 ? 0 : 2) << 32 | 1u << 18; }
    mask[3] = &m_multi; for (int e = 4; e < NE; e++) mask[e] = &m_one;
    lod[3] = 2;
    for (int e = 0; e <= 4; e++) {
        surf(10 * (uint32_t)e, lod[e], geo_m1, 1, P1, P3, A8 + (uint32_t)e, B, e <= 1 ? 7 : -1);
        surf(10 * (uint32_t)e + 1, lod[e], geo_m2[e], 2, P1, P3, e == 4 ? 1u : A8 + 0x40 + (uint32_t)e, B, e <= 1 ? 8 : -1);   // e4 s1: block on an unmapped page
    }
    surf(50, 0, geo_m1, 1, P2, P3, A8 + 5, B, -1);
    surf(60, 0, geo_m3, 3, P1, P3, A8 + 0x10, B, -1);
    surf(70, 0, geo_m3, 3, P1, P3, A8 + 0x810, B, -1);   // 0x80000 bytes from the other: not one window
    surf(80, 0, geo_m1, 1, P1, P3, A8 + 0, B, -1);       // equal to e0 s0 in everything
    for (int e = 5; e <= 8; e++) W32(desc, 12 * (size_t)(10 * e + 1) + 8, 1u << 4);   // s1 of 5..8: pieces but no geometry
    P[0] = (uint64_t)(uintptr_t)vp; P[2] = (uint64_t)(uintptr_t)list; W32(P, 0x20, NE);
    vp[0x30 / 8] = (uint64_t)(uintptr_t)world;
    W64(world, 0x48, (uint64_t)(uintptr_t)lod); W64(world, 0xa8, (uint64_t)(uintptr_t)flags); W64(world, 0x120, (uint64_t)(uintptr_t)mask);
    W64(world, 0x23f0, (uint64_t)(uintptr_t)desc); W64(world, 0x2480, (uint64_t)(uintptr_t)geot); W64(world, 0x2498, (uint64_t)(uintptr_t)shade);
    W64(world, 0x24b0, (uint64_t)(uintptr_t)pre); W64(world, 0x2528, (uint64_t)(uintptr_t)slot);

    etr_vkn_sm_res r; char b[2048];
    etr_vkn_smerge_reset();
    int n = etr_vkn_smerge_scan((uint64_t)(uintptr_t)P, &r, b, sizeof b, 1);
    printf("1: %s\n", b);
    CHECK(n == 14 && r.surfs == 14 && r.pieces == 23 && r.nogeo == 4 && r.queries == 4, "surfaces %d %u pieces %u nogeo %u queries %u", n, r.surfs, r.pieces, r.nogeo, r.queries);
    CHECK(r.ents == 10 && r.ents_one == 9 && r.ents_bad == 0, "entities %u one %u bad %u", r.ents, r.ents_one, r.ents_bad);
    const etr_vkn_sm_pass *p0 = &r.p[0], *p1 = &r.p[1];
    CHECK(p0->surfs == 14 && p0->pieces == 23 && p0->progs == 2 && p0->meshes == 7, "pre: surfs %u pieces %u progs %u meshes %u", p0->surfs, p0->pieces, p0->progs, p0->meshes);
    CHECK(p0->groups == 2 && p0->in_groups == 12 && p0->cut == 8 && p0->cut_win == 5 && p0->cut_small == 5 && p0->ident == 1,
          "pre groups %u in %u cut %u win %u small %u ident %u", p0->groups, p0->in_groups, p0->cut, p0->cut_win, p0->cut_small, p0->ident);
    CHECK(p0->top_n[0] == 6 && p0->top_pieces[0] == 1 && p0->top_idx[0] == 100 && p0->top_n[1] == 2 && p0->top_pieces[1] == 3 && p0->top_idx[1] == 500 && !p0->top_n[2], "pre top");
    CHECK(p1->progs == 1 && p1->groups == 2 && p1->cut == 9 && p1->cut_win == 6 && p1->ident == 1, "shade progs %u groups %u cut %u win %u ident %u", p1->progs, p1->groups, p1->cut, p1->cut_win, p1->ident);
    CHECK(r.content_read == 13, "read %u (one block unmapped)", r.content_read);
    CHECK(r.prev == 0 && strstr(b, "no previous walk") && strstr(b, "biggest groups (surfaces x draws, indices): 6x1 100 2x3 500"), "first walk: %s", b);
    // 2: nothing changed
    n = etr_vkn_smerge_scan((uint64_t)(uintptr_t)P, &r, b, sizeof b, 0);
    printf("2: %s\n", b);
    CHECK(r.prev == 14 && r.same_addr == 14 && r.same_content == 13 && r.same_mesh == 14, "static: prev %u addr %u content %u mesh %u", r.prev, r.same_addr, r.same_content, r.same_mesh);
    CHECK(r.bake_surfs == 11 && r.bake_pieces == 18 && r.bake_cut == 16 && r.bake_query == 4, "bake %u %u cut %u q %u", r.bake_surfs, r.bake_pieces, r.bake_cut, r.bake_query);
    CHECK(!strstr(b, "biggest"), "detail off");
    // 3: the block of e0 s0 (also e8 s0) rewritten, the block of e1 s1 moved
    blk[0] ^= 0xff;
    W32(pre, 12 * 11 + 4, A8 + 0x60);
    n = etr_vkn_smerge_scan((uint64_t)(uintptr_t)P, &r, b, sizeof b, 0);
    printf("3: %s\n", b);
    CHECK(r.same_addr == 13 && r.same_content == 10 && r.bake_surfs == 8, "after changes: addr %u content %u bake %u", r.same_addr, r.same_content, r.bake_surfs);
    // the edges
    W32(P, 0x20, 0);
    n = etr_vkn_smerge_scan((uint64_t)(uintptr_t)P, &r, b, sizeof b, 0);
    CHECK(n == 0 && strstr(b, "between frames"), "empty list: %d %s", n, b);
    CHECK(etr_vkn_smerge_scan(0, &r, b, sizeof b, 0) == -1, "null");
    W32(P, 0x20, NE); list[2] = 0x7fffffff;
    n = etr_vkn_smerge_scan((uint64_t)(uintptr_t)P, &r, b, sizeof b, 0);
    CHECK(r.ents_bad == 1 && r.ents == 9, "bad index: bad %u ents %u", r.ents_bad, r.ents);
    CHECK(etr_vkn_smerge_install() == 0, "default off");
    etr_vkn_smerge_census();   // off: nothing
    printf("%s\n", fails ? "FAILED" : "OK etr_vkn_smerge_test");
    return fails != 0;
}
