// [ETERNAL route B, hh 3.12] Host test: the 3D targets change size between frames, as when DOOM Eternal goes docked <-> handheld (the
// handheld maximum 3D scale 0.72 makes the renderer pick another row of its dynamic-resolution ladder: other textures, smaller, over the
// same storage as the 1.0 row - hle_etr_vkn_rtalias.h) and back. Route B's caches keyed by what a pass draws into (the framebuffer
// cache 5.5f.9, the render passes, the plan of 4.2 / 5.3а, the support blocks by viewport size, the draw's sets) must take the other
// size and come back, with the validator of the mock Vulkan clean (render area inside the framebuffer, the framebuffer inside every
// attachment, live views) and every draw recorded in every frame.
//   c_resize   the draw test's stack (etr_vkn_draw_test.c, included): frames of OPAQUE (colour + depth, five draws) and the pre-pass
//              (depth only) at 64x32, then at the 0.72 row (46x23: new textures), five round trips, then two more frames at each size;
//              the same textures again hit the framebuffer cache; nothing refused, no size mismatch;
//   c_resize0  the same with the framebuffer cache off (DM_VK_NATIVE_FBCACHE=0).
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_hh_test).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main

static tex_t g_small[2];   // the 0.72 row: colour, depth
// one frame: OPAQUE into (col, dep) at w x h with five draws of program A, the pre-pass into dep with one of program B
static void frame_sized(int slot, const tex_t *col, const tex_t *dep, int w, int h) {
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    engine_cache(7, col, dep, 0x4000);
    setrt(c7, col, dep);
    set4(i_vp, c7, 0, 0, w, h); set4(i_sc, c7, 0, 0, w, h);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    bind_vbs(c7, 0, 1, &v0);
    for (int k = 0; k < 5; k++) { const uint32_t d[4] = {0x10000000u + (uint32_t)k, 1, 2, 3}; update_ubo(c7, A(0x1800), 16, 0, 16, d); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }
    engine_cache(5, NULL, dep, 0x4000);
    setrt(c5, NULL, dep);
    set4(i_vp, c5, 0, 0, w, h); set4(i_sc, c5, 0, 0, w, h);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(0x3000));
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static int g_fbcache = 1;
static void run_resize(void) {
    if (!g_fbcache) setenv("DM_VK_NATIVE_FBCACHE", "0", 1);
    setup(NULL);
    mktex(&g_small[0], NVN_FORMAT_RGBA8, 46, 23, 400); mktex(&g_small[1], NVN_FORMAT_DEPTH32F_STENCIL8, 46, 23, 401);
    int slot = 0, frames = 0, bad = 0;
    const tex_t *big_c = &g_tex[7], *big_d = &g_tex[CTX_N];
    // docked frames, then 5 round trips (handheld frames, docked frames), then two more of each
    for (int r = -1; r < 7; r++) {
        for (int small = 0; small <= 1; small++) {
            if (r < 0 && small) continue;
            const int n = r >= 5 ? 2 : 3;
            for (int f = 0; f < n; f++) {
                g_since = mk_seq;
                if (small) frame_sized(slot, &g_small[0], &g_small[1], 46, 23); else frame_sized(slot, big_c, big_d, 64, 32);
                const int d7 = count_ops(g_cb7, MK_E_DRAW_IDX), d5 = count_ops(g_cb5, MK_E_DRAW_IDX);
                if (d7 != 5 || d5 != 1) { bad++; printf("frame %d (%s): OPAQUE draws %d, pre-pass draws %d\n", frames, small ? "46x23" : "64x32", d7, d5); }
                mk_ev e;   // the render area of OPAQUE's pass begin = this frame's size
                if (nth_op(g_cb7, MK_E_BEGIN_RP, 0, &e) && (e.rect.extent.width > (uint32_t)(small ? 46 : 64) || e.rect.extent.height > (uint32_t)(small ? 23 : 32))) {
                    bad++; printf("frame %d: render area %ux%u past the target\n", frames, e.rect.extent.width, e.rect.extent.height); }
                slot ^= 1; frames++;
            }
        }
    }
    vkn_rp_stats s; vkn_rp_stats_get(&s);
    printf("RESIZE frames %d bad %d fb made %llu hits %llu fail %llu size_mismatch %llu no_view %llu no_targets %llu\n", frames, bad,
           (unsigned long long)s.fb_made, (unsigned long long)s.fb_hits, (unsigned long long)s.fb_fail, (unsigned long long)s.size_mismatch,
           (unsigned long long)s.no_view, (unsigned long long)s.no_targets);
    CHECK_EQ(bad, 0); CHECK_EQ(s.fb_fail, 0); CHECK_EQ(s.size_mismatch, 0); CHECK_EQ(s.no_view, 0); CHECK_EQ(s.no_targets, 0);
    if (g_fbcache) CHECK(s.fb_made <= 4 && s.fb_hits >= (uint64_t)(2 * frames - 4));   // OPAQUE and the pre-pass at two sizes: 4 framebuffers, the rest hits
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    for (g_fbcache = 1; g_fbcache >= 0; g_fbcache--) {
        CHECK(run(run_resize, g_fbcache ? "c_resize" : "c_resize0", out, sizeof out) == 0);
        CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        const char *l = strstr(out, "RESIZE "); if (l) printf("%s: %.*s\n", g_fbcache ? "c_resize" : "c_resize0", (int)strcspn(l, "\n"), l);
    }
    printf("etr_vkn_hh_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
