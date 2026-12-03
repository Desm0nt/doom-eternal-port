// [ETERNAL route B 5.3b 30.11] Host test of DM_VK_NATIVE_GBUF (dm/host/hle_etr_vkn_gbuf.c and its hooks in hle_etr_vkn_draw.c): the OPAQUE
// G-buffer census against the tile budget. Cases (each a child process):
//   c_budget  the budget by family / device name: Mali-G71 128, Midgard 128, every other Mali-G 256 (G31 / G51 / G52 / G57 / G710 / G720),
//             a Mali we cannot read (the DM_GFX_SIM_GPU model on an Adreno name) 256 assumed, PowerVR 128 assumed, Adreno / other none;
//   c_bits    the colour bits of a pass: the G-buffer (R11G11B10F + RG16F + RG16F + RGBA8 + R11G11B10F + D24S8) = 160, an unbound slot
//             counts nothing, depth never, NULL 0; the packed shape of route R1 (four targets, no vectors) = 128;
//   c_note    the count on 4 threads: OPAQUE (7) and the chunk recorders of the shading split (17..20) counted, the pre-pass chunks
//             (13..16) and other contexts not; vector writers by location 1; no fragment stage; indirect / direct indices; the widest
//             pass kept with its formats; the census line (Mali-G57: fits; Mali-G71: OVER), one line per new draws only;
//   c_off     DM_VK_NATIVE_GBUF=0: nothing counted, no line;
//   c_stack   the draw test's whole stack (etr_vkn_draw_test.c, included): program A gets a five-output fragment bundle by a second
//             SetShaders (the G-buffer shape); one frame: its 71 OPAQUE draws are counted as vector writers, the pre-pass one is not;
//             the validator stays clean.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_gbuf_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include <stdatomic.h>
#include "../hle_etr_vkn_gbuf.h"
#include "../hle_etr_vkn_ctx.h"
#include "../hle_etr_vkn_fsout.h"
#include "../../gfx/vkn/vkn_policy.h"

static void c_budget(void) {
    int ex = -1;
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_MALI, "Mali-G71", &ex), 128); CHECK_EQ(ex, 1);
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_MALI, "Mali-T880", &ex), 128); CHECK_EQ(ex, 1);
    const char *const g256[] = {"Mali-G31", "Mali-G51", "Mali-G52", "Mali-G52 MC2", "Mali-G57 MC2", "Mali-G72", "Mali-G76", "Mali-G610 MC6", "Mali-G710 MC10",
                                "Mali-G715-Immortalis MC11", "Mali-G720-Immortalis MC12"};
    for (unsigned i = 0; i < sizeof g256 / sizeof *g256; i++) { CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_MALI, g256[i], &ex), 256); CHECK_EQ(ex, 1); }
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_MALI, "Adreno (TM) 750", &ex), 256); CHECK_EQ(ex, 0);   // DM_GFX_SIM_GPU=mali on the phone
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_MALI, NULL, &ex), 256); CHECK_EQ(ex, 0);
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_POWERVR, "PowerVR Rogue GE8320", &ex), 128); CHECK_EQ(ex, 0);
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_ADRENO, "Adreno (TM) 750", &ex), 0);
    CHECK_EQ(etr_vkn_gbuf_budget(VKN_FAM_OTHER, "llvmpipe", NULL), 0);
    fprintf(stderr, "GBUF budget ok\n");
}

static vkn_rp_info gbuf_pass(void) {
    vkn_rp_info p; memset(&p, 0, sizeof p);
    p.ncolor = 5; p.w = 1280; p.h = 720; p.samples = VK_SAMPLE_COUNT_1_BIT; p.depth = VK_FORMAT_D24_UNORM_S8_UINT;
    p.color[0] = VK_FORMAT_B10G11R11_UFLOAT_PACK32; p.color[1] = VK_FORMAT_R16G16_SFLOAT; p.color[2] = VK_FORMAT_R16G16_SFLOAT;
    p.color[3] = VK_FORMAT_R8G8B8A8_UNORM; p.color[4] = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    return p;
}
static void c_bits(void) {
    vkn_rp_info p = gbuf_pass();
    CHECK_EQ(etr_vkn_gbuf_pass_bits(&p), 160);
    p.depth = VK_FORMAT_UNDEFINED; CHECK_EQ(etr_vkn_gbuf_pass_bits(&p), 160);   // depth never counts
    p.color[1] = VK_FORMAT_UNDEFINED; CHECK_EQ(etr_vkn_gbuf_pass_bits(&p), 128); // route R1: the vector target out of the pass
    p.ncolor = 2; CHECK_EQ(etr_vkn_gbuf_pass_bits(&p), 32);
    CHECK_EQ(etr_vkn_gbuf_pass_bits(NULL), 0);
    fprintf(stderr, "GBUF bits ok\n");
}

static _Atomic int g_go;
static void *t_note(void *arg) {
    const int t = (int)(intptr_t)arg;
    const vkn_rp_info g = gbuf_pass();
    vkn_rp_info small = g; small.ncolor = 1;
    while (!atomic_load(&g_go)) {}
    for (int k = 0; k < 2500; k++) {
        etr_vkn_gbuf_note(7, k & 1 ? &g : &small, 0x1f, 1, 0);               // OPAQUE, a vector writer, indirect
        etr_vkn_gbuf_note(ETR_CTX_CHUNK0 + ETR_PR_KMAX + t, &g, 0x1d, 0, 300);                       // a chunk of the shading split: no vectors, 300 indices
        etr_vkn_gbuf_note(ETR_CTX_CHUNK0 + t, &g, 0x1f, 0, 100);                           // a chunk of the pre-pass: not OPAQUE
        etr_vkn_gbuf_note(9, &g, 0x3, 0, 3);                                   // the light's context: not counted
        etr_vkn_gbuf_note(7, &g, 0, 0, 30);                                    // OPAQUE without a fragment stage
        etr_vkn_gbuf_note(7, &g, 0x3, 0, 60);                                  // OPAQUE, another mask with location 1 (direct)
        etr_vkn_gbuf_note(7, NULL, 0x1f, 0, 60);                               // no pass: nothing
    }
    return NULL;
}
static void c_note(void) {
    etr_vkn_gbuf_test_set(1, VKN_FAM_MALI, "Mali-G57 MC2");
    etr_vkn_gbuf_census();   // nothing counted: no line
    pthread_t th[4];
    for (int t = 0; t < 4; t++) pthread_create(&th[t], NULL, t_note, (void *)(intptr_t)t);
    atomic_store(&g_go, 1);
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    CHECK_EQ(etr_vkn_gbuf_stat("draws"), 4 * 2500 * 4);
    CHECK_EQ(etr_vkn_gbuf_stat("vel"), 4 * 2500 * 2);
    CHECK_EQ(etr_vkn_gbuf_stat("nofs"), 4 * 2500);
    CHECK_EQ(etr_vkn_gbuf_stat("ind"), 4 * 2500);
    CHECK_EQ(etr_vkn_gbuf_stat("idx"), 4 * 2500 * (300 + 30 + 60));
    CHECK_EQ(etr_vkn_gbuf_stat("vel_idx"), 4 * 2500 * 60);
    CHECK_EQ(etr_vkn_gbuf_stat("m1f"), 4 * 2500); CHECK_EQ(etr_vkn_gbuf_stat("m1d"), 4 * 2500); CHECK_EQ(etr_vkn_gbuf_stat("mother"), 4 * 2500);
    CHECK_EQ(etr_vkn_gbuf_stat("bits"), 160);
    etr_vkn_gbuf_census();
    etr_vkn_gbuf_census();   // nothing new: no second line
    etr_vkn_gbuf_test_set(1, VKN_FAM_MALI, "Mali-G71");
    const vkn_rp_info g = gbuf_pass();
    etr_vkn_gbuf_note(7, &g, 0x1f, 1, 0);
    etr_vkn_gbuf_census();
    etr_vkn_gbuf_test_set(1, VKN_FAM_ADRENO, "Adreno (TM) 750");
    etr_vkn_gbuf_note(7, &g, 0x1d, 1, 0);
    etr_vkn_gbuf_census();
    fprintf(stderr, "GBUF note ok\n");
}

static void c_off(void) {
    setenv("DM_VK_NATIVE_GBUF", "0", 1);
    etr_vkn_gbuf_install();
    CHECK(!etr_vkn_gbuf_on());
    const vkn_rp_info g = gbuf_pass();
    etr_vkn_gbuf_note(7, &g, 0x1f, 1, 0); CHECK_EQ(etr_vkn_gbuf_stat("draws"), 0);
    etr_vkn_gbuf_census();
    fprintf(stderr, "GBUF off ok\n");
}

// ---- the draw stack (as etr_vkn_fsout_test.c: program A with five colour outputs) ----
static uint32_t g_w[512]; static uint32_t g_n;
static void op(uint32_t code, int n, const uint32_t *a) { g_w[g_n++] = (uint32_t)(n + 1) << 16 | code; for (int i = 0; i < n; i++) g_w[g_n++] = a[i]; }
#define OP(code, ...) do { const uint32_t a_[] = {__VA_ARGS__}; op(code, (int)(sizeof a_ / sizeof a_[0]), a_); } while (0)
static void fs_spv5(void) {
    g_n = 0; g_w[g_n++] = 0x07230203u; g_w[g_n++] = 0x10000; g_w[g_n++] = 0; g_w[g_n++] = 200; g_w[g_n++] = 0;
    for (uint32_t l = 0; l < 5; l++) OP(71, 70 + l, 30, l);
    OP(22, 60, 32); OP(23, 61, 60, 4); OP(32, 62, 3, 61);
    for (uint32_t l = 0; l < 5; l++) OP(59, 62, 70 + l, 3);
}
static uint8_t g_ctrl_x[0x880];
static void c_stack(void) {
    setup(NULL);
    CHECK(etr_vkn_gbuf_on());
    etr_vkn_gbuf_test_set(1, VKN_FAM_MALI, "Mali-G52");
    memset(g_ctrl_x, 0x7b, sizeof g_ctrl_x);
    const xb fs[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0}, {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u},
                     {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}, {22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0}};
    fs_spv5();
    const uint32_t dec[][4] = {{4u << 16 | 71, 50, 33, 4}, {4u << 16 | 71, 50, 34, 0}, {4u << 16 | 71, 51, 33, 10}, {4u << 16 | 71, 51, 34, 0},
                               {4u << 16 | 71, 52, 33, 16}, {4u << 16 | 71, 52, 34, 0}, {4u << 16 | 71, 53, 33, 22}, {4u << 16 | 71, 53, 34, 0}};
    memmove(g_w + 5 + 32, g_w + 5, (g_n - 5) * 4); memcpy(g_w + 5, dec, sizeof dec); g_n += 32;
    write_bundle(g_ctrl_x, 4, fs, 4, 0, NULL, 0, g_w, g_n);
    const uint8_t *a[2] = {g_ctrl[0], g_ctrl_x};
    set_shaders(g_prog[0], 2, a);
    etr_vkn_draw_drain();
    g_since = mk_seq; frame_v(0);
    const uint64_t d = etr_vkn_gbuf_stat("draws"), v = etr_vkn_gbuf_stat("vel"), b = etr_vkn_gbuf_stat("bits");
    fprintf(stderr, "GBUF stack: OPAQUE draws %llu, vector writers %llu, bits %llu\n", (unsigned long long)d, (unsigned long long)v, (unsigned long long)b);
    CHECK_EQ(v, 71); CHECK(d >= 71); CHECK(b > 0);
    etr_vkn_gbuf_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}

int main(void) {
    setenv("DM_VK_NATIVE_GBUF", "1", 0);   // [Р20 3.12] the census is off by default now: the test turns it on (c_off sets 0)
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    CHECK(run(c_budget, "c_budget", out, sizeof out) == 0); HAS("GBUF budget ok");
    CHECK(run(c_bits, "c_bits", out, sizeof out) == 0); HAS("GBUF bits ok");
    CHECK(run(c_note, "c_note", out, sizeof out) == 0); HAS("GBUF note ok");
    HAS("OPAQUE widest pass R11G11B10F+RG16F+RG16F+RGBA8+R11G11B10F = 160 colour bit/px (+D24S8) 1280x720");
    HAS("tile budget of mali (Mali-G57 MC2): 256 bit/px -> fits at full tile size; draws 40000");
    HAS("writing the motion vector target (location 1: moving objects) 20000 (50.0 %), no fragment stage 10000; outputs 0x1f 10000, 0x1d 10000, other 10000; indirect 10000, direct indices 3900000 (of the vector writers 600000)");
    HAS("tile budget of mali (Mali-G71): 128 bit/px -> OVER: the tile shrinks");
    HAS("tile budget of adreno (Adreno (TM) 750): none fixed");
    { int n = 0; for (const char *a = strstr(out, "[vkn] gbuf [5.3b] (+"); a; a = strstr(a + 1, "[vkn] gbuf [5.3b] (+")) n++;
      fprintf(stdout, "GBUF census lines in c_note: %d\n", n); CHECK_EQ(n, 3); }   // G57, G71, Adreno: no line before any draw, none for no new draws
    { const char *c = strstr(out, "[vkn] gbuf [5.3b] (+"); if (c) printf("GBUF line: %.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_off, "c_off", out, sizeof out) == 0); HAS("GBUF off ok"); HAS("DM_VK_NATIVE_GBUF=0 (off)"); CHECK(!strstr(out, "[vkn] gbuf [5.3b] (+"));
    CHECK(run(c_stack, "c_stack", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("GBUF stack: OPAQUE draws"); HAS("vector writers 71");
    { const char *c = strstr(out, "GBUF stack"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    { const char *c = strstr(out, "[vkn] gbuf [5.3b] (+"); if (c) printf("GBUF stack line: %.*s\n", (int)strcspn(c, "\n"), c); }
    if (g_fails) { printf("etr_vkn_gbuf_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_gbuf_test: %d checks passed\n", g_checks);
    return 0;
}
