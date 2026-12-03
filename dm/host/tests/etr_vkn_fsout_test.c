// [ETERNAL route B 5.3 30.11] Host test of DM_VK_NATIVE_FSOUT (dm/host/hle_etr_vkn_fsout.c and its hooks in hle_etr_vkn_draw.c): the count
// of draws whose fragment stage writes colour targets the pass lacks (the s50-12 picture: G-buffer programs in the forward pass after
// "r_deferred 0" on a loaded level). Cases (each a child process):
//   c_mask    etr_vkn_fsout_mask on hand-made SPIR-V: five outputs, an array output (two locations), a built-in output, an input with a
//             location, a variable without a location, garbage / a truncated module / a wrong magic; and on the real compiled stub
//             modules of 5.1 (etr_vkn_ceil_fs_words(n): n outputs -> the low n bits);
//   c_note    the count by context against the target count (more outputs than targets counted, equal or fewer not), the chunk
//             recorders of P3 counted as their pass (13.. -> the pre-pass, 17.. -> OPAQUE), the first programs named once each, the
//             census line (red with OPAQUE), DM_VK_NATIVE_FSOUT=0 counts nothing; 4 threads at once (TSan);
//   c_stack   the draw test's whole stack (etr_vkn_draw_test.c, included): program A gets a fragment bundle with five outputs (the G-buffer
//             shape) by a second SetShaders; one frame: its 71 OPAQUE draws (one colour target) and its pre-pass draw (depth only) are
//             counted, program B (no fragment stage) is not; the validator stays clean;
//   c_stack0  the same with the draw test's own bundles (no outputs declared): nothing counted, no line.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_fsout_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include <stdatomic.h>
#include "../hle_etr_vkn_fsout.h"
#include "../hle_etr_vkn_ceil.h"

// ---- hand-made SPIR-V ----
static uint32_t g_w[512]; static uint32_t g_n;
static void op(uint32_t code, int n, const uint32_t *a) { g_w[g_n++] = (uint32_t)(n + 1) << 16 | code; for (int i = 0; i < n; i++) g_w[g_n++] = a[i]; }
#define OP(code, ...) do { const uint32_t a_[] = {__VA_ARGS__}; op(code, (int)(sizeof a_ / sizeof a_[0]), a_); } while (0)
static void hdr(void) { g_n = 0; g_w[g_n++] = 0x07230203u; g_w[g_n++] = 0x10000; g_w[g_n++] = 0; g_w[g_n++] = 200; g_w[g_n++] = 0; }
// fragment outputs at locations [first, first + n) (ids 70..), plus the extras the flags ask for
enum { X_BUILTIN = 1, X_INPUT = 2, X_ARRAY = 4, X_NOLOC = 8 };
static void fs_spv(uint32_t first, uint32_t n, int extra) {
    hdr();
    for (uint32_t l = 0; l < n; l++) OP(71, 70 + l, 30, first + l);                  // OpDecorate %70+l Location first+l
    if (extra & X_BUILTIN) OP(71, 80, 11, 22);                                         // OpDecorate %80 BuiltIn FragDepth
    if (extra & X_INPUT) OP(71, 81, 30, 7);                                            // OpDecorate %81 Location 7 (an input)
    if (extra & X_ARRAY) OP(71, 82, 30, 6);                                            // OpDecorate %82 Location 6 (vec4[2])
    OP(22, 60, 32); OP(23, 61, 60, 4); OP(21, 66, 32, 0); OP(43, 66, 67, 2);           // float, vec4, uint, constant 2
    OP(32, 62, 3, 61); OP(32, 63, 3, 60); OP(32, 64, 1, 61); OP(28, 68, 61, 67); OP(32, 69, 3, 68);   // pointers Output vec4 / float, Input vec4, vec4[2], Output vec4[2]
    for (uint32_t l = 0; l < n; l++) OP(59, 62, 70 + l, 3);                            // OpVariable Output
    if (extra & X_BUILTIN) OP(59, 63, 80, 3);
    if (extra & X_INPUT) OP(59, 64, 81, 1);
    if (extra & X_ARRAY) OP(59, 69, 82, 3);
    if (extra & X_NOLOC) OP(59, 62, 83, 3);                                            // an output without a location (not a colour target we can name)
}
static void c_mask(void) {
    fs_spv(0, 5, 0); CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0x1f);
    fs_spv(0, 1, X_BUILTIN | X_INPUT | X_NOLOC); CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0x1);
    fs_spv(2, 1, X_ARRAY); CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0x4 | 0xc0);
    fs_spv(0, 0, X_BUILTIN); CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0);
    fs_spv(30, 3, 0); CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0xc0000000u);   // (locations 32.. are left out)
    fs_spv(0, 5, 0);
    CHECK_EQ(etr_vkn_fsout_mask(g_w, 4), 0);                          // shorter than a header
    CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n - 2), 0x0f);                 // the last OpVariable cut in half: stops there
    CHECK_EQ(etr_vkn_fsout_mask(NULL, 10), 0);
    g_w[0] = 0x12345678u; CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0); g_w[0] = 0x07230203u;
    g_w[3] = 0; CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0); g_w[3] = 200;
    g_w[5] = 0; CHECK_EQ(etr_vkn_fsout_mask(g_w, g_n), 0);            // a zero word count: stops at once
    for (uint32_t k = 0; k <= 8; k++) { size_t n = 0; const uint32_t *s = etr_vkn_ceil_fs_words(k, &n); CHECK_EQ(etr_vkn_fsout_mask(s, n), (1u << k) - 1); }   // real modules
    fprintf(stderr, "FSOUT mask ok\n");
}
static uint64_t g_key_a; static _Atomic int g_go;
static void *t_note(void *arg) {
    const int t = (int)(intptr_t)arg;
    while (!atomic_load(&g_go)) {}
    for (int k = 0; k < 5000; k++) {
        etr_vkn_fsout_note(7, 0x665dc837d9491750ull + (uint64_t)(k % 3), 0x1f, 2);   // counted (OPAQUE: 5 outputs, 2 targets)
        etr_vkn_fsout_note(13 + 4 + t, 0xb2f309e9d8c4b774ull, 0x3, 2);               // a chunk of the shading pass: 2 of 2, not counted
        etr_vkn_fsout_note(13 + t, 0xaa00000000000001ull, 0x1, 0);                   // a chunk of the pre-pass: depth only, counted
        etr_vkn_fsout_note(9, 0x4d47d50a08522a1cull, 0x3, 5);                        // fewer outputs than targets: not counted
        etr_vkn_fsout_note(10, 0, 0x3, 0);                                           // no key: not counted
    }
    return NULL;
}
static void c_note(void) {
    etr_vkn_fsout_test_set(1);
    etr_vkn_fsout_note(7, 1, 0x1, 1); etr_vkn_fsout_note(7, 1, 0, 0); etr_vkn_fsout_note(7, 1, 0xff, 8); etr_vkn_fsout_note(7, 1, 0xff, 40);
    CHECK_EQ(etr_vkn_fsout_count(-1), 0);
    etr_vkn_fsout_census();   // nothing counted: no line
    pthread_t th[4];
    for (int t = 0; t < 4; t++) pthread_create(&th[t], NULL, t_note, (void *)(intptr_t)t);
    atomic_store(&g_go, 1);
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    CHECK_EQ(etr_vkn_fsout_count(7), 20000); CHECK_EQ(etr_vkn_fsout_count(5), 20000); CHECK_EQ(etr_vkn_fsout_count(9), 0); CHECK_EQ(etr_vkn_fsout_count(10), 0);
    CHECK_EQ(etr_vkn_fsout_count(-1), 40000);
    etr_vkn_fsout_note(30, 2, 0x2, 1); CHECK_EQ(etr_vkn_fsout_count(-1), 40001);   // out of range: "(other)"
    etr_vkn_fsout_census();
    etr_vkn_fsout_census();   // nothing new: no second line
    etr_vkn_fsout_test_set(0);
    etr_vkn_fsout_note(7, 1, 0x1f, 1); CHECK_EQ(etr_vkn_fsout_count(-1), 0);
    fprintf(stderr, "FSOUT note ok\n");
}
// ---- the draw stack ----
static uint8_t g_ctrl_x[0x880];
static void c_stack_run(int outputs) {
    setup(NULL);
    CHECK(etr_vkn_fsout_on());
    if (outputs) {   // program A again, its fragment stage with five colour outputs and A's bindings (the G-buffer shape)
        memset(g_ctrl_x, 0x7b, sizeof g_ctrl_x);
        const xb fs[] = {{4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0}, {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | 0, 3u << 16 | 1, 2u << 20 | 0x80000100u},
                         {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}, {22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0}};
        fs_spv(0, 5, X_BUILTIN);
        const uint32_t dec[][4] = {{4u << 16 | 71, 50, 33, 4}, {4u << 16 | 71, 50, 34, 0}, {4u << 16 | 71, 51, 33, 10}, {4u << 16 | 71, 51, 34, 0},
                                   {4u << 16 | 71, 52, 33, 16}, {4u << 16 | 71, 52, 34, 0}, {4u << 16 | 71, 53, 33, 22}, {4u << 16 | 71, 53, 34, 0}};
        memmove(g_w + 5 + 32, g_w + 5, (g_n - 5) * 4); memcpy(g_w + 5, dec, sizeof dec); g_n += 32;   // the bindings' decorations first (as A's)
        write_bundle(g_ctrl_x, 4, fs, 4, 0, NULL, 0, g_w, g_n);
        const uint8_t *a[2] = {g_ctrl[0], g_ctrl_x};
        set_shaders(g_prog[0], 2, a);
        etr_vkn_draw_drain();
    }
    g_since = mk_seq; frame_v(0);
    const uint64_t o = etr_vkn_fsout_count(7), p = etr_vkn_fsout_count(5), all = etr_vkn_fsout_count(-1);
    fprintf(stderr, "FSOUT stack outputs %d: OPAQUE %llu, pre-pass %llu, all %llu\n", outputs, (unsigned long long)o, (unsigned long long)p, (unsigned long long)all);
    if (outputs) { CHECK_EQ(o, 71); CHECK_EQ(p, 1); CHECK_EQ(all, 72); }
    else CHECK_EQ(all, 0);
    etr_vkn_fsout_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_stack(void) { c_stack_run(1); }
static void c_stack0(void) { c_stack_run(0); }
static void c_off(void) {
    setenv("DM_VK_NATIVE_FSOUT", "0", 1);
    etr_vkn_fsout_install();
    CHECK(!etr_vkn_fsout_on());
    etr_vkn_fsout_note(7, 1, 0x1f, 1); CHECK_EQ(etr_vkn_fsout_count(-1), 0);
    fprintf(stderr, "FSOUT off ok\n");
}
int main(void) {
    setenv("DM_VK_NATIVE_FSOUT", "1", 0);   // [Р20 3.12] the census is off by default now: the test turns it on (c_off sets 0)
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    (void)g_key_a;
    static char out[1 << 21];
    CHECK(run(c_mask, "c_mask", out, sizeof out) == 0); HAS("FSOUT mask ok");
    CHECK(run(c_note, "c_note", out, sizeof out) == 0); HAS("FSOUT note ok");
    HAS("draws whose fragment stage writes colour targets the pass lacks 40001 - DEPTH_OCCLUSION 20000, OPAQUE 20000, (other) 1; programs:");
    HAS(" in OPAQUE (outputs 0x1f, targets 2)"); HAS("aa00000000000001 in DEPTH_OCCLUSION (outputs 0x1, targets 0)"); HAS("G-buffer programs after r_deferred changed");
    CHECK(strstr(out, "b2f309e9d8c4b774") == NULL); CHECK(strstr(out, "4d47d50a08522a1c") == NULL);
    { const char *a = strstr(out, "[vkn] fsout [5.3] (since"); CHECK(a && !strstr(a + 1, "[vkn] fsout [5.3] (since")); }   // one line only
    CHECK(run(c_off, "c_off", out, sizeof out) == 0); HAS("FSOUT off ok");
    CHECK(run(c_stack0, "c_stack0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("FSOUT stack outputs 0: OPAQUE 0, pre-pass 0, all 0");
    CHECK(!strstr(out, "[vkn] fsout [5.3] (since")); HAS("[vkn] fsout [5.3]: DM_VK_NATIVE_FSOUT=1");
    CHECK(run(c_stack, "c_stack", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("FSOUT stack outputs 1: OPAQUE 71, pre-pass 1, all 72"); HAS("[vkn] fsout [5.3] (since start, +72)");
    { const char *c = strstr(out, "FSOUT stack"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    { const char *c = strstr(out, "[vkn] fsout [5.3] (since"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    if (g_fails) { printf("etr_vkn_fsout_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_fsout_test: %d checks passed\n", g_checks);
    return 0;
}
