// [ETERNAL route B] Host test of dm/gfx/vkn/vkn_pso.c (package 2.2) against tests/vkn_mock_vk.h:
//   expect    every value of every field of the state word against vkn_pso_expect.h - generated from work/re-native/glstate_bits.tsv
//             (gen_pso_expect.py), not from the code: the NVN value RB_GL_State passes and the Vulkan value in the create info;
//             single bits, the enable masks, the raw stencil bytes, the bits that are no GPU state (they never change a key);
//   offset    the polygon-offset enables rule (bit 12 and factor / units, LINE -> 2, FILL -> 4);
//   key       normalisation (no colour target, no depth / no depth test, no stencil aspect), hash != 0, memcmp identity;
//   vtx       content ids: equal content one id, the tail beyond nattr / nstream ignored, disabled attributes' streams ignored;
//   ci        the whole create info of a typical draw: stages, vertex input (+ the constant binding for read-but-missing locations),
//             topology / restart / tessellation, raster, depth-stencil (stencil both faces), blend on every target, the 7 dynamic
//             states; LINE without fillModeNonSolid -> FILL (fixup);
//   table     build once, hit after; a failing build cached as failed; 8 threads x 64 keys at once (TSan: lock-free lookups, never
//             two builds of one key).
// Ends with "vkn_pso_test: N checks passed" (exit 0). Build + run: tests/vkn_host_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vkn_mock_vk.h"
#include "../vkn.h"
#include "../vkn_pso.h"
#include "vkn_pso_expect.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { const long long a_ = (long long)(a), b_ = (long long)(b); __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); \
    if (a_ != b_) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, a_, b_); } } while (0)

static VkPipelineLayout g_pl; static VkRenderPass g_rp;
#define MOD(n) ((VkShaderModule)(uintptr_t)(0x5000u + (n) * 0x10u))
static vkn_pso_src src_vf(void) {
    vkn_pso_src s; memset(&s, 0, sizeof s);
    s.mod[0] = MOD(1); s.mod[4] = MOD(2); s.layout = g_pl; s.pass = g_rp;
    return s;
}
static vkn_pso_key key_of(uint64_t word, uint32_t nrt) {
    vkn_pso_key k; memset(&k, 0, sizeof k);
    k.word = word; k.nrt = (uint8_t)nrt; k.prim = 4; k.prog = 0x1234; k.depth_fmt = 0x36;
    for (uint32_t i = 0; i < nrt; i++) k.fmt[i] = 0x25;
    return k;
}
static int nvn_field(const vkn_pso_nvn *n, int lo) {   // which decoded member a table row is (by its bit position)
    switch (lo) {
        case 0: return n->blend_src; case 3: return n->blend_dst; case 13: return n->depth_func; case 18: return n->blend_eq;
        case 36: return n->stencil_func; case 39: return n->sfail; case 42: return n->szfail; case 45: return n->szpass;
        default: return -1000;
    }
}
static int vk_field(const vkn_pso_ci *c, int lo) {   // the same field in the create info
    switch (lo) {
        case 0: return c->att[0].srcColorBlendFactor; case 3: return c->att[0].dstColorBlendFactor; case 13: return c->ds.depthCompareOp;
        case 18: return c->att[0].colorBlendOp; case 36: return c->ds.front.compareOp; case 39: return c->ds.front.failOp;
        case 42: return c->ds.front.depthFailOp; case 45: return c->ds.front.passOp;
        default: return -1000;
    }
}
static int bit_field(const vkn_pso_nvn *n, int bit) {
    switch (bit) {
        case 6: return n->depth_write; case 7: case 8: case 9: case 10: return n->write[bit - 7]; case 11: return n->poly_mode;
        case 15: case 16: return n->cull; case 50: return n->front; case 51: return n->depth_test; default: return -1000;
    }
}

static void test_expect(void) {
    printf("expectation table: %d rows of glstate_bits.tsv, %zu enum fields, %zu bits\n", PSO_EXP_TSV_ROWS, sizeof k_exp_enum / sizeof *k_exp_enum, sizeof k_exp_bit / sizeof *k_exp_bit);
    CHECK_EQ(sizeof k_exp_enum / sizeof *k_exp_enum, 8);
    const vkn_pso_src s = src_vf();
    for (size_t r = 0; r < sizeof k_exp_enum / sizeof *k_exp_enum; r++) {
        const pso_exp_enum *e = &k_exp_enum[r];
        for (int v = 0; v < 1 << e->width; v++) {
            // a stencil op / func needs the stencil test on to reach the create info: the row's own value turns it on except value 0,
            // so the other stencil bits carry a 1 there
            uint64_t w = (uint64_t)v << e->lo;
            if (e->lo >= 36 && !v) w |= e->lo == 36 ? 1ull << 39 : 1ull << 36;
            vkn_pso_nvn n; vkn_pso_decode(w, &n);
            const int got = nvn_field(&n, e->lo);
            if (got != e->nvn[v]) printf("  %s value %d: NVN %d, the table says %d (%s)\n", e->field, v, got, e->nvn[v], e->src);
            CHECK_EQ(got, e->nvn[v]);
            const vkn_pso_key k = key_of(vkn_pso_key_word(w, 1, 3), 1);
            vkn_pso_ci c; CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &c), 0);
            if (e->lo == 13) {   // the depth func of the key: a normalised word keeps it (depth test on, depth target)
                CHECK_EQ(c.ds.depthCompareOp, e->vk[v]);
            } else CHECK_EQ(vk_field(&c, e->lo), e->vk[v]);
            if (e->lo == 0 || e->lo == 3) CHECK_EQ(e->lo ? c.att[0].dstAlphaBlendFactor : c.att[0].srcAlphaBlendFactor, e->vk[v]);   // alpha = colour
            if (e->lo == 18) CHECK_EQ(c.att[0].alphaBlendOp, e->vk[v]);
            if (e->lo >= 36) { CHECK_EQ(vk_field(&c, e->lo), e->lo == 36 ? (int)c.ds.back.compareOp : e->lo == 39 ? (int)c.ds.back.failOp : e->lo == 42 ? (int)c.ds.back.depthFailOp : (int)c.ds.back.passOp); }
        }
    }
    for (size_t r = 0; r < sizeof k_exp_bit / sizeof *k_exp_bit; r++) {
        const pso_exp_bit *b = &k_exp_bit[r];
        if (b->nvn_set == -2) continue;   // polygon offset: test_offset
        vkn_pso_nvn n;
        vkn_pso_decode(1ull << b->bit, &n);
        if (b->other >= 0) {   // cull FRONT: only with bit 15 clear; set with bit 15 -> bit 15's value
            CHECK_EQ(bit_field(&n, b->bit), b->nvn_set);
            vkn_pso_decode(1ull << b->bit | 1ull << b->other, &n); CHECK_EQ(bit_field(&n, b->bit), 0);
        } else CHECK_EQ(bit_field(&n, b->bit), b->nvn_set);
        vkn_pso_decode(0, &n);
        if (b->nvn_clear >= 0) CHECK_EQ(bit_field(&n, b->bit), b->nvn_clear);
    }
    // the same bits in the create info
    { const vkn_pso_src s2 = src_vf(); vkn_pso_ci c;
      vkn_pso_key k = key_of(vkn_pso_key_word(0x4000ull | 1u << 7 | 1u << 9, 2, 3), 2); vkn_pso_fill_ci(&k, &s2, 1, &c);
      CHECK_EQ(c.att[0].colorWriteMask, VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_A_BIT); CHECK_EQ(c.att[1].colorWriteMask, c.att[0].colorWriteMask);
      k = key_of(vkn_pso_key_word(0x4000ull | 1u << 15, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c); CHECK_EQ(c.rs.cullMode, VK_CULL_MODE_NONE);
      k = key_of(vkn_pso_key_word(0x4000ull | 1u << 16, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c); CHECK_EQ(c.rs.cullMode, VK_CULL_MODE_FRONT_BIT);
      k = key_of(vkn_pso_key_word(0x4000ull, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c); CHECK_EQ(c.rs.cullMode, VK_CULL_MODE_BACK_BIT);
      CHECK_EQ(c.rs.frontFace, VK_FRONT_FACE_COUNTER_CLOCKWISE); CHECK_EQ(c.rs.polygonMode, VK_POLYGON_MODE_FILL); CHECK(c.ds.depthTestEnable && c.ds.depthWriteEnable);
      CHECK(!c.att[0].blendEnable && !c.ds.stencilTestEnable && !c.rs.depthBiasEnable);
      k = key_of(vkn_pso_key_word(0x4000ull | 1ull << 50 | 1u << 11 | 1u << 6, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c);
      CHECK_EQ(c.rs.frontFace, VK_FRONT_FACE_CLOCKWISE); CHECK_EQ(c.rs.polygonMode, VK_POLYGON_MODE_LINE); CHECK(c.ds.depthTestEnable && !c.ds.depthWriteEnable);
      vkn_pso_src s3 = s2; s3.lower_left = 1; vkn_pso_fill_ci(&k, &s3, 1, &c); CHECK_EQ(c.rs.frontFace, VK_FRONT_FACE_COUNTER_CLOCKWISE);
      vkn_pso_fill_ci(&k, &s2, 0, &c); CHECK_EQ(c.rs.polygonMode, VK_POLYGON_MODE_FILL); CHECK(c.fixups & VKN_PSO_FIX_LINE_AS_FILL);   // no fillModeNonSolid
      k = key_of(vkn_pso_key_word(0x4000ull | 1ull << 51, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c); CHECK(!c.ds.depthTestEnable && !c.ds.depthWriteEnable);
      k = key_of(vkn_pso_key_word(0x4000ull | 1u << 12, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c); CHECK(c.rs.depthBiasEnable); }
    // enable masks: blend on for any bit of 0-5 / 18-19 (Switch rule; ONE/ZERO with MIN is on), stencil on for any bit of 36-47
    for (size_t r = 0; r < sizeof k_exp_mask / sizeof *k_exp_mask; r++) {
        const int blend = strstr(k_exp_mask[r].field, "blend") != NULL;
        CHECK_EQ(blend ? VKN_PSO_BLEND_BITS : VKN_PSO_STENCIL_BITS, k_exp_mask[r].mask);
        for (int b = 0; b < 64; b++) {
            vkn_pso_nvn n; vkn_pso_decode(1ull << b, &n);
            CHECK_EQ(blend ? n.blend_en : n.stencil_test, (int)(k_exp_mask[r].mask >> b & 1));
        }
    }
    { const vkn_pso_src s2 = src_vf(); vkn_pso_ci c; vkn_pso_key k = key_of(vkn_pso_key_word(0x4000ull | 2ull << 18, 1, 3), 1); vkn_pso_fill_ci(&k, &s2, 1, &c);
      CHECK(c.att[0].blendEnable); CHECK_EQ(c.att[0].colorBlendOp, VK_BLEND_OP_MIN); CHECK_EQ(c.att[0].srcColorBlendFactor, VK_BLEND_FACTOR_ONE); CHECK_EQ(c.att[0].dstColorBlendFactor, VK_BLEND_FACTOR_ZERO); }
    // raw bytes
    for (size_t r = 0; r < sizeof k_exp_raw / sizeof *k_exp_raw; r++)
        for (int v = 0; v < 256; v += 17) {
            vkn_pso_nvn n; vkn_pso_decode((uint64_t)v << k_exp_raw[r].lo | 0x4000, &n);
            CHECK_EQ(k_exp_raw[r].lo == 20 ? n.stencil_ref : n.stencil_mask, v);
        }
    // not GPU state (and the dynamic stencil bytes): never change the key word
    for (size_t r = 0; r < sizeof k_exp_not_gpu / sizeof *k_exp_not_gpu; r++)
        for (int b = k_exp_not_gpu[r][0]; b <= k_exp_not_gpu[r][1]; b++) CHECK_EQ(vkn_pso_key_word(0x4000ull | 1ull << b, 1, 3), vkn_pso_key_word(0x4000ull, 1, 3));
    for (int b = 20; b < 36; b++) CHECK_EQ(vkn_pso_key_word(0x4000ull | 1ull << b, 1, 3), vkn_pso_key_word(0x4000ull, 1, 3));
    // every bit the mask keeps changes the key with a full target set
    int kept = 0;
    for (int b = 0; b < 64; b++) if (VKN_PSO_WORD_MASK >> b & 1) { kept++; CHECK(vkn_pso_key_word(1ull << b, 1, 3) != vkn_pso_key_word(0, 1, 3) || b == 6 || b == 13 || b == 14); }
    CHECK_EQ(kept, 19 + 12 + 2);   // 0-16, 18, 19; 36-47; 50, 51
}

static void test_offset(void) {
    CHECK_EQ(vkn_pso_offset_enables(0, 1.0f, 1.0f), 0);
    CHECK_EQ(vkn_pso_offset_enables(1u << 12, 0.0f, 0.0f), 0);
    CHECK_EQ(vkn_pso_offset_enables(1u << 12, 0.0f, -2.0f), 4);
    CHECK_EQ(vkn_pso_offset_enables(1u << 12, 1.0f, 0.0f), 4);
    CHECK_EQ(vkn_pso_offset_enables(1u << 12 | 1u << 11, 1.0f, 0.0f), 2);
    vkn_pso_nvn n; vkn_pso_decode(1u << 12 | 1u << 17, &n); CHECK(n.poly_offset && n.a2c);
}

static void test_key(void) {
    // no colour target: blend / masks cleared
    CHECK_EQ(vkn_pso_key_word(0x4000ull | 0x3f | 0x780 | 0xc0000, 0, 3), 0x4000ull);
    // no depth aspect or depth test off: test off, write off, func 0
    CHECK_EQ(vkn_pso_key_word(0x4000ull, 1, 0), 1ull << 51 | 1ull << 6);
    CHECK_EQ(vkn_pso_key_word(0x6000ull | 1ull << 51, 1, 3), 1ull << 51 | 1ull << 6);
    CHECK_EQ(vkn_pso_key_word(0x0ull | 1ull << 51 | 1ull << 6, 1, 3), vkn_pso_key_word(0x6000ull | 1ull << 51, 1, 3));
    // no stencil aspect: stencil bits cleared (D32F)
    CHECK_EQ(vkn_pso_key_word(0x4000ull | 0xfffull << 36, 1, 1), 0x4000ull);
    CHECK_EQ(vkn_pso_key_word(0x4000ull | 0xfffull << 36, 1, 3), 0x4000ull | 0xfffull << 36);
    CHECK_EQ(vkn_pso_depth_aspects(0x36), 3); CHECK_EQ(vkn_pso_depth_aspects(0x34), 1); CHECK_EQ(vkn_pso_depth_aspects(0x31), 2); CHECK_EQ(vkn_pso_depth_aspects(0x25), 0);
    vkn_pso_key a = key_of(0x4000, 1), b = key_of(0x4000, 1);
    CHECK(vkn_pso_key_hash(&a) == vkn_pso_key_hash(&b) && vkn_pso_key_hash(&a) != 0);
    b.fmt[0] = 0x26; CHECK(vkn_pso_key_hash(&a) != vkn_pso_key_hash(&b));
    b = a; b.prim = 5; CHECK(vkn_pso_key_hash(&a) != vkn_pso_key_hash(&b));
    b = a; b.restart = 1; CHECK(vkn_pso_key_hash(&a) != vkn_pso_key_hash(&b));
    // Vulkan enum helpers out of range
    int bad = 0; vkn_pso_vk_factor(0, &bad); vkn_pso_vk_blend_op(9, &bad); vkn_pso_vk_compare(0, &bad); vkn_pso_vk_stencil_op(9, &bad); vkn_pso_vk_topology(7, &bad);
    CHECK_EQ(bad, 5);
    CHECK_EQ(vkn_pso_vk_topology(5, NULL), VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP); CHECK_EQ(vkn_pso_vk_topology(1, NULL), VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
    CHECK_EQ(vkn_pso_vk_vertex_format(0x25), VK_FORMAT_R8G8B8A8_UNORM); CHECK_EQ(vkn_pso_vk_vertex_format(0x2e), VK_FORMAT_R32G32B32A32_SFLOAT);
    CHECK_EQ(vkn_pso_vk_vertex_format(0x16), VK_FORMAT_R32G32_SFLOAT); CHECK_EQ(vkn_pso_vk_vertex_format(0x55), VK_FORMAT_UNDEFINED);
    CHECK_EQ(vkn_pso_vk_vertex_format(0x5a), VK_FORMAT_R16G16_SSCALED);
}

static vkn_pso_vtx vtx2(uint32_t stride0) {
    vkn_pso_vtx v; memset(&v, 0, sizeof v);
    v.nattr = 3; v.nstream = 2;
    v.a[0].fmt = 0x22; v.a[0].stream = 0; v.a[0].offset = 0;      // RGB32F position
    v.a[1].fmt = 0x25; v.a[1].stream = 1; v.a[1].offset = 4;      // RGBA8 colour
    v.a[2].fmt = 0;                                              // disabled
    v.s[0].stride = stride0; v.s[1].stride = 8;
    return v;
}
static void test_vtx(void) {
    vkn_pso_vtx a = vtx2(12), b = vtx2(12);
    const uint32_t ia = vkn_pso_vtx_id(&a);
    CHECK(ia != 0);
    b.a[5].fmt = 0x2e; b.s[7].stride = 99; b.a[2].stream = 3; b.a[2].offset = 77;   // beyond nattr / nstream, disabled attribute's stream: ignored
    CHECK_EQ(vkn_pso_vtx_id(&b), ia);
    b = vtx2(16); const uint32_t ib = vkn_pso_vtx_id(&b);
    CHECK(ib && ib != ia);
    const vkn_pso_vtx *g = vkn_pso_vtx_get(ia); CHECK(g && g->s[0].stride == 12 && g->a[1].fmt == 0x25);
    CHECK(vkn_pso_vtx_get(0) == NULL && vkn_pso_vtx_get(4000) == NULL);
}

static void test_ci(void) {
    vkn_pso_vtx v = vtx2(12); const uint32_t id = vkn_pso_vtx_id(&v);
    vkn_pso_key k = key_of(vkn_pso_key_word(0x4000ull | 4 | 5u << 3 | 1ull << 36 | 2ull << 45 | 0x55ull << 20, 2, 3), 2);   // SRC_ALPHA / 1-SRC_ALPHA, stencil LESS, pass REPLACE
    k.vtx = id; k.prim = 5; k.restart = 1;
    vkn_pso_src s = src_vf(); s.vs_inputs = 1u << 0 | 1u << 1 | 1u << 3;   // location 3 is read but not fed: the constant binding
    s.mod[3] = MOD(3);   // a geometry stage
    vkn_pso_ci c; CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &c), 0);
    CHECK_EQ(c.gp.stageCount, 3); CHECK_EQ(c.st[0].stage, VK_SHADER_STAGE_VERTEX_BIT); CHECK_EQ(c.st[1].stage, VK_SHADER_STAGE_GEOMETRY_BIT); CHECK_EQ(c.st[2].stage, VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK(c.st[2].module == MOD(2) && !strcmp(c.st[0].pName, "main"));
    CHECK_EQ(c.vi.vertexAttributeDescriptionCount, 3); CHECK_EQ(c.vi.vertexBindingDescriptionCount, 3);
    CHECK(c.va[0].location == 0 && c.va[0].format == VK_FORMAT_R32G32B32_SFLOAT && c.va[0].binding == 0);
    CHECK(c.va[1].location == 1 && c.va[1].format == VK_FORMAT_R8G8B8A8_UNORM && c.va[1].binding == 1 && c.va[1].offset == 4);
    CHECK(c.va[2].location == 3 && c.va[2].binding == VKN_PSO_NULL_BINDING && c.va[2].format == VK_FORMAT_R32G32B32A32_SFLOAT);
    CHECK(c.vb[0].binding == 0 && c.vb[0].stride == 12 && c.vb[1].stride == 8 && c.vb[2].binding == VKN_PSO_NULL_BINDING && c.vb[2].stride == 0);
    CHECK_EQ(c.ia.topology, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP); CHECK(c.ia.primitiveRestartEnable); CHECK(c.gp.pTessellationState == NULL);
    CHECK_EQ(c.cb.attachmentCount, 2);
    for (int i = 0; i < 2; i++) {
        CHECK(c.att[i].blendEnable); CHECK_EQ(c.att[i].srcColorBlendFactor, VK_BLEND_FACTOR_SRC_ALPHA); CHECK_EQ(c.att[i].dstColorBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
        CHECK_EQ(c.att[i].colorWriteMask, 0xf);
    }
    CHECK(c.ds.stencilTestEnable); CHECK_EQ(c.ds.front.compareOp, VK_COMPARE_OP_LESS); CHECK_EQ(c.ds.front.passOp, VK_STENCIL_OP_REPLACE); CHECK_EQ(c.ds.back.passOp, VK_STENCIL_OP_REPLACE);
    CHECK_EQ(c.ds.front.reference, 0);   // dynamic: the stencil byte of the word never reaches the create info
    CHECK_EQ(c.dy.dynamicStateCount, 7);
    int seen = 0; for (uint32_t i = 0; i < c.dy.dynamicStateCount; i++) for (int j = 0; j < 7; j++) if (c.dyn[i] == vkn_pso_dynamic[j]) seen |= 1 << j;
    CHECK_EQ(seen, 0x7f);
    CHECK(c.gp.layout == g_pl && c.gp.renderPass == g_rp && c.gp.pViewportState->viewportCount == 1);
    CHECK_EQ(c.ms.rasterizationSamples, VK_SAMPLE_COUNT_1_BIT); CHECK(!c.ms.alphaToCoverageEnable);
    CHECK_EQ(c.fixups, 0);
    // tessellation: patch list
    s.mod[1] = MOD(4); s.mod[2] = MOD(5); s.patch_points = 4; CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &c), 0);
    CHECK_EQ(c.ia.topology, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST); CHECK(c.gp.pTessellationState && c.ts.patchControlPoints == 4); CHECK_EQ(c.gp.stageCount, 5);
    // no vertex stage: refused
    s.mod[0] = VK_NULL_HANDLE; CHECK(vkn_pso_fill_ci(&k, &s, 1, &c) != 0);
    // an unknown vertex format: dropped, fixup
    v.a[0].fmt = 0x55; k.vtx = vkn_pso_vtx_id(&v); s = src_vf(); CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &c), 0); CHECK(c.fixups & VKN_PSO_FIX_VTX_FORMAT);
    CHECK_EQ(c.vi.vertexAttributeDescriptionCount, 1);
}

static void test_table(void) {
    vkn_pso_reset();
    vkn_pso_key k = key_of(vkn_pso_key_word(0x4000, 1, 3), 1);
    const vkn_pso_src s = src_vf();
    CHECK(vkn_pso_get(&k, NULL, NULL, NULL) == VK_NULL_HANDLE);   // no source, not built
    int built = 0; uint64_t ns = 1;
    const uint64_t p0 = mk_live(MK_PIPE);
    VkPipeline p = vkn_pso_get(&k, &s, &built, &ns);
    CHECK(p != VK_NULL_HANDLE && built == 1); CHECK_EQ(mk_live(MK_PIPE), p0 + 1);
    CHECK(vkn_pso_get(&k, &s, &built, NULL) == p && built == 0);
    CHECK(vkn_pso_get(&k, NULL, NULL, NULL) == p);
    // the mock kept the create info
    pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)p, MK_PIPE); const int ndyn = o ? (int)o->gp.ndyn : -1, nst = o ? (int)o->gp.nst : -1; pthread_mutex_unlock(&mk_mu);
    CHECK_EQ(ndyn, 7); CHECK_EQ(nst, 2);
    CHECK_EQ(mk_live(MK_PCACHE), 1);
    // a failing build: cached as failed (no second create)
    vkn_pso_key kb = k; kb.prog = 0xbad; vkn_pso_src sb = s; sb.mod[0] = MK_BAD_MODULE;
    const int fails0 = mk_pipe_fail_calls;
    CHECK(vkn_pso_get(&kb, &sb, &built, NULL) == VK_NULL_HANDLE && built == 1);
    CHECK(vkn_pso_get(&kb, &sb, &built, NULL) == VK_NULL_HANDLE && built == 0);
    CHECK_EQ(mk_pipe_fail_calls, fails0 + 1);
    vkn_pso_stats st; vkn_pso_stats_get(&st);
    CHECK_EQ(st.entries, 2); CHECK_EQ(st.pipelines, 1); CHECK_EQ(st.failed, 1); CHECK_EQ(st.builds, 2); CHECK(st.hits >= 2);
}

// [3.3 26.11] the warm-up's doors: the cache loader (once, its bytes reach vkCreatePipelineCache), the build hook (after every build),
// vkn_pso_ready, the builds-at-once peak
static int g_loads, g_hooks; static vkn_pso_key g_hk; static VkPipeline g_hp;
static size_t t_loader(void **data) {
    g_loads++;
    if (!data) return 0;
    uint8_t *b = malloc(40); const uint32_t h[4] = {32, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, 0x5143, 0}; memcpy(b, h, 16); memset(b + 16, 0, 16);
    const uint64_t v = 0x1234; memcpy(b + 32, &v, 8); *data = b; return 40;
}
static void t_hook(const vkn_pso_key *k, const vkn_pso_src *src, VkPipeline p, uint64_t ns) { (void)src; (void)ns; g_hooks++; g_hk = *k; g_hp = p; }
static void test_warm(void) {
    vkn_pso_reset();
    vkn_pso_set_cache_loader(t_loader); vkn_pso_set_build_hook(t_hook);
    const int l0 = mk_pc_loaded;
    vkn_pso_key k = key_of(vkn_pso_key_word(0x4000, 1, 3), 1); k.prog = 0x777;
    const vkn_pso_src s = src_vf();
    CHECK(!vkn_pso_ready(&k));
    int built = 0; const VkPipeline p = vkn_pso_get(&k, &s, &built, NULL);
    CHECK(p && built); CHECK_EQ(g_loads, 1); CHECK_EQ(mk_pc_loaded, l0 + 1);
    CHECK_EQ(g_hooks, 1); CHECK(g_hp == p && !memcmp(&g_hk, &k, sizeof k)); CHECK(vkn_pso_ready(&k));
    CHECK(vkn_pso_get(&k, &s, &built, NULL) == p && !built); CHECK_EQ(g_hooks, 1);   // a hit: no hook
    CHECK(vkn_pso_cache() != VK_NULL_HANDLE); CHECK_EQ(g_loads, 1);                    // the loader once
    uint32_t peak = 0; CHECK_EQ(vkn_pso_inflight(&peak), 0); CHECK(peak >= 1);
    vkn_pso_set_cache_loader(NULL); vkn_pso_set_build_hook(NULL);
}
enum { TH = 8, TKEYS = 64, TROUNDS = 40 };
static VkPipeline g_seen[TH][TKEYS];
static void *worker(void *arg) {
    const int t = (int)(intptr_t)arg;
    const vkn_pso_src s = src_vf();
    for (int r = 0; r < TROUNDS; r++)
        for (int i = 0; i < TKEYS; i++) {
            const int j = (i * 7 + t * 13 + r) % TKEYS;
            vkn_pso_key k = key_of(vkn_pso_key_word(0x4000, 1, 3), 1); k.prog = 0x10000 + (uint64_t)j;
            const VkPipeline p = vkn_pso_get(&k, &s, NULL, NULL);
            if (!g_seen[t][j]) g_seen[t][j] = p; else if (g_seen[t][j] != p) __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED);
        }
    return NULL;
}
static void test_threads(void) {
    vkn_pso_reset();
    const uint64_t p0 = mk_created[MK_PIPE];
    pthread_t th[TH];
    for (int t = 0; t < TH; t++) pthread_create(&th[t], NULL, worker, (void *)(intptr_t)t);
    for (int t = 0; t < TH; t++) pthread_join(th[t], NULL);
    CHECK_EQ(mk_created[MK_PIPE] - p0, TKEYS);   // never two builds of one key
    for (int j = 0; j < TKEYS; j++) for (int t = 1; t < TH; t++) CHECK(g_seen[t][j] == g_seen[0][j] && g_seen[0][j]);
    { uint32_t peak = 0; CHECK_EQ(vkn_pso_inflight(&peak), 0); CHECK(peak >= 1 && peak <= TH); }   // [3.3 26.11]
    vkn_pso_stats st; vkn_pso_stats_get(&st);
    CHECK_EQ(st.builds, TKEYS); CHECK_EQ(st.lookups, (uint64_t)TH * TKEYS * TROUNDS);
    printf("threads: %d threads x %d keys x %d rounds: %llu lookups, %llu hits, %llu waits for a build in progress\n", TH, TKEYS, TROUNDS,
           (unsigned long long)st.lookups, (unsigned long long)st.hits, (unsigned long long)st.waits);
}

// [5.5f.6 / review 27] a build that failed for a temporary reason (out of memory) is built again after a pause (not at every lookup,
// one builder); a build that failed for good (the driver refused the stages) stays failed
static VkPipeline g_rp_seen[TH];
static vkn_pso_key g_rk;
static void *retry_worker(void *arg) { const vkn_pso_src s = src_vf(); g_rp_seen[(intptr_t)arg] = vkn_pso_get(&g_rk, &s, NULL, NULL); return NULL; }
static void test_retry(void) {
    vkn_pso_reset();
    vkn_pso_key k = key_of(vkn_pso_key_word(0x4000, 1, 3), 1); k.prog = 0x5f6;
    const vkn_pso_src s = src_vf();
    const int f0 = mk_pipe_fail_calls; int built = 0;
    mk_fail_pipe = 1;
    CHECK(vkn_pso_get(&k, &s, &built, NULL) == VK_NULL_HANDLE && built == 1);   // out of host memory once
    CHECK(vkn_pso_get(&k, &s, &built, NULL) == VK_NULL_HANDLE && built == 0);   // within the pause: not built again
    CHECK_EQ(mk_pipe_fail_calls, f0 + 1);
    usleep(150000);
    const VkPipeline p = vkn_pso_get(&k, &s, &built, NULL);
    CHECK(p != VK_NULL_HANDLE && built == 1);                                     // the same key, the same process: built
    CHECK(vkn_pso_get(&k, &s, &built, NULL) == p && built == 0);
    vkn_pso_stats st; vkn_pso_stats_get(&st);
    CHECK_EQ(st.pipelines, 1); CHECK_EQ(st.failed, 0); CHECK_EQ(st.retries, 1);
    // for good: the stages refused - still failed after the pause, no second create
    vkn_pso_key kb = k; kb.prog = 0xbad5; vkn_pso_src sb = s; sb.mod[0] = MK_BAD_MODULE;
    CHECK(vkn_pso_get(&kb, &sb, &built, NULL) == VK_NULL_HANDLE && built == 1);
    usleep(150000);
    CHECK(vkn_pso_get(&kb, &sb, &built, NULL) == VK_NULL_HANDLE && built == 0);
    CHECK_EQ(mk_pipe_fail_calls, f0 + 2);
    // 8 threads ask for a key whose retry is due: one build, every thread gets the same pipeline (or waits for it)
    g_rk = k; g_rk.prog = 0x5f7; mk_fail_pipe = 1;
    CHECK(vkn_pso_get(&g_rk, &s, &built, NULL) == VK_NULL_HANDLE && built == 1);
    usleep(150000);
    const uint64_t c0 = mk_created[MK_PIPE];
    pthread_t th[TH];
    for (int t = 0; t < TH; t++) pthread_create(&th[t], NULL, retry_worker, (void *)(intptr_t)t);
    for (int t = 0; t < TH; t++) pthread_join(th[t], NULL);
    CHECK_EQ(mk_created[MK_PIPE] - c0, 1);
    for (int t = 0; t < TH; t++) CHECK(g_rp_seen[t] == vkn_pso_get(&g_rk, NULL, NULL, NULL) || g_rp_seen[t] == VK_NULL_HANDLE);
    int got = 0; for (int t = 0; t < TH; t++) got += g_rp_seen[t] != VK_NULL_HANDLE; CHECK(got >= 1);
    CHECK(vkn_pso_get(&g_rk, NULL, NULL, NULL) != VK_NULL_HANDLE);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_ALONGSIDE);
    const vkn_dev *d = vkn_device(); CHECK(d != NULL);
    const VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    CHECK_EQ(vkCreatePipelineLayout(d->dev, &pli, NULL, &g_pl), VK_SUCCESS);
    const VkAttachmentDescription att = {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                         VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    const VkRenderPassCreateInfo rpi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sub};
    CHECK_EQ(vkCreateRenderPass(d->dev, &rpi, NULL, &g_rp), VK_SUCCESS);
    test_expect();
    test_offset();
    test_key();
    test_vtx();
    test_ci();
    test_table();
    test_warm();   // [3.3 26.11]
    test_threads();
    test_retry();   // [5.5f.6]
    CHECK_EQ(mk_errors, 0);
    if (g_fails) { printf("vkn_pso_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_pso_test: %d checks passed\n", g_checks);
    return 0;
}
