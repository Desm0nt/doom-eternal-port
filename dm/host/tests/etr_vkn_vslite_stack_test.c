// [ETERNAL route B 5.4б 30.11] Host test of DM_VK_NATIVE_VSLITE in the draw stack (hle_etr_vkn_draw.c gbuild / the draws / the census;
// the rewrite itself: etr_vkn_vslite_test.cpp). The draw test's whole stack (etr_vkn_draw_test.c, included); program B (vertex only, the
// pre-pass program of frame_v) gets a real vertex module (tests/vslite/vs_basic.spvasm: gl_PerVertex + two Location outputs) by a second
// SetShaders. Cases (each a child process):
//   c_on    =1: B is built light (one program, no fragment stage), its two pre-pass draws go with the light module (plain or through the
//           "в" writer variant), program A (the draw test's decoration-only modules: no entry point) stays whole; the census line; the
//           validator stays clean;
//   c_two   =2: the same, the position slices compared equal at the build;
//   c_off   =0: nothing built light, nothing counted, no line.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_vslite_stack_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_vslite.h"
#include "vslite/vs_basic_spv.inc"

static uint8_t g_ctrl_v[0x880];
static void stack_run(const char *mode) {
    setenv("DM_VK_NATIVE_VSLITE", mode, 1);
    setup(NULL);
    memset(g_ctrl_v, 0x5c, sizeof g_ctrl_v);
    const xb vb[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 1, ~0u, 0}};
    const uint32_t in0 = 0;
    write_bundle(g_ctrl_v, 0, vb, 2, 0, &in0, 1, k_vs_basic, (uint32_t)(sizeof k_vs_basic / 4));
    const uint8_t *b[1] = {g_ctrl_v};
    set_shaders(g_prog[1], 1, b);
    etr_vkn_draw_drain();
    g_since = mk_seq; frame_v(0);
    const unsigned long long progs = etr_vkn_vslite_stat("progs"), fsp = etr_vkn_vslite_stat("progs_fs"), lite = etr_vkn_vslite_stat("pre_lite"),
                             wr = etr_vkn_vslite_stat("pre_writer"), full = etr_vkn_vslite_stat("pre_full"), same = etr_vkn_vslite_stat("same"),
                             diff = etr_vkn_vslite_stat("diff"), bad = etr_vkn_vslite_stat("bad"), ob = etr_vkn_vslite_stat("outs_b"), oa = etr_vkn_vslite_stat("outs_a");
    fprintf(stderr, "VSLITE mode %s: programs %llu (with a fragment stage %llu), malformed %llu; pre-pass draws light %llu, through the writer %llu, full %llu; "
            "outputs %llu -> %llu; [=2] same %llu differ %llu\n", mode, progs, fsp, bad, lite, wr, full, ob, oa, same, diff);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_on(void) {
    stack_run("1");
    CHECK_EQ(etr_vkn_vslite_mode(), 1);
    CHECK_EQ(etr_vkn_vslite_stat("progs"), 1); CHECK_EQ(etr_vkn_vslite_stat("outs_b"), 2); CHECK_EQ(etr_vkn_vslite_stat("outs_a"), 0);
    CHECK_EQ(etr_vkn_vslite_stat("pre_lite") + etr_vkn_vslite_stat("pre_writer"), 2);   // B's two brackets
    CHECK(etr_vkn_vslite_stat("pre_full") >= 1);                                          // A's pre-pass draw (its modules stay whole)
    CHECK(etr_vkn_vslite_stat("opq_full") >= 70); CHECK_EQ(etr_vkn_vslite_stat("opq_lite"), 0);
    fprintf(stderr, "VSLITE on ok\n");
}
static void c_two(void) {
    stack_run("2");
    CHECK_EQ(etr_vkn_vslite_mode(), 2);
    CHECK_EQ(etr_vkn_vslite_stat("progs"), 1); CHECK_EQ(etr_vkn_vslite_stat("same"), 1); CHECK_EQ(etr_vkn_vslite_stat("diff"), 0);
    CHECK_EQ(etr_vkn_vslite_stat("pre_lite") + etr_vkn_vslite_stat("pre_writer"), 2);
    fprintf(stderr, "VSLITE two ok\n");
}
static void c_off(void) {
    stack_run("0");
    CHECK_EQ(etr_vkn_vslite_mode(), 0);
    CHECK_EQ(etr_vkn_vslite_stat("progs"), 0); CHECK_EQ(etr_vkn_vslite_stat("pre_lite") + etr_vkn_vslite_stat("pre_writer") + etr_vkn_vslite_stat("pre_full"), 0);
    fprintf(stderr, "VSLITE off ok\n");
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    CHECK(run(c_on, "c_on", out, sizeof out) == 0); HAS("VSLITE on ok"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("[vkn] vslite [5.4б]: DM_VK_NATIVE_VSLITE=1"); HAS("[vkn] vslite/10s [5.4б] DM_VK_NATIVE_VSLITE=1: programs lightened 1 (no fragment stage 1, with one 0)");
    { const char *c = strstr(out, "VSLITE mode"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    { const char *c = strstr(out, "[vkn] vslite/10s"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_two, "c_two", out, sizeof out) == 0); HAS("VSLITE two ok"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("[=2] position slices compared 1: equal 1, DIFFER 0");
    CHECK(run(c_off, "c_off", out, sizeof out) == 0); HAS("VSLITE off ok"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(!strstr(out, "[vkn] vslite/10s"));
    if (g_fails) { printf("etr_vkn_vslite_stack_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_vslite_stack_test: %d checks passed\n", g_checks);
    return 0;
}
