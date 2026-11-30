// [ETERNAL route B 5.3в 30.11] Host test of DM_VK_NATIVE_LIGHT1 on the whole draw stack (etr_vkn_draw_test.c, included): the context
// LIGHTATLAS_FOG_DEFERRED as the phone records it (s49 / s53 logs; rtdump f37e-r28-map.log; the barrier histogram has no barrier the
// light / fog pair could have: none between them): a barrier, the targets (colour + depth / stencil), the full-screen light (3 indices,
// state word 000c000000008040: no depth / stencil test), the fog application (3 indices, word 000000500000c040: stencil EQUAL, depth
// ALWAYS, samples the depth of its own set in place), a barrier. On the phone the light counts as "a draw that does not read the depth"
// for FBDEPTH (ghost5), so the fog's in-place read of the depth ENDED the light's pass (the flush hook emitted the light alone), then the
// fog draw - forwarded by pre() - was held as a "light" in its own pass and the barrier after it refused it ("work recorded outside the
// pass since the last barrier", the fog's key): s49-1 "taken 2.00" for "light draws 1.00". Here the light samples another texture
// (id 3, not the depth: a non-reader by FBDEPTH's rule) - that very stream. Before the fix (the same file, 5.3в's first run):
// =1 "passes 2, taken 4 join 0, at its pass end 4, not merged: work recorded outside the pass since the last barrier 2 (key <fog>)".
// Cases (each a child process; [5.17] the mock's validator checks Vulkan's feedback rule - an in-place depth read in GENERAL is legal when
// nothing of the subpass writes the depth / stencil; the fog's stencil test only tests (KEEP ops) - so nothing may be flagged at all):
//   flow0o    DM_VK_NATIVE_LIGHT1=0, DM_VK_NATIVE_RODEPTH=0: two passes (FBDEPTH: the fog's read ends the light's pass), nothing taken;
//   flow0     DM_VK_NATIVE_LIGHT1=0 (RODEPTH=1, 5.17): ONE pass - the light said it writes neither depth nor stencil, so the fog reads the
//             depth in place in the light's pass without LIGHT1 (nothing taken);
//   flow1     =1: ONE pass with both draws (the light proven by its word to write neither depth nor stencil: "not seen as a reader" 1 a
//             frame), joined 1 a frame, no refusal;
//   flow1r    =1 with a light that samples the depth (a reader: FBDEPTH would not end the pass anyway): one pass, "not seen" 0;
//   flow1wr   =1 with a light that writes the depth (depth test + write): the fog's read must see it - the pass ends (FBBREAK, the depth
//             it wrote), two passes, the fog NOT held as a light, the reason named ("the light's pass ended before the fog draw (by a read
//             of the depth it wrote 2)");
//   flow3     =3: one pass, the light's variant with the complement of the fog's stencil test.
//   flow1oc   [5.3а] =1 with DM_VK_NATIVE_ONCHIP=1 on a device with STORE_OP_NONE, 5 frames: from the 3rd (two instances known) the light's pass
//             begins with its depth / stencil STORE_OP_NONE (the light and the fog say they write neither: the draw path's words), its two
//             colour targets stored; no split; the mock's validator (a NONE attachment written in its pass is an error) stays clean.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_light1_flow_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_light1.h"
#include "../../gfx/vkn/vkn_rpass.h"
int dm_vk_store_none = 2;   // [5.3а] the front end's flag: VK_EXT_load_store_op_none enabled (hle_etr_vkn_pass.c reads it at the install)

static uint8_t g_ctrl_l[0x880], g_ctrl_f[0x880];
static uint8_t g_prog_l[0x2c10] __attribute__((aligned(16))), g_prog_f[0x2c10] __attribute__((aligned(16)));
static uint64_t key_of(const uint8_t *ctrl) { char k[17]; xbg_shader_control_key(ctrl, k); return strtoull(k, NULL, 16); }
// the light's / the fog's state words as the phone has them (rtdump); W_LIGHT_DW: depth test on, depth write on (bit 6 clear, bit 51 clear)
static const uint64_t W_LIGHT = 0x000c000000008040ull, W_FOG = 0x000000500000c040ull, W_LIGHT_DW = 0x0000000000008000ull;
static uint64_t g_wl;
static int g_reader;   // flow1r: the light samples the depth (texture id 4); else texture id 3 (the phone's case: not a reader by FBDEPTH's rule)
static void l1_setup(const char *mode) {
    setenv("DM_VK_NATIVE_LIGHT1", mode, 1);
    for (int i = 0; i < NCTRL; i++) memset(g_ctrl[i], 0x40 + i, sizeof g_ctrl[i]);
    memset(g_ctrl_l, 0x6c, sizeof g_ctrl_l); memset(g_ctrl_f, 0x66, sizeof g_ctrl_f);
    char a[40], b[40]; snprintf(a, sizeof a, "%016llx", (unsigned long long)key_of(g_ctrl_l)); snprintf(b, sizeof b, "%016llx", (unsigned long long)key_of(g_ctrl_f));
    setenv("DM_VK_NATIVE_LIGHT1_L", a, 1); setenv("DM_VK_NATIVE_LIGHT1_F", b, 1);
    setup(NULL);
    // the light's and the fog's fragment bundles: A's layout (uniform slot 0, a texture from its words, the pools)
    const xb fs[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0}, {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u},
                     {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}, {22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0}};
    spv_with((const uint32_t[][2]){{50, 4}, {51, 10}, {52, 16}, {53, 22}}, 4);
    write_bundle(g_ctrl_l, 4, fs, 4, 0, NULL, 0, g_spv, g_nspv);
    write_bundle(g_ctrl_f, 4, fs, 4, 0, NULL, 0, g_spv, g_nspv);
    const uint8_t *pl[2] = {g_ctrl[0], g_ctrl_l}, *pf[2] = {g_ctrl[0], g_ctrl_f};
    set_shaders(g_prog_l, 2, pl); set_shaders(g_prog_f, 2, pf);
    etr_vkn_draw_drain();
    ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, 4, &g_tex[CTX_N], NULL);   // texture id 4 = the depth target
    uint32_t *w = (uint32_t *)(g_mem + 0x1600); w[0] = 4; w[1] = 0;
    CHECK_EQ(etr_vkn_light1_mode(), atoi(mode));
}
static VkCommandBuffer g_cb9;
static void barrier(void *c, int bits) { ((void (*)(NVNcommandBuffer *, int))i_bar)(c, bits); }
static void l1_frame(int slot) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c9 = cbuf(9, slot);
    g_cb9 = etr_vkn_rec_cb(etr_vkn_rec_cur(c9));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1600), 256}, {A(0x1400), 256}},
                         fsl[2] = {{A(g_reader ? 0x1600 : 0x1000), 256}, {A(0x1400), 256}};
    barrier(c9, 0x12);   // (the fog volume compute's barrier before the light)
    engine_cache(9, &g_tex[9], &g_tex[CTX_N], g_wl); setrt(c9, &g_tex[9], &g_tex[CTX_N]);
    set4(i_vp, c9, 0, 0, 64, 32); set4(i_sc, c9, 0, 0, 64, 32);
    bind_prog(c9, g_prog_l);
    bind_ubos(c9, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c9, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fsl);
    bind_ubo(c9, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16); bind_vbs(c9, 0, 1, &v0);
    draw_el(c9, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000));   // the light
    *(uint64_t *)(g_ctx[9] + 0x128) = W_FOG;
    ((void (*)(NVNcommandBuffer *, NVNface, int))i_sref)(c9, NVN_FACE_FRONT_AND_BACK, 0x80);
    bind_prog(c9, g_prog_f); bind_ubos(c9, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    draw_el(c9, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, A(0x3000));   // the fog application (samples the depth)
    barrier(c9, 0x12);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
#define ST_(n) (unsigned long long)etr_vkn_light1_stat(n)
static int g_np, g_nd;   // the last frame's journal of context 9: pass begins, draws
static void flow_run(const char *mode, int frames, int val_want) {
    l1_setup(mode);
    for (int f = 0; f < frames; f++) { g_since = mk_seq; l1_frame(f & 1); }
    g_np = count_ops(g_cb9, MK_E_BEGIN_RP); g_nd = count_ops(g_cb9, MK_E_DRAW_IDX);
    fprintf(stderr, "L1 journal: passes %d, draws %d; seen %llu taken %llu join %llu skip %llu plain %llu flush %llu notrd %llu; r5(work) %llu r12(ended) %llu e0..e4 %llu %llu %llu %llu %llu\n",
            g_np, g_nd, ST_("seen"), ST_("taken"), ST_("join"), ST_("skip"), ST_("emit_plain"), ST_("emit_flush"), ST_("notrd"), ST_("r5"), ST_("r12"), ST_("e0"), ST_("e1"), ST_("e2"), ST_("e3"), ST_("e4"));
    etr_vkn_light1_census();
    CHECK_EQ(mk_val_errors, val_want); CHECK_EQ(mk_errors, 0);   // (the in-place depth reads: the main() checks they are all of that kind)
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void flow0o(void) {
    setenv("DM_VK_NATIVE_RODEPTH", "0", 1);   // [5.17] the rules as they were
    g_wl = W_LIGHT; flow_run("0", 2, 0);
    CHECK_EQ(g_np, 2); CHECK_EQ(g_nd, 2); CHECK_EQ(etr_vkn_light1_stat("taken"), 0);
}
static void flow0(void) {
    g_wl = W_LIGHT; flow_run("0", 2, 0);
    CHECK_EQ(vkn_rp_rodepth(), 1);
    CHECK_EQ(g_np, 1); CHECK_EQ(g_nd, 2); CHECK_EQ(etr_vkn_light1_stat("taken"), 0);   // [5.17] one pass without LIGHT1
}
static void flow1(void) {
    g_wl = W_LIGHT; flow_run("1", 2, 0);
    CHECK_EQ(g_np, 1); CHECK_EQ(g_nd, 2);
    CHECK_EQ(etr_vkn_light1_stat("seen"), 2); CHECK_EQ(etr_vkn_light1_stat("taken"), 2); CHECK_EQ(etr_vkn_light1_stat("join"), 2);
    CHECK_EQ(etr_vkn_light1_stat("notrd"), 2);
    CHECK_EQ(etr_vkn_light1_stat("r5"), 0); CHECK_EQ(etr_vkn_light1_stat("r12"), 0); CHECK_EQ(etr_vkn_light1_stat("emit_flush"), 0);
}
static void flow1r(void) {
    g_reader = 1; g_wl = W_LIGHT; flow_run("1", 2, 0);
    CHECK_EQ(g_np, 1); CHECK_EQ(g_nd, 2);
    CHECK_EQ(etr_vkn_light1_stat("join"), 2); CHECK_EQ(etr_vkn_light1_stat("notrd"), 0);
}
static void flow1wr(void) {
    g_wl = W_LIGHT_DW; flow_run("1", 2, 0);
    CHECK_EQ(g_np, 2); CHECK_EQ(g_nd, 2);
    CHECK_EQ(etr_vkn_light1_stat("seen"), 2); CHECK_EQ(etr_vkn_light1_stat("taken"), 2); CHECK_EQ(etr_vkn_light1_stat("join"), 0);
    CHECK_EQ(etr_vkn_light1_stat("notrd"), 0);
    CHECK_EQ(etr_vkn_light1_stat("r12"), 2); CHECK_EQ(etr_vkn_light1_stat("e2"), 2);   // ended by the read of the depth the light wrote
    CHECK_EQ(etr_vkn_light1_stat("r5"), 0);   // (the fog never held as a light)
    CHECK_EQ(etr_vkn_light1_stat("emit_flush"), 2);
}
static void flow3(void) {
    g_wl = W_LIGHT; flow_run("3", 2, 0);
    CHECK_EQ(g_np, 1); CHECK_EQ(g_nd, 2);
    CHECK_EQ(etr_vkn_light1_stat("join"), 2); CHECK_EQ(etr_vkn_light1_stat("skip"), 2);
}
static void flow1oc(void) {   // [5.3а 30.11]
    setenv("DM_VK_NATIVE_ONCHIP", "1", 1);
    g_wl = W_LIGHT; vkn_rp_stats s0; vkn_rp_stats_get(&s0);
    flow_run("1", 5, 0);
    vkn_rp_stats s1; vkn_rp_stats_get(&s1);
    CHECK_EQ(vkn_rp_wstore_acts(), 1);
    CHECK_EQ(g_np, 1); CHECK_EQ(g_nd, 2); CHECK_EQ(etr_vkn_light1_stat("join"), 5);
    CHECK_EQ(s1.ws_none_ds - s0.ws_none_ds, 3); CHECK_EQ(s1.ws_none_col - s0.ws_none_col, 0); CHECK_EQ(s1.ws_splits - s0.ws_splits, 0); CHECK_EQ(s1.ws_late - s0.ws_late, 0);
    CHECK(s1.ws_saved_bytes - s0.ws_saved_bytes > 0); CHECK(s1.ws_cw_said - s0.ws_cw_said >= 10); CHECK_EQ(s1.ws_cw_unsaid - s0.ws_cw_unsaid, 0);
    fprintf(stderr, "ONCHIP: NONE depth %llu colour %llu, saved %llu B, splits %llu, colour said %llu\n", (unsigned long long)(s1.ws_none_ds - s0.ws_none_ds),
            (unsigned long long)(s1.ws_none_col - s0.ws_none_col), (unsigned long long)(s1.ws_saved_bytes - s0.ws_saved_bytes), (unsigned long long)(s1.ws_splits - s0.ws_splits),
            (unsigned long long)(s1.ws_cw_said - s0.ws_cw_said));
}
static char g_out[1 << 21];
static void one(void (*fn)(void), const char *name) {
    char *out = g_out;
    CHECK(run(fn, name, out, sizeof g_out) == 0);
    CHECK(strstr(out, "MK 0") != NULL);
    CHECK_EQ(count(out, "VALIDATION"), count(out, "is sampled while it is an attachment of the render pass (feedback loop)"));
    const char *c = strstr(out, "L1 journal"); if (c) printf("%-8s %.*s\n", name, (int)strcspn(c, "\n"), c);
    c = strstr(out, "[vkn] light1 [4.4] (DM"); if (c) printf("%-8s %.*s\n", name, (int)strcspn(c, "\n"), c);
    c = strstr(out, "ONCHIP: "); if (c) printf("%-8s %.*s\n", name, (int)strcspn(c, "\n"), c);
}
int main(void) {   // (no presents in these frames: the census divides by 1, its "a frame" figures are the counts of the 2 frames)
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    char *out = g_out;
    one(flow0o, "flow0o");
    one(flow0, "flow0");
    one(flow1, "flow1"); HAS("ONE PASS with the fog application 2.00 a frame"); HAS("not merged: none");
    HAS("the light not seen as a reader of its depth (FBDEPTH would have ended its pass at the fog's read; it writes neither depth nor stencil) 2.00 a frame");
    one(flow1r, "flow1r"); HAS("ONE PASS with the fog application 2.00 a frame");
    one(flow1wr, "flow1wr"); HAS("not merged: the light's pass ended before the fog draw 2 (key "); HAS("(by a read of the depth it wrote 2)");
    CHECK(!strstr(out, "work recorded outside the pass"));
    one(flow3, "flow3"); HAS("the light skipping the fog's pixels 2.00");
    one(flow1oc, "flow1oc"); HAS("ONE PASS with the fog application 5.00 a frame");
    if (g_fails) { printf("etr_vkn_light1_flow_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_light1_flow_test: %d checks passed\n", g_checks);
    return 0;
}
