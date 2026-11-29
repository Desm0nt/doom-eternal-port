// [ETERNAL route B 5.1 29.11] Host test of DM_VK_NATIVE_CEIL (dm/host/hle_etr_vkn_ceil.c and its hooks in hle_etr_vkn_draw.c,
// hle_etr_vkn_state.c, vkn_pso.c) on the whole route-B draw stack of etr_vkn_draw_test.c (included below: its fake main image, bundles,
// frame_v - the pre-pass context 5 with 3 draws (two of the vertex-only program B, one of program A with its own fragment stage) and OPAQUE
// context 7 with 71 draws of A - the mock Vulkan with its journal + validator). Every case is a child process with its own mask:
//   mask 0        nothing changes: no 1x1 scissor, no indirect draw, no cull-both pipeline, no stub module made, no ceil line;
//   each bit      only its pass changes, the other pass is as at mask 0, the validator stays clean:
//                 cull both -> every pipeline bound in the pass has VK_CULL_MODE_FRONT_AND_BACK; scissor -> every scissor recorded there is
//                 1x1; zero -> every draw there is an indirect draw of a record with instanceCount 0 (and the direct draw's count);
//                 OPAQUE fragment -> every pipeline of the pass has the constant stub as its fragment module; light -> the program whose
//                 fragment key is the light key gets the stub in any pass (the test names program A's key as the light);
//   0x77          the six geometry bits together.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_ceil_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_ceil.h"
#include "../../gfx/vkn/vkn_pso.h"

typedef struct { int draws, ind, zero, zero_count_ok, sc1, sc_other, binds, cull_both, stub, fs_binds; } pass_scan;
// what cb recorded since g_since (the events copied under the journal's lock, the objects looked up after it)
static void scan(VkCommandBuffer cb, VkShaderModule stub, uint32_t direct_count, pass_scan *o) {
    memset(o, 0, sizeof *o);
    enum { MAXE = 4096 }; static mk_ev ev[MAXE]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq && n < MAXE; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb) ev[n++] = *e; }
    pthread_mutex_unlock(&mk_mu);
    for (int k = 0; k < n; k++) {
        const mk_ev *e = &ev[k];
        if (e->op == MK_E_DRAW_IDX) {
            o->draws++;
            if (e->u[5] == 20) {   // (the test's vkCmdDrawIndexedIndirect: buffer a[3], offset off[0], stride u[5])
                o->ind++;
                mk_obj *b = mk_obj_of(e->a[3]); const uint32_t *w = b && b->cpu ? (const uint32_t *)(const void *)((const uint8_t *)b->cpu + e->off[0]) : NULL;
                if (w && w[1] == 0) { o->zero++; if (w[0] == direct_count || w[0] == 0) o->zero_count_ok++; }
            }
        } else if (e->op == MK_E_SCISSOR) {
            if (e->rect.extent.width <= 1 && e->rect.extent.height <= 1) o->sc1++; else o->sc_other++;
        } else if (e->op == MK_E_BIND_PIPE && e->u[0] == (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS) {
            mk_obj *p = mk_obj_of(e->a[0]); if (!p) continue;
            o->binds++;
            if (p->gp.rs.cullMode == VK_CULL_MODE_FRONT_AND_BACK) o->cull_both++;
            if (p->gp.nst == 2) { o->fs_binds++; if (stub && p->gp.module[1] == stub) o->stub++; }
        }
    }
}
static uint64_t key_a(void) { char hex[17]; xbg_shader_control_key(g_ctrl[1], hex); return strtoull(hex, NULL, 16); }   // program A's fragment key
static void one(uint32_t mask, int light) {
    if (mask) { char m[16]; snprintf(m, sizeof m, "%#x", mask); setenv("DM_VK_NATIVE_CEIL", m, 1); } else unsetenv("DM_VK_NATIVE_CEIL");
    setup(NULL);
    CHECK_EQ(etr_vkn_ceil_mask(), mask);
    if (light) etr_vkn_ceil_test_set(mask, key_a());   // (the install read the default light key; the bundles' key is known only now)
    g_since = mk_seq; frame_v(0);
    const VkShaderModule stub = (mask & (ETR_CEIL_OPQ_FS | ETR_CEIL_LIGHT_FS)) ? etr_vkn_ceil_fs(1) : VK_NULL_HANDLE;   // (one colour target in OPAQUE)
    const VkShaderModule stub0 = (mask & (ETR_CEIL_OPQ_FS | ETR_CEIL_LIGHT_FS)) ? etr_vkn_ceil_fs(0) : VK_NULL_HANDLE;  // (depth only in the pre-pass)
    pass_scan p5, p7; scan(g_cb5, stub0, 6, &p5); scan(g_cb7, stub, 6, &p7);
    fprintf(stderr, "CEIL %#x pre: draws %d ind %d zero %d sc1 %d sc %d binds %d cull %d stub %d/%d; opaque: draws %d ind %d zero %d sc1 %d sc %d binds %d cull %d stub %d/%d; sorted %llu\n",
            mask, p5.draws, p5.ind, p5.zero, p5.sc1, p5.sc_other, p5.binds, p5.cull_both, p5.stub, p5.fs_binds, p7.draws, p7.ind, p7.zero, p7.sc1, p7.sc_other, p7.binds,
            p7.cull_both, p7.stub, p7.fs_binds, (unsigned long long)etr_vkn_sort_stat("taken"));
    CHECK_EQ(p5.draws, 3); CHECK_EQ(p7.draws, 71);   // (every draw recorded, whatever the mask)
    // the pre-pass
    if (mask & ETR_CEIL_PRE_CULL) { CHECK(p5.binds > 0); CHECK_EQ(p5.cull_both, p5.binds); } else CHECK_EQ(p5.cull_both, 0);
    if (mask & ETR_CEIL_PRE_SC1) { CHECK(p5.sc1 > 0); CHECK_EQ(p5.sc_other, 0); } else CHECK_EQ(p5.sc1, 0);
    if (mask & ETR_CEIL_PRE_ZERO) { CHECK_EQ(p5.ind, 3); CHECK_EQ(p5.zero, 3); } else CHECK_EQ(p5.zero, 0);
    // OPAQUE
    if (mask & ETR_CEIL_OPQ_CULL) { CHECK(p7.binds > 0); CHECK_EQ(p7.cull_both, p7.binds); } else CHECK_EQ(p7.cull_both, 0);
    if (mask & ETR_CEIL_OPQ_SC1) { CHECK(p7.sc1 > 0); CHECK_EQ(p7.sc_other, 0); } else CHECK_EQ(p7.sc1, 0);
    if (mask & ETR_CEIL_OPQ_ZERO) { CHECK_EQ(p7.ind, 71); CHECK_EQ(p7.zero, 71); CHECK_EQ(p7.zero_count_ok, 71); } else CHECK_EQ(p7.zero, 0);
    if (mask & (ETR_CEIL_OPQ_FS | ETR_CEIL_LIGHT_FS)) { CHECK(stub != VK_NULL_HANDLE); CHECK(p7.fs_binds > 0); CHECK_EQ(p7.stub, p7.fs_binds); }
    else { CHECK_EQ(p7.stub, 0); CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_FS), 0); }
    // the light key: program A in the pre-pass gets the stub too (its own fragment stage); the OPAQUE bit alone leaves the pre-pass alone
    if (light) { CHECK(p5.fs_binds > 0); CHECK_EQ(p5.stub, p5.fs_binds); }   // (depth only there: the stub with no colour output)
    else CHECK_EQ(p5.stub, 0);
    if (!mask) { CHECK_EQ(p5.ind + p7.ind, 0); CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_ZERO), 0); CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_CULL), 0); CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_SC1), 0); }
    if (mask & (ETR_CEIL_PRE_ZERO | ETR_CEIL_OPQ_ZERO)) CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_ZERO), (mask & ETR_CEIL_PRE_ZERO ? 3 : 0) + (mask & ETR_CEIL_OPQ_ZERO ? 71 : 0));
    CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_ZERO_NOROOM), 0); CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_FS_NONE), 0);
    g_since = mk_seq; frame_v(1);   // a second frame (the other ring slot): the pipelines found again, the same rules
    { pass_scan q5, q7; scan(g_cb5, stub0, 6, &q5); scan(g_cb7, stub, 6, &q7); CHECK_EQ(q5.draws, 3); CHECK_EQ(q7.draws, 71);
      if (mask & ETR_CEIL_OPQ_ZERO) { CHECK_EQ(q7.zero, 71); }
      if (mask & ETR_CEIL_PRE_SC1) { CHECK_EQ(q5.sc_other, 0); }
      if (mask & ETR_CEIL_OPQ_CULL) { CHECK_EQ(q7.cull_both, q7.binds); } }
    etr_vkn_ceil_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_0(void) { one(0, 0); }
static void c_pre_cull(void) { one(ETR_CEIL_PRE_CULL, 0); }
static void c_pre_sc1(void) { one(ETR_CEIL_PRE_SC1, 0); }
static void c_pre_zero(void) { one(ETR_CEIL_PRE_ZERO, 0); }
static void c_opq_cull(void) { one(ETR_CEIL_OPQ_CULL, 0); }
static void c_opq_sc1(void) { one(ETR_CEIL_OPQ_SC1, 0); }
static void c_opq_zero(void) { one(ETR_CEIL_OPQ_ZERO, 0); }
static void c_opq_fs(void) { one(ETR_CEIL_OPQ_FS, 0); }
static void c_light(void) { one(ETR_CEIL_LIGHT_FS, 1); }
static void c_all(void) { one(0x77, 0); }
// the sort's replay (hle_etr_vkn_draw.c etr_vkn_draw_emit): 16 depth-tested pre-pass draws held and replayed sorted (frame_sort of the draw
// test) with the three pre-pass bits - every replayed draw indirect with instanceCount 0, every scissor 1x1, every pipeline cull both
static void c_sort(void) {
    setenv("DM_VK_NATIVE_CEIL", "0x7", 1);
    mk_depth_on = 1;
    setup(NULL);
    mktex(&g_d16, NVN_FORMAT_DEPTH16, 64, 32, 500);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)(k * 7 % 13);
    etr_vkn_sort_test_reset(1, 1, 1);
    g_since = mk_seq; const int nd = frame_sort(0, 0);
    pass_scan p5; scan(g_cb5, VK_NULL_HANDLE, 3, &p5);
    fprintf(stderr, "CEIL sort: draws %d (of %d) ind %d zero %d count ok %d sc1 %d sc %d binds %d cull %d; sorted %llu\n", p5.draws, nd, p5.ind, p5.zero, p5.zero_count_ok,
            p5.sc1, p5.sc_other, p5.binds, p5.cull_both, (unsigned long long)etr_vkn_sort_stat("taken"));
    CHECK_EQ(etr_vkn_sort_stat("taken"), 16);
    CHECK_EQ(p5.draws, nd); CHECK_EQ(p5.zero, nd); CHECK_EQ(p5.zero_count_ok, nd);
    CHECK(p5.sc1 > 0); CHECK_EQ(p5.sc_other, 0); CHECK(p5.binds > 0); CHECK_EQ(p5.cull_both, p5.binds);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// the stub modules: 0..8 colour outputs, valid SPIR-V headers, one Fragment entry point each, made once
static void c_words(void) {
    for (uint32_t n = 0; n <= 8; n++) {
        size_t w = 0; const uint32_t *s = etr_vkn_ceil_fs_words(n, &w);
        CHECK(s != NULL && w > 5); if (!s) continue;
        CHECK_EQ(s[0], 0x07230203u);
        int outs = 0; for (size_t i = 5; i < w;) { const uint32_t op = s[i] & 0xffff, len = s[i] >> 16; if (!len) break; if (op == 59 && i + 3 < w && s[i + 3] == 3) outs++; i += len; }   // OpVariable ... Output
        CHECK_EQ(outs, (int)n);
    }
    size_t a = 0, b = 0; CHECK(etr_vkn_ceil_fs_words(9, &a) == etr_vkn_ceil_fs_words(8, &b) && a == b);   // (clamped)
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    CHECK(run(c_words, "c_words", out, sizeof out) == 0);
    CHECK(run(c_0, "c_0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); CHECK(!strstr(out, "[vkn] ceil"));
    struct { void (*fn)(void); const char *name, *line; } k[] = {
        {c_pre_cull, "c_pre_cull", "DM_VK_NATIVE_CEIL=0x1 - DIAGNOSTICS"}, {c_pre_sc1, "c_pre_sc1", "DM_VK_NATIVE_CEIL=0x2 - DIAGNOSTICS"},
        {c_pre_zero, "c_pre_zero", "DM_VK_NATIVE_CEIL=0x4 - DIAGNOSTICS"}, {c_opq_cull, "c_opq_cull", "OPAQUE cull both"},
        {c_opq_sc1, "c_opq_sc1", "OPAQUE scissor 1x1"}, {c_opq_zero, "c_opq_zero", "draws with instanceCount 0 142 (no ring room 0)"},
        {c_opq_fs, "c_opq_fs", "fragment = constant"}, {c_light, "c_light", "draws with the constant fragment"}, {c_all, "c_all", "DM_VK_NATIVE_CEIL=0x77"},
        {c_sort, "c_sort", "CEIL sort: draws 16"}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) {
        CHECK(run(k[i].fn, k[i].name, out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        HAS(k[i].line);
        const char *c = strstr(out, "CEIL "); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c);
    }
    if (g_fails) { printf("etr_vkn_ceil_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_ceil_test: %d checks passed\n", g_checks);
    return 0;
}
