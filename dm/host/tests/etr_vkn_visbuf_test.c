// [ETERNAL route B 5.20 V0 1.12] Host test of the visibility-buffer study V0: DM_VK_NATIVE_FSPROG (dm/host/hle_etr_vkn_fsprog.c and its
// hooks in hle_etr_vkn_state.c / _draw.c / _frame.c / _vis.c) and DM_VK_NATIVE_VISBUF=3 (hle_etr_vkn_visbuf.c and its hooks in
// hle_etr_vkn_pass.c / _state.c / _draw.c, the id writers of vkn_vis.c and hle_etr_vkn_mrg_spv.c). Cases (each a child process):
//   c_scan     etr_vkn_fsprog_scan on compiled modules (tests/etr_vkn_fsprog_synth.inc: a vertex stage with two 3D samples and one 2D,
//              a fragment stage with discard and outputs 0, 1, 3, 4; the id writers: output 0, no image read; garbage / a wrong magic = 0)
//              and Fable's rule (etr_vkn_fsprog_fit: motion vectors, vertex textures, a long vertex stage, no fragment stage);
//   c_mflag    the merged id writers (etr_vkn_mrg_flag_spv kinds 3..5): the input's Location patched, the output's stays 0, Capability
//              Geometry, the set patched; kinds 0..2 as before (no output);
//   c_fp0      FSPROG off: frame_v (the draw test's pre-pass of 3 draws + OPAQUE 71 draws) records no query, makes no pool, no line;
//   c_fp1      FSPROG=1 (every frame armed), the device with pipeline statistics: every query begins and ends inside the pass (the
//              validator: no query across a pass end, one of each type at a time), OPAQUE program A gets every visible sample of its 71
//              draws (the mock: 1 sample a draw, 2 fragment invocations a sample -> 2.00 a visible px), the pre-pass rows B / A; the
//              census line and the gate line; nothing unknown, no room asked;
//   c_fp_nost  the same on a device without pipeline statistics: occlusion only (the invocations 0, counted "no statistics");
//   c_vb0      VISBUF unset: the pre-pass pass has no colour attachment (as before);
//   c_vb3      VISBUF=3: the pre-pass pass gets the R32UI id target as colour slot 0; every pipeline of it has one colour attachment, the
//              writer's pipeline the id writer module (vkn_vis_v_module_kind(3, kind | VKN_VIS_W_ID)) with the slot written, the others
//              (B unflagged, A with its own fragment stage) the slot masked; OPAQUE untouched (its pass and pipelines as at c_vb0); the
//              census line; the validator clean (pipelines built for the open pass);
//   c_vb3_nogs VISBUF=3 on a device without geometryShader: refused (red line), the pre-pass as at c_vb0.
// [5.20 V0b 2.12] + c_scan: the deforming-vertex bits (tests/etr_vkn_fsprog_synth2.inc: bones indexed by an attribute through a local = bit
//              34; a storage buffer indexed by gl_VertexIndex = bit 35 only) and the rule with motion vectors (etr_vkn_fsprog_fit_mv); c_fp1: the draws seen
//              (arrived = in spans = 71 a frame of OPAQUE), the size classes of the rows; c_vb4 / c_vb4s / c_vb5: VISBUF=4 with the threshold 0
//              (every writer writes the id, as 3) / huge (no writer does: the plain writer, the slot masked, counted small), VISBUF=5 (none).
//              The chunks and the tail of a split: etr_vkn_parrec_test.c run_fsprog.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_visbuf_test for this one).
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_fsprog.h"
#include "../hle_etr_vkn_visbuf.h"
#include "../hle_etr_vkn_mrg_spv.h"
#include "../hle_etr_vkn_ctx.h"
#include "../../gfx/vkn/vkn_vis.h"
#include "../../gfx/vkn/vkn_vis_flag_id_frag.inc"
#include "etr_vkn_fsprog_synth.inc"
#include "etr_vkn_fsprog_synth2.inc"   // [5.20 V0b] k_fp_skin / k_fp_rigid

// ---------------------------------------------------------------- the SPIR-V facts, the rule
static void c_scan(void) {
    const uint64_t v = etr_vkn_fsprog_scan(k_fp_vs, sizeof k_fp_vs / 4), f = etr_vkn_fsprog_scan(k_fp_fs, sizeof k_fp_fs / 4);
    fprintf(stderr, "SCAN vs instr %u img %u 3d %u kill %d outs %#x; fs instr %u img %u kill %d outs %#x\n", etr_vkn_fsprog_instr(v), etr_vkn_fsprog_img(v), etr_vkn_fsprog_img3d(v),
           etr_vkn_fsprog_kill(v), etr_vkn_fsprog_outs(v), etr_vkn_fsprog_instr(f), etr_vkn_fsprog_img(f), etr_vkn_fsprog_kill(f), etr_vkn_fsprog_outs(f));
    CHECK(etr_vkn_fsprog_scanned(v) && etr_vkn_fsprog_scanned(f));
    CHECK_EQ(etr_vkn_fsprog_img(v), 3); CHECK_EQ(etr_vkn_fsprog_img3d(v), 2); CHECK_EQ(etr_vkn_fsprog_kill(v), 0); CHECK_EQ(etr_vkn_fsprog_outs(v), 1);   // (its varying at location 0)
    CHECK(etr_vkn_fsprog_instr(v) >= 8 && etr_vkn_fsprog_instr(v) < 100);
    CHECK_EQ(etr_vkn_fsprog_img(f), 0); CHECK_EQ(etr_vkn_fsprog_kill(f), 1); CHECK_EQ(etr_vkn_fsprog_outs(f), 0x1b);
    const uint64_t w = etr_vkn_fsprog_scan(k_vis_flag_id_s1_k0, sizeof k_vis_flag_id_s1_k0 / 4);
    CHECK(etr_vkn_fsprog_scanned(w)); CHECK_EQ(etr_vkn_fsprog_outs(w), 1); CHECK_EQ(etr_vkn_fsprog_img(w), 0); CHECK_EQ(etr_vkn_fsprog_kill(w), 0);
    uint32_t bad[64]; memcpy(bad, k_fp_fs, sizeof bad); bad[0] = 0x12345678;
    CHECK_EQ(etr_vkn_fsprog_scan(bad, 64), 0); CHECK_EQ(etr_vkn_fsprog_scan(k_fp_fs, 3), 0); CHECK_EQ(etr_vkn_fsprog_scan(NULL, 100), 0);
    { uint32_t t[sizeof k_fp_fs / 4]; memcpy(t, k_fp_fs, sizeof t); t[9] = 0xffff0000u | (t[9] & 0xffff);   // a word count past the end: stops there
      (void)etr_vkn_fsprog_scan(t, sizeof t / 4); }
    // Fable's rule: a fit program = static with a lightmap (no motion vectors at location 1), no vertex texture, a short vertex stage
    const uint64_t vs_ok = 1ull << 33 | 885, fs_gb = 1ull << 33 | 0x1dull << 40 | 13ull << 16;   // (337d08f4 / 665dc837: 885 instructions, outputs 0, 2, 3, 4)
    const char *why;
    CHECK(etr_vkn_fsprog_fit(vs_ok, fs_gb, 1, &why)); CHECK(!strcmp(why, "fit"));
    CHECK(!etr_vkn_fsprog_fit(vs_ok, fs_gb | 2ull << 40, 1, &why)); CHECK(!strcmp(why, "motion vectors"));
    CHECK(!etr_vkn_fsprog_fit(v, fs_gb, 1, &why)); CHECK(!strcmp(why, "vertex textures"));
    CHECK(!etr_vkn_fsprog_fit(1ull << 33 | (ETR_FSPROG_VS_MAX + 1), fs_gb, 1, &why)); CHECK(!strcmp(why, "long vertex"));
    CHECK(!etr_vkn_fsprog_fit(vs_ok, 0, 1, &why)); CHECK(!strcmp(why, "not scanned"));
    CHECK(!etr_vkn_fsprog_fit(vs_ok, 0, 0, &why)); CHECK(!strcmp(why, "no fragment stage"));
    // [5.20 V0b] the deforming bit: the bones indexed by an attribute (through a local) = 1, a buffer indexed by gl_VertexIndex = 0; the fragment
    // stage of the test (outputs, no attribute) and the plain vertex stage = 0
    const uint64_t sk = etr_vkn_fsprog_scan(k_fp_skin, sizeof k_fp_skin / 4), rg = etr_vkn_fsprog_scan(k_fp_rigid, sizeof k_fp_rigid / 4);
    fprintf(stderr, "SCAN skin instr %u deform %d vindex %d outs %#x; rigid instr %u deform %d vindex %d outs %#x\n", etr_vkn_fsprog_instr(sk), etr_vkn_fsprog_deform(sk),
            etr_vkn_fsprog_vindex(sk), etr_vkn_fsprog_outs(sk), etr_vkn_fsprog_instr(rg), etr_vkn_fsprog_deform(rg), etr_vkn_fsprog_vindex(rg), etr_vkn_fsprog_outs(rg));
    CHECK(etr_vkn_fsprog_scanned(sk) && etr_vkn_fsprog_scanned(rg));
    CHECK_EQ(etr_vkn_fsprog_vindex(sk), 0); CHECK_EQ(etr_vkn_fsprog_vindex(rg), 1); CHECK_EQ(etr_vkn_fsprog_vindex(v), 0);   // (bit 35: by gl_VertexIndex)
    CHECK_EQ(etr_vkn_fsprog_deform(sk), 1); CHECK_EQ(etr_vkn_fsprog_deform(rg), 0); CHECK_EQ(etr_vkn_fsprog_outs(sk), 0x18); CHECK_EQ(etr_vkn_fsprog_outs(rg), 0x18);
    CHECK_EQ(etr_vkn_fsprog_deform(v), 0); CHECK_EQ(etr_vkn_fsprog_deform(f), 0);
    // the rule with motion vectors: location 1 allowed for a vertex stage that does not deform, its limit ETR_FSPROG_VS_MAX_MV
    const uint64_t fs_mv = fs_gb | 2ull << 40, vs_mv = 1ull << 33 | 1700;
    CHECK(etr_vkn_fsprog_fit_mv(vs_ok, fs_gb, 1, &why)); CHECK(!strcmp(why, "fit"));
    const uint64_t rg0 = rg & ~(1ull << 35);   // (the rigid stage without its gl_VertexIndex read)
    CHECK(etr_vkn_fsprog_fit_mv(rg0, fs_mv, 1, &why)); CHECK(!strcmp(why, "fit")); CHECK(!etr_vkn_fsprog_fit(rg0, fs_mv, 1, &why)); CHECK(!strcmp(why, "motion vectors"));
    CHECK(!etr_vkn_fsprog_fit_mv(rg, fs_mv, 1, &why)); CHECK(!strcmp(why, "vertex by its index")); CHECK(etr_vkn_fsprog_fit_mv(rg, fs_gb, 1, &why));
    CHECK(!etr_vkn_fsprog_fit_mv(sk, fs_mv, 1, &why)); CHECK(!strcmp(why, "deforming vertex"));
    CHECK(etr_vkn_fsprog_fit_mv(sk, fs_gb, 1, &why));   // (no motion vectors: the deforming bit does not matter, as the strict rule)
    CHECK(etr_vkn_fsprog_fit_mv(vs_mv, fs_mv, 1, &why)); CHECK(!etr_vkn_fsprog_fit_mv(vs_mv, fs_gb, 1, &why)); CHECK(!strcmp(why, "long vertex"));
    CHECK(!etr_vkn_fsprog_fit_mv(1ull << 33 | (ETR_FSPROG_VS_MAX_MV + 1), fs_mv, 1, &why)); CHECK(!strcmp(why, "long vertex"));
    CHECK(!etr_vkn_fsprog_fit_mv(v, fs_mv, 1, &why)); CHECK(!strcmp(why, "vertex textures"));
    CHECK(!etr_vkn_fsprog_fit_mv(vs_ok, fs_mv, 0, &why)); CHECK(!strcmp(why, "no fragment stage"));
    CHECK_EQ(etr_vkn_fsprog_cls(255, 0), 0); CHECK_EQ(etr_vkn_fsprog_cls(256, 0), 1); CHECK_EQ(etr_vkn_fsprog_cls(1023, 0), 1); CHECK_EQ(etr_vkn_fsprog_cls(1024, 0), 2); CHECK_EQ(etr_vkn_fsprog_cls(0, 1), 3);
    fprintf(stderr, "FP scan ok\n");
}
// ---------------------------------------------------------------- the merged id writers
static int dec_of(const uint32_t *w, size_t n, uint32_t id, uint32_t dec, uint32_t *val) {
    for (size_t i = 5; i < n;) { const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc) break; if (op == 71 && wc >= 4 && w[i + 1] == id && w[i + 2] == dec) { *val = w[i + 3]; return 1; } i += wc; }
    return 0;
}
static void c_mflag(void) {
    for (int k = 0; k < 6; k++) {
        uint32_t w[1024]; const size_t n = etr_vkn_mrg_flag_spv(k, 5, 7, w, 1024);
        CHECK(n > 0);
        uint32_t in = 0, out = 0, geo = 0, set = 99;
        for (size_t i = 5; i < n;) {
            const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc) break;
            if (op == 59 && wc >= 4 && w[i + 3] == 1 && !in) { uint32_t l; if (dec_of(w, n, w[i + 2], 30, &l)) in = w[i + 2]; }   // the input with a Location
            if (op == 59 && wc >= 4 && w[i + 3] == 3) out = w[i + 2];
            if (op == 17 && w[i + 1] == 2) geo = 1;
            if (op == 71 && wc == 4 && w[i + 2] == 34) set = w[i + 3];
            i += wc;
        }
        uint32_t li = 99, lo = 99; CHECK(in && dec_of(w, n, in, 30, &li)); CHECK_EQ(li, 7); CHECK_EQ(set, 5);
        if (k >= 3) { CHECK(out && dec_of(w, n, out, 30, &lo)); CHECK_EQ(lo, 0); CHECK(geo); CHECK(etr_vkn_fsprog_outs(etr_vkn_fsprog_scan(w, n)) == 1); }
        else { CHECK(!out); CHECK(!geo); }
    }
    uint32_t w[8]; CHECK_EQ(etr_vkn_mrg_flag_spv(6, 0, 0, w, 1024), 0); CHECK_EQ(etr_vkn_mrg_flag_spv(3, 0, 0, w, 8), 0);
    fprintf(stderr, "FP mflag ok\n");
}

// ---------------------------------------------------------------- the census on the draw stack
typedef struct { int bq_occ, bq_st, eq, resets, begin_rp; } qscan;
static void qs(VkCommandBuffer cb, qscan *o) {
    memset(o, 0, sizeof *o);
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq; s++) {
        const mk_ev *e = mk_ev_at(s); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BEGIN_Q) { if (e->u[2]) o->bq_st++; else o->bq_occ++; }
        else if (e->op == MK_E_END_Q) o->eq++;
        else if (e->op == MK_E_RESET_QP) o->resets++;
        else if (e->op == MK_E_BEGIN_RP) o->begin_rp++;
    }
    pthread_mutex_unlock(&mk_mu);
}
static uint64_t key_of_ctrl(int i) { char hex[17]; xbg_shader_control_key(g_ctrl[i], hex); return strtoull(hex, NULL, 16); }
static void fp_case(uint32_t period, int stats) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1; mk_feat_v0 = stats;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    char pe[16]; snprintf(pe, sizeof pe, "%u", period); setenv("DM_VK_NATIVE_FSPROG", pe, 1);   // (at the install: the program build scans its modules)
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    CHECK_EQ(etr_vkn_fsprog_on(), period != 0);
    for (int f = 0; f < 3; f++) {   // (frame 2 = slot 0 again: frame 0's results are read at its begin)
        g_since = mk_seq; frame_v(f & 1);
        qscan q5, q7; qs(g_cb5, &q5); qs(g_cb7, &q7);
        fprintf(stderr, "FPQ f%d pre: occ %d st %d end %d resets %d; opaque: occ %d st %d end %d resets %d\n", f, q5.bq_occ, q5.bq_st, q5.eq, q5.resets, q7.bq_occ, q7.bq_st, q7.eq, q7.resets);
        if (!period) { CHECK_EQ(q5.bq_occ + q5.bq_st + q7.bq_occ + q7.bq_st, 0); continue; }
        CHECK(q7.bq_occ >= 1); CHECK_EQ(q7.bq_st, stats ? q7.bq_occ : 0); CHECK_EQ(q7.eq, q7.bq_occ + q7.bq_st);
        CHECK(q5.bq_occ >= 2); CHECK_EQ(q5.eq, q5.bq_occ + q5.bq_st);
    }
    etr_fsprog_row r[16]; const uint32_t n7 = etr_vkn_fsprog_rows(1, r, 16);
    if (period) {
        CHECK_EQ(n7, 1);   // program A (its two pipelines: the list and the strip) - one row by its keys
        if (n7) {
            fprintf(stderr, "FPROW opaque fs %016llx vs %016llx spans %llu draws %llu samples %llu fs_inv %llu ia %llu clip %llu fit %d\n", (unsigned long long)r[0].fs, (unsigned long long)r[0].vs,
                   (unsigned long long)r[0].spans, (unsigned long long)r[0].draws, (unsigned long long)r[0].samples, (unsigned long long)r[0].fs_inv, (unsigned long long)r[0].ia_prims,
                   (unsigned long long)r[0].clip_prims, r[0].fit);
            CHECK_EQ(r[0].fs, key_of_ctrl(1)); CHECK(r[0].has_fs); CHECK(etr_vkn_fsprog_scanned(r[0].fs_scan) && etr_vkn_fsprog_scanned(r[0].vs_scan));
            CHECK_EQ(r[0].samples, 71); CHECK_EQ(r[0].draws, 71);   // (frame 0 only: frame 1's slot is read at frame 3)
            CHECK_EQ(r[0].fs_inv, stats ? 142 : 0); CHECK_EQ(r[0].clip_prims, stats ? 142 : 0);
            uint64_t sd = 0, ss = 0; for (int k = 0; k < ETR_FSPROG_CLS_N; k++) { sd += r[0].draws_cls[k]; ss += r[0].samples_cls[k]; }
            CHECK_EQ(sd, r[0].draws); CHECK_EQ(ss, r[0].samples);   // [5.20 V0b] every span in a size class
        }
        uint64_t a1 = 0, s1 = 0, f1 = 0; etr_vkn_fsprog_seen(1, &a1, &s1, &f1);   // [5.20 V0b] the draws seen: all of OPAQUE's (one frame read)
        fprintf(stderr, "FPSEEN opaque arrived %llu in spans %llu frames %llu\n", (unsigned long long)a1, (unsigned long long)s1, (unsigned long long)f1);
        CHECK_EQ(f1, 1); CHECK_EQ(a1, 71); CHECK_EQ(s1, 71);
        etr_fsprog_row p[16]; const uint32_t n5 = etr_vkn_fsprog_rows(0, p, 16);
        // B (vertex only): its first bracket's draw counted by the visibility layer's own query (the context's first guess: the span yields to
        // it, no sample of ours), then its writer draw; A (its own fragment stage). Equal samples: by fragment key (B's 0 first)
        CHECK_EQ(n5, 2);
        if (n5 == 2) { CHECK_EQ(p[0].samples, 1); CHECK_EQ(p[0].draws, 2); CHECK_EQ(p[0].spans, 2); CHECK(!p[0].has_fs); CHECK_EQ(p[1].samples, 1); CHECK(p[1].has_fs); }
        CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_YIELD), 1);
        CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_UNKNOWN_PIPE), 0); CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_NOROOM), 0);
        CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_UNREADY), 0); CHECK(etr_vkn_fsprog_stat(ETR_FSPROG_S_ARMED) >= 6);
        if (!stats) CHECK(etr_vkn_fsprog_stat(ETR_FSPROG_S_NOSTATS) > 0); else CHECK_EQ(etr_vkn_fsprog_stat(ETR_FSPROG_S_NOSTATS), 0);
    } else CHECK_EQ(n7, 0);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_fp0(void) { fp_case(0, 1); }
static void c_fp1(void) { fp_case(1, 1); }
static void c_fp_nost(void) { fp_case(1, 0); }

// ---------------------------------------------------------------- the id target
typedef struct { int rp_color, rp_r32, binds, one_att, written, masked, idmod; VkRenderPass rp; } vscan;
static void vs_scan(VkCommandBuffer cb, VkShaderModule idm, vscan *o) {
    memset(o, 0, sizeof *o);
    enum { MAXE = 4096 }; static mk_ev ev[MAXE]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq && n < MAXE; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb) ev[n++] = *e; }
    pthread_mutex_unlock(&mk_mu);
    for (int k = 0; k < n; k++) {
        const mk_ev *e = &ev[k];
        if (e->op == MK_E_BEGIN_RP) {
            mk_obj *rp = mk_obj_of(e->a[0]); if (!rp) continue;
            o->rp = (VkRenderPass)(uintptr_t)e->a[0]; o->rp_color = (int)rp->rp.ncolor;
            if (rp->rp.ncolor && rp->rp.att[rp->rp.color[0].attachment].format == VK_FORMAT_R32_UINT) o->rp_r32++;
        } else if (e->op == MK_E_BIND_PIPE && e->u[0] == (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS) {
            mk_obj *p = mk_obj_of(e->a[0]); if (!p) continue;
            o->binds++;
            if (p->gp.natt == 1) { o->one_att++; if (p->gp.att[0].colorWriteMask) o->written++; else o->masked++; }
            if (idm && p->gp.nst == 2 && p->gp.module[1] == idm) o->idmod++;
        }
    }
}
static void vb_clear(void *c5) { ((void (*)(NVNcommandBuffer *, float, uint32_t, int, int))i_clds)((NVNcommandBuffer *)c5, 1.0f, 0xff, 0, 0xff); }   // [5.20 V0b] the engine's depth clear
static void vb_case(int mode, int gs, uint32_t minidx) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1; mk_feat_v0 = gs;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    char me[8]; snprintf(me, sizeof me, "%d", mode);
    if (mode) setenv("DM_VK_NATIVE_VISBUF", me, 1); else unsetenv("DM_VK_NATIVE_VISBUF");
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    CHECK_EQ(etr_vkn_visbuf_mode(), mode);
    etr_vkn_visbuf_test_set(mode, 1, 1);   // (the draw test's depth target is 64x32)
    etr_vkn_visbuf_test_minidx(minidx);    // [5.20 V0b] (mode 4's threshold)
    const int on = mode && gs, ids = mode == 3 || (mode == 4 && minidx == 0);   // ids: every writer writes the id
    g_pre_after_rt = vb_clear;   // (the pre-pass clears its depth after its targets: =4 / 5 clear the id slot with it)
    for (int f = 0; f < 2; f++) {
        g_since = mk_seq; frame_v(f & 1);
        const VkShaderModule idm = vkn_vis_v_module_kind(3, (int)etr_vkn_vis_stat("wkind") | VKN_VIS_W_ID);
        vscan p5, p7; vs_scan(g_cb5, on ? idm : VK_NULL_HANDLE, &p5); vs_scan(g_cb7, VK_NULL_HANDLE, &p7);
        fprintf(stderr, "VB f%d pre: colour %d r32 %d binds %d one %d written %d masked %d idmod %d; opaque: colour %d r32 %d binds %d one %d written %d\n", f, p5.rp_color, p5.rp_r32, p5.binds,
               p5.one_att, p5.written, p5.masked, p5.idmod, p7.rp_color, p7.rp_r32, p7.binds, p7.one_att, p7.written);
        CHECK_EQ(count_ops(g_cb5, MK_E_DRAW_IDX), 3); CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 71);
        CHECK_EQ(p7.rp_r32, 0); CHECK_EQ(p7.rp_color, 1); CHECK_EQ(p7.one_att, p7.binds);   // OPAQUE: its one RGBA8 target, as before
        if (on) {
            CHECK_EQ(p5.rp_color, 1); CHECK(p5.rp_r32 >= 1); CHECK_EQ(p5.one_att, p5.binds); CHECK(idm != VK_NULL_HANDLE);
            if (ids) { CHECK_EQ(p5.idmod, p5.written); CHECK(p5.written >= 1); CHECK(p5.masked >= 1); }   // the writer writes the id, B unflagged / A mask it
            else { CHECK_EQ(p5.idmod, 0); CHECK_EQ(p5.written, 0); CHECK(p5.masked >= 2); }   // [5.20 V0b] no draw writes it: every slot masked
        } else { CHECK_EQ(p5.rp_color, 0); CHECK_EQ(p5.rp_r32, 0); CHECK_EQ(p5.one_att, 0); }
    }
    if (on) {
        CHECK(etr_vkn_visbuf_stat(ETR_VB_N_PASS_SETS) >= 2); CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_DRAWS), 6);
        CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_WRITER), ids ? 3 : 0); CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_SMALL), ids ? 0 : 3);   // [5.20 V0b]
        CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_OWNFS), 2); CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_NOFS), 1);
        fprintf(stderr, "VBCLR mode %d clears %llu\n", mode, (unsigned long long)etr_vkn_visbuf_stat(ETR_VB_N_CLEARS));
        CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_CLEARS), mode >= 4 ? 2 : 0);   // (one a frame, with the depth)
        CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_NOMOD), 0); CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_NOIMG), 0);
    } else CHECK_EQ(etr_vkn_visbuf_stat(ETR_VB_N_DRAWS), 0);
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_vb0(void) { vb_case(0, 1, ETR_VISBUF_MINIDX); }
static void c_vb3(void) { vb_case(3, 1, ETR_VISBUF_MINIDX); }
static void c_vb3_nogs(void) { vb_case(3, 0, ETR_VISBUF_MINIDX); }
static void c_vb4(void) { vb_case(4, 1, 0); }            // [5.20 V0b] every draw big: as 3 (+ the clear)
static void c_vb4s(void) { vb_case(4, 1, 1u << 30); }    // every draw small: no id
static void c_vb5(void) { vb_case(5, 1, 0); }            // the target alone

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    CHECK(run(c_scan, "c_scan", out, sizeof out) == 0); HAS("FP scan ok");
    { const char *c = strstr(out, "SCAN "); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_mflag, "c_mflag", out, sizeof out) == 0); HAS("FP mflag ok");
    CHECK(run(c_fp0, "c_fp0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); CHECK(!strstr(out, "[vkn] fsprog"));
    CHECK(run(c_fp1, "c_fp1", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("[vkn] fsprog [5.20]/10s OPAQUE (DM_VK_NATIVE_FSPROG=1): sampled frames 1; draws seen 71.0 of 71.0 a frame (100.0 %)"); HAS("= 2.00 a visible px");
    HAS("[vkn] fsprog gate V0b [5.20]: (0) draws seen OPAQUE 100.0 %"); HAS("with motion vectors: fit");
    HAS("[vkn] fsprog OPAQUE  1. fs "); HAS("[vkn] fsprog [5.20]/10s pre-pass");
    for (const char *c = out; (c = strstr(c, "[vkn] fsprog")); c++) printf("  %.*s\n", (int)strcspn(c, "\n"), c);
    { const char *c = strstr(out, "FPROW"); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_fp_nost, "c_fp_nost", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("no pipeline statistics on this device");
    CHECK(run(c_vb0, "c_vb0", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); CHECK(!strstr(out, "[vkn] visbuf"));
    CHECK(run(c_vb3, "c_vb3", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    HAS("DM_VK_NATIVE_VISBUF=3 - DIAGNOSTICS"); HAS("[vkn] visbuf/10s [5.20 V0b] (DM_VK_NATIVE_VISBUF=3)"); HAS("id image 64x32 R32UI made"); HAS("limits: id draws in one frame max");
    for (const char *c = out; (c = strstr(c, "VB f")); c++) printf("  %.*s\n", (int)strcspn(c, "\n"), c);
    { const char *c = strstr(out, "[vkn] visbuf/10s"); if (c) printf("  %.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_vb3_nogs, "c_vb3_nogs", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_VISBUF=3 refused: the device has no geometryShader");
    CHECK(run(c_vb4, "c_vb4", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("[vkn] visbuf/10s [5.20 V0b] (DM_VK_NATIVE_VISBUF=4, MINIDX=0)");
    for (const char *c = out; (c = strstr(c, "VB f")); c++) printf("  4: %.*s\n", (int)strcspn(c, "\n"), c);
    { const char *c = strstr(out, "VBCLR"); if (c) printf("  %.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_vb4s, "c_vb4s", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    for (const char *c = out; (c = strstr(c, "VB f")); c++) printf("  4s: %.*s\n", (int)strcspn(c, "\n"), c);
    { const char *c = strstr(out, "[vkn] visbuf/10s"); if (c) printf("  %.*s\n", (int)strcspn(c, "\n"), c); }
    CHECK(run(c_vb5, "c_vb5", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL); HAS("DM_VK_NATIVE_VISBUF=5 - DIAGNOSTICS");
    if (g_fails) { printf("etr_vkn_visbuf_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_visbuf_test: %d checks passed\n", g_checks);
    return 0;
}
