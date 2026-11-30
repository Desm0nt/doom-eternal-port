// [ETERNAL route B dl 28.11] Host test + bench of the two per-draw cuts of branch vkn-dl (docs/NATIVE_ROADMAP_2026-11-27.md 2.4 «[dl 28.11]»):
//   DM_VK_NATIVE_SET0FAST   the program set of a draw without re-resolving what did not change (hle_etr_vkn_set0.inc): dynamic blocks at a
//                           new address of the same pool rebased (no lookups), the program's materials kept side by side (a material
//                           switch finds its textures and its set again), the texture words read straight from the block;
//   DM_VK_NATIVE_DIRECTDRAW the draw twins of hle_etr_vkn_wrap.c write their draws straight into our recording (one context lookup a
//                           wrapper call; BindUniformBuffers into the binding table without the NVN cell).
// It is the draw test (etr_vkn_draw_test.c, included whole: fake main image, HLE, mock Vulkan) plus:
//   journal  a phone-like frame (program P: 17 bindings - support, 5 dynamic blocks at new addresses every draw, a storage block from words,
//            6 textures + samplers from the material's words, the bindless pools; 8 materials of ONE program in runs of 2; textures
//            registered again, a material word changed, a pool made between frames) recorded at SET0FAST=0 and 1: the canonical command
//            journal must be the SAME; at =2 every draw's fast set is compared with the full resolve (0 mismatches);
//   wrap     the same through the draw twins (etr_vkn_wrap_draw_b / _ind / _c with the game's NVN cells holding our natives): the journal of
//            DIRECTDRAW=0 and =1 the same, =2 compares 0 mismatches;
//   bench    ns a draw of both (plain build only): SET0FAST 0 / 1 on the phone-like frame, DIRECTDRAW 0 / 1 through the twins.
#define main etr_vkn_draw_test_main
#include "etr_vkn_draw_test.c"
#undef main
#include <time.h>
#include "../hle_etr_vkn_wrap.h"

// ---- the canonical journal (as etr_vkn_drawfast_test.c jr_canon: every command in order, objects by kind + number, sets by content) ----
static uint64_t dl_canon(uint64_t *nev) {
    uint64_t h = 0x243f6a8885a308d3ull; *nev = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = mk_ev_base; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q);
        if (!e || e->op == MK_E_TIMESTAMP || e->op == MK_E_RESET_QP) continue;
        (*nev)++;
        h = mk_jr_mix(h, (uint64_t)e->op); h = mk_jr_mix(h, mk_jr_hnd(MK_H(e->cb)));
        if (e->op == MK_E_BIND_SETS) {
            h = mk_jr_mix(h, e->u[0]); h = mk_jr_mix(h, mk_jr_hnd(e->a[0])); h = mk_jr_mix(h, e->u[1]); h = mk_jr_mix(h, e->u[2]);
            for (uint32_t s = 0; s < e->u[2] && s < 3; s++) {
                mk_obj *so = mk_any(e->a[1 + s]);
                if (!so || so->kind != MK_DSET) { h = mk_jr_mix(h, e->a[1 + s]); continue; }
                for (uint32_t c = 0; c < so->ndw && c < 256; c++) {
                    const mk_dw *x = &so->dw[c];
                    h = mk_jr_mix(h, (uint64_t)x->binding << 32 | x->elem); h = mk_jr_mix(h, (uint64_t)x->type);
                    if (mk_is_buf_desc(x->type)) { h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->buf))); h = mk_jr_mix(h, x->off); h = mk_jr_mix(h, x->range); }
                    else { h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->view))); h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->smp))); h = mk_jr_mix(h, (uint64_t)x->layout); }
                }
            }
            for (uint32_t k = 0; k < e->n; k++) h = mk_jr_mix(h, e->dyn[k]);
            continue;
        }
        for (int i = 0; i < 4; i++) h = mk_jr_mix(h, mk_jr_hnd(e->a[i]));
        for (int i = 0; i < 8; i++) h = mk_jr_mix(h, e->u[i]);
        for (int i = 0; i < 4; i++) h = mk_jr_mix(h, e->off[i]);
        h = mk_jr_mix(h, e->n); h = mk_jr_bytes(h, e->dyn, sizeof e->dyn); h = mk_jr_bytes(h, e->pcx, sizeof e->pcx);
        h = mk_jr_bytes(h, &e->rect, sizeof e->rect); h = mk_jr_bytes(h, &e->vp, sizeof e->vp);
    }
    pthread_mutex_unlock(&mk_mu);
    return h;
}

// ---- program P: the phone's shape of a shading program ----
enum { P_REC = 0x10000, P_JNT = 0x30000, P_R2 = 0x50000, P_FREC = 0x60000, P_MAT = 0x70000, P_STW = 0x7c000, P_SSBO = 0x7d000, NMAT = 8, NPT = 10 };
static uint8_t g_ctrlP[2][0x880], g_progP[0x2c10] __attribute__((aligned(16)));
static tex_t g_pt[NPT];
static void dl_treg(int id, const tex_t *t) { ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, id, t, NULL); }
static void prep_p(void) {   // after setup()
    memset(g_ctrlP[0], 0x6b, sizeof g_ctrlP[0]); memset(g_ctrlP[1], 0x6c, sizeof g_ctrlP[1]);
    const uint32_t in0 = 0;
    const xb vs[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0},        // support
                     {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 4096, 2, 0, ~0u, 0},          // the draw record (new address every draw)
                     {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 4096, 2, 1, ~0u, 0},          // joints (new address every draw)
                     {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 2, ~0u, 0},           // (new address every draw)
                     {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 6u << 16 | 0, ~0u, 0}, // storage block from the words of slot 3
                     {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 3, ~0u, 0}};          // its words' block (fixed)
    spv_with((const uint32_t[][2]){{40, 0}, {41, 1}, {42, 2}, {43, 3}, {44, 4}, {45, 5}}, 6);
    write_bundle(g_ctrlP[0], 0, vs, 6, 0, &in0, 1, g_spv, g_nspv);
    xb fs[11]; memset(fs, 0, sizeof fs);
    fs[0] = (xb){6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0};    // the FS record (new address every draw)
    fs[1] = (xb){7, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 1, ~0u, 0};    // the material block (per material)
    for (int k = 0; k < 6; k++) fs[2 + k] = (xb){8u + (uint32_t)k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 4u << 16 | (uint32_t)k, 4u << 16 | 8, 2u << 20 | 0x80000100u};
    fs[8] = (xb){14, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 2, ~0u, 0};   // (fixed)
    fs[9] = (xb){16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}; fs[10] = (xb){22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0};
    spv_with((const uint32_t[][2]){{50, 6}, {51, 7}, {52, 8}, {53, 9}, {54, 10}, {55, 11}, {56, 12}, {57, 13}, {58, 14}, {59, 16}, {60, 22}}, 11);
    write_bundle(g_ctrlP[1], 4, fs, 11, 0, NULL, 0, g_spv, g_nspv);
    const uint8_t *p[2] = {g_ctrlP[0], g_ctrlP[1]}; set_shaders(g_progP, 2, p); etr_vkn_draw_drain();
    for (int k = 0; k < NPT; k++) { mktex(&g_pt[k], NVN_FORMAT_RGBA8, 16, 16, 700 + (uint64_t)k); dl_treg(10 + k, &g_pt[k]); }   // ids 10..19
    for (uint32_t m = 0; m < NMAT; m++) {   // material m: 6 texture ids + the sampler word
        uint32_t *w = (uint32_t *)(g_mem + P_MAT + 0x100 * m);
        for (uint32_t k = 0; k < 6; k++) w[k] = 10 + (m * 3 + k) % NPT;
        w[8] = 0;
    }
    uint32_t *v = (uint32_t *)(g_mem + P_STW); const uint64_t sa = A(P_SSBO); v[0] = (uint32_t)sa; v[1] = (uint32_t)(sa >> 32); v[2] = 0x400;
}
static void pp_begin(void *cx, int ctx) {
    engine_cache(ctx, &g_tex[ctx], &g_tex[CTX_N], 0x4000); setrt(cx, &g_tex[ctx], &g_tex[CTX_N]); set4(i_vp, cx, 0, 0, 64, 32); set4(i_sc, cx, 0, 0, 64, 32);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(cx, 0, 1, &v0);
    bind_prog(cx, g_progP);
    const NVNbufferRange vs3 = {A(P_STW), 256}, fs2 = {A(0x1300), 256};
    bind_ubos(cx, NVN_SHADER_STAGE_VERTEX, 3, 1, &vs3); bind_ubos(cx, NVN_SHADER_STAGE_FRAGMENT, 2, 1, &fs2);
}
// draw k of a frame: the engine's 64 KiB windows of the record blocks at new addresses, the material of runs of 2
static void pp_draw(void *cx, uint32_t k) {
    const uint32_t m = k / 2 % NMAT;
    const NVNbufferRange vs[3] = {{A(P_REC + 256 * (uint64_t)(k % 256)), 0x10000}, {A(P_JNT + 256 * (uint64_t)(k % 256)), 0x10000}, {A(P_R2 + 256 * (uint64_t)(k % 256)), 0x10000}};
    const NVNbufferRange fs[2] = {{A(P_FREC + 256 * (uint64_t)(k % 255)), 0x10000}, {A(P_MAT + 0x100 * (uint64_t)m), 0x10000}};
    bind_ubos(cx, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(cx, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    draw_el(cx, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
}
static void dl_frame_begin(int slot) { for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); } }
static void dl_frame_end(int slot) {
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

// ---- journal: frames with changes between them; the hash of every frame's commands ----
static void j_set0(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1);
    setup(NULL); prep_p();
    uint64_t hs = 0, nev = 0;
    const char *why = NULL; vkn_pool *p2 = NULL;
    for (int f = 0; f < 6; f++) {
        const int slot = f & 1;
        if (f == 2) dl_treg(12, &g_pt[(f + 5) % NPT]);                                    // a texture registered again at its id
        if (f == 3) ((uint32_t *)(g_mem + P_MAT + 0x100 * 3))[1] = 17;                    // a material word changed in memory
        if (f == 4) { p2 = vkn_pool_create(1 << 16, 4096, VKN_PU_STREAM, 77, &why); CHECK(p2 != NULL); }   // a pool made: the map generation
        if (f == 5) ((uint32_t *)(g_mem + P_STW))[2] = 0x200;                             // the storage size word changed
        dl_frame_begin(slot);
        void *c7 = cbuf(7, slot); pp_begin(c7, 7);
        for (uint32_t k = 0; k < 96; k++) {
            if (f == 1 && k == 40) { const NVNbufferRange r = {A(P_MAT + 0x100 * 5), 0x10000}; bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 1, 1, &r); }
            pp_draw(c7, k + (uint32_t)f * 7);
            if (f == 2 && k == 50) { const NVNbufferRange r = {A((1u << 20) - 0x80), 0x10000}; bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, &r); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }   // near the pool end: a cut range
            if (f == 4 && k == 60) { const NVNbufferRange r = {A(P_REC + 8), 0x10000}; bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 1, &r); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); }   // unaligned: a copy
            if (f == 5 && k == 10) { uint8_t d[16] = {1, 2, 3}; update_ubo(c7, A(P_JNT + 256 * (uint64_t)((k + 1 + 35) % 256)), 0x10000, 0, 16, d); }   // an overlay at the next joints address
        }
        dl_frame_end(slot);
        uint64_t n = 0; const uint64_t h = dl_canon(&n); hs = mk_jr_mix(hs, h); nev += n;
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
    }
    if (p2) vkn_pool_release(p2);
    etr_vkn_draw_census();
    fprintf(stderr, "\nJOURNAL %016llx events %llu\n", (unsigned long long)hs, (unsigned long long)nev);
    printf("CHECKS %d\n", g_checks);
}
// ---- bench: 1500 draws a frame, 60 frames (2 warm) ----
static void b_set0(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1); setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;
    mk_validate_on = 0;
    setup(NULL); prep_p();
    double t = 0; uint64_t n = 0;
    const int BF = getenv("ETR_BF") ? atoi(getenv("ETR_BF")) : 60;
    for (int f = 0; f < BF; f++) {
        const int slot = f & 1;
        dl_frame_begin(slot);
        void *c7 = cbuf(7, slot); pp_begin(c7, 7);
        const double t0 = now_s();
        for (uint32_t k = 0; k < 1500; k++) pp_draw(c7, k);
        if (f >= 2) { t += now_s() - t0; n += 1500; }
        dl_frame_end(slot);
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
        vkn_mprof_frame_end((uint64_t)f + 1);
    }
    etr_vkn_prof_census();
    fprintf(stderr, "BENCH set0 SET0FAST=%s: %.0f ns a draw (bind 2 x blocks, draw; mock Vulkan)\n", getenv("DM_VK_NATIVE_SET0FAST") ? getenv("DM_VK_NATIVE_SET0FAST") : "-", t / (double)n * 1e9);
    etr_vkn_draw_census();
}

// ---- [5.15б 30.11] program X: a real OPAQUE-like pair of the game's bundles (work/shaders-live65k; ETR_XGS_DIR, ETR_XGS_VS / _FS keys):
// VS 0535f97850515c54 (support, uniform slots 0 / 1 / 2 / 10), FS 04b4309c4c9954bb (support, c1, slots 0 / 1 / 2, a storage block from
// words, 6 textures from the words of banks 4 / 5 = slots 1 / 2, the bindless pools). The merge rewrites both (bindless textures in the
// record). Draw k: VS slots 0 / 1 and FS slot 0 at new addresses (256 apart), FS slots 1 / 2 the material's (8 materials, runs of 2),
// VS slot 2 (read at any row) per material, VS slot 10 fixed. 0 = the bundles are absent (skipped).
static uint8_t g_ctrlX[2][0x880], g_progX[0x2c10] __attribute__((aligned(16)));
enum { X_REC = 0x10000, X_R1 = 0x20000, X_R2 = 0x30000, X_FREC = 0x40000, X_MAT = 0x80000, X_FIX = 0xc0000, X_MATSZ = 0x2000 };
static int g_x_ok;
static int x_bundle(const uint8_t *ctrl, const char *key, uint8_t *bnd, uint32_t *nb) {   // the game's .xgs as our bundle of control `ctrl`
    const char *dir = getenv("ETR_XGS_DIR") ? getenv("ETR_XGS_DIR") : "../work/shaders-live65k";
    char p[600]; snprintf(p, sizeof p, "%s/%s.xgs", dir, key);
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f);
    uint8_t *b = malloc((size_t)n); if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return -1; } fclose(f);
    uint32_t h[8]; memcpy(h, b, 32); *nb = h[3] < 64 ? h[3] : 64;
    for (uint32_t i = 0; i < *nb; i++) {   // (the mock's textures are 2D: a sampled texture of another shape is declared 2D here)
        xb x; memcpy(&x, b + 32 + 32ull * i, 32);
        if (x.source == 9 && (x.flags >> 31) && ((x.flags >> 8) & 7) != 1) { x.flags = (x.flags & ~0x1700u) | 0x100u; memcpy(b + 32 + 32ull * i, &x, 32); }
    }
    memcpy(bnd, b + 32, 32ull * *nb);
    char k[17]; xbg_shader_control_key(ctrl, k); snprintf(p, sizeof p, "%s/%s.xgs", g_dir, k);
    FILE *o = fopen(p, "wb"); if (!o) { free(b); return -1; } fwrite(b, 1, (size_t)n, o); fclose(o); free(b);
    return 0;
}
static void prep_x(void) {   // after setup() (and the REC1 / merge test switches)
    memset(g_ctrlX[0], 0x7b, sizeof g_ctrlX[0]); memset(g_ctrlX[1], 0x7c, sizeof g_ctrlX[1]);
    static xb vb[64], fb[64]; uint32_t nv = 0, nf = 0;
    g_x_ok = !x_bundle(g_ctrlX[0], getenv("ETR_XGS_VS") ? getenv("ETR_XGS_VS") : "0535f97850515c54", (uint8_t *)vb, &nv) &&
             !x_bundle(g_ctrlX[1], getenv("ETR_XGS_FS") ? getenv("ETR_XGS_FS") : "04b4309c4c9954bb", (uint8_t *)fb, &nf);
    if (!g_x_ok) return;
    const uint8_t *p[2] = {g_ctrlX[0], g_ctrlX[1]}; set_shaders(g_progX, 2, p); etr_vkn_draw_drain();
    for (int k = 0; k < NPT; k++) { mktex(&g_pt[k], NVN_FORMAT_RGBA8, 16, 16, 700 + (uint64_t)k); dl_treg(10 + k, &g_pt[k]); }   // ids 10..19
    static uint8_t so[64]; samp_builder_t sbd; memset(&sbd, 0, sizeof sbd);   // sampler id 1 (the words name it)
    sbd.p.minf = 1; sbd.p.magf = 1; sbd.p.ws = sbd.p.wt = sbd.p.wr = 7; sbd.p.lod_min = -1000.0f; sbd.p.lod_max = 1000.0f; sbd.p.aniso = 1.0f;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so, &sbd) == 1); ((void (*)(const void *, int, const void *))i_sreg)(g_spool, 1, so);
    for (uint32_t m = 0; m < NMAT; m++)   // material m: its texture words in its blocks of banks 4 / 5 (FS slots 1 / 2)
        for (uint32_t i = 0, t = 0; i < nf; i++) {
            const xb *x = &fb[i]; if (x->source != 9) continue;
            const uint32_t bank = x->slot >> 16, word = x->slot & 0xffff; if (bank < 4 || bank > 5 || word >= X_MATSZ / 4) continue;
            ((uint32_t *)(g_mem + X_MAT + (bank - 4) * NMAT * X_MATSZ + m * X_MATSZ))[word] = 10 + (m * 3 + t++) % NPT;
            const uint32_t sb = x->sampler_slot >> 16, sw = x->sampler_slot & 0xffff;
            if (x->sampler_slot != ~0u && sb >= 4 && sb <= 5 && sw < X_MATSZ / 4) ((uint32_t *)(g_mem + X_MAT + (sb - 4) * NMAT * X_MATSZ + m * X_MATSZ))[sw] = 1;
        }
}
static void px_begin(void *cx, int ctx) {
    engine_cache(ctx, &g_tex[ctx], &g_tex[CTX_N], 0x4000); setrt(cx, &g_tex[ctx], &g_tex[CTX_N]); set4(i_vp, cx, 0, 0, 64, 32); set4(i_sc, cx, 0, 0, 64, 32);
    const NVNbufferRange v0[4] = {{A(0x2000), 64 * 16}, {A(0x2000), 64 * 16}, {A(0x2000), 64 * 16}, {A(0x2000), 64 * 16}}; bind_vbs(cx, 0, 4, v0);
    bind_prog(cx, g_progX);
    bind_ubo(cx, NVN_SHADER_STAGE_VERTEX, 10, A(X_FIX), 0x1000);
}
static int g_px_tail;   // [5.15б] the per-draw blocks in the last 64 KB of the pool (the engine's 64 KB ranges cut at the pool's end: 5.15's window had no room there)
static void px_draw(void *cx, uint32_t k) {
    const uint32_t m = k / 2 % NMAT; const uint64_t o = 256 * (uint64_t)(k % 240);
    const uint64_t r0 = g_px_tail ? 0xf0000 : X_REC, r1 = g_px_tail ? 0xf0000 : X_R1, f0 = g_px_tail ? 0xf0000 : X_FREC;
    const NVNbufferRange vs[3] = {{A(r0 + o), 0x10000}, {A(r1 + o), 0x10000}, {A(X_R2 + 0x1000 * (uint64_t)m), 0x10000}};   // (slot 2 is read at any row: per material, as the phone's joints-free draws)
    const NVNbufferRange fs[3] = {{A(f0 + o), 0x10000}, {A(X_MAT + m * X_MATSZ), 0x10000}, {A(X_MAT + NMAT * X_MATSZ + m * X_MATSZ), 0x10000}};
    bind_ubos(cx, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(cx, NVN_SHADER_STAGE_FRAGMENT, 0, 3, fs);
    draw_el(cx, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
}

// ---- [5.15б 30.11] the same frame through the record (DM_VK_NATIVE_REC1 = ETR_R1 env, 0 / 1 / 2) on context 7 (OPAQUE: an own-loop pass);
// ETR_PX=1: program X (above) instead of P ----
static void b_rec1(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1); setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;
    setenv("DM_VK_NATIVE_SORT", "0", 1);
    mk_validate_on = getenv("ETR_VAL") ? 1 : 0;
    setup(NULL);
    const int m = getenv("ETR_R1") ? atoi(getenv("ETR_R1")) : 1;
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32); etr_vkn_rec1_test_set(m);   // (before the program is built)
    const int px = getenv("ETR_PX") ? atoi(getenv("ETR_PX")) : 0;
    g_px_tail = px == 2;
    if (px) { prep_x(); if (!g_x_ok) { fprintf(stderr, "BENCH rec1: program X's bundles absent - skipped\n"); return; } } else prep_p();
    double t = 0; uint64_t n = 0;
    const int BF = getenv("ETR_BF") ? atoi(getenv("ETR_BF")) : 60, ND = getenv("ETR_ND") ? atoi(getenv("ETR_ND")) : 1500;
    for (int f = 0; f < BF; f++) {
        const int slot = f & 1;
        dl_frame_begin(slot);
        void *c7 = cbuf(7, slot); if (px) px_begin(c7, 7); else pp_begin(c7, 7);
        const double t0 = now_s();
        for (uint32_t k = 0; k < (uint32_t)ND; k++) { if (px) px_draw(c7, k); else pp_draw(c7, k); }
        if (f >= 2) { t += now_s() - t0; n += (uint64_t)ND; }
        dl_frame_end(slot);
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
        vkn_mprof_frame_end((uint64_t)f + 1);
    }
    etr_vkn_prof_census();
    fprintf(stderr, "BENCH rec1 REC1=%d SET0FAST=%s: %.0f ns a draw (record draws %llu, window set binds %llu, old path %llu; mock Vulkan)\n", m,
            getenv("DM_VK_NATIVE_SET0FAST") ? getenv("DM_VK_NATIVE_SET0FAST") : "-", t / (double)n * 1e9, (unsigned long long)etr_vkn_rec1_stat("draws"),
            (unsigned long long)(m == 2 ? etr_vkn_rec1_stat("shbinds") : etr_vkn_rec1_stat("binds")), (unsigned long long)etr_vkn_rec1_stat("old"));
    etr_vkn_rec1_census();
    etr_vkn_draw_census();
    CHECK_EQ(etr_vkn_rec1_stat("bad"), 0);
    if (mk_validate_on) { CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0); }
}

// ---- [DIRECTDRAW] the draw twins of hle_etr_vkn_wrap.c on this stack: the game's NVN cells hold our natives ----
void etr_vkn_wrap_test_mode(uint8_t *base, int mode);
void etr_vkn_wrap_draw_b(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7);
void etr_vkn_wrap_draw_c(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint32_t base);
void etr_vkn_wrap_draw_ind(void *st, const void *rec, const void *P, const void *par, int32_t n, const void *geo, uint64_t x7, uint64_t ind, uint32_t off, uint64_t ib);

void *etr_vkn_ops_native_fn(const char *name);
enum { W_UBU = 0x76afff0, W_VBS = 0x76afdb8, W_UBOS = 0x76afdc8, W_DRAW = 0x76afe60, W_DRAWI = 0x76afe88, W_POOLTAB = 0x78e4518 };
static uint64_t g_fpool[4];
static uint8_t g_wP[0x100], g_wpar[16], g_wgeo[2][0x148];
static void tw_setup(void) {   // after setup() + prep_p()
    *(void **)(B + W_UBU) = etr_vkn_draw_native_fn("nvnCommandBufferUpdateUniformBuffer"); *(void **)(B + W_VBS) = etr_vkn_draw_native_fn("nvnCommandBufferBindVertexBuffers");
    *(void **)(B + W_DRAW) = etr_vkn_draw_native_fn("nvnCommandBufferDrawElements"); *(void **)(B + W_DRAWI) = etr_vkn_draw_native_fn("nvnCommandBufferDrawElementsIndirect");
    *(void **)(B + W_UBOS) = etr_vkn_ops_native_fn("nvnCommandBufferBindUniformBuffers");
    CHECK(*(void **)(B + W_UBU) && *(void **)(B + W_UBOS));
    g_fpool[1] = (uint64_t)(uintptr_t)g_mem; *(uint64_t *)(B + W_POOLTAB + 8) = (uint64_t)(uintptr_t)g_fpool;   // pool 1: g_mem
    memset(g_wP, 0, sizeof g_wP); *(uint32_t *)(g_wP + 0xa4) = 1; *(int32_t *)(g_wP + 0x98) = NVN_INDEX_TYPE_UNSIGNED_SHORT; *(int32_t *)(g_wP + 0x9c) = NVN_DRAW_PRIMITIVE_TRIANGLES;
    for (int k = 0; k < 16; k++) g_wpar[k] = (uint8_t)(0x30 + k);
    for (int q = 0; q < 2; q++) {
        uint8_t *g = g_wgeo[q]; memset(g, 0, 0x148);
        *(uint16_t *)(g + 0x3c) = 1; *(uint32_t *)(g + 0x30) = 0x2000 + 0x400 * (uint32_t)q; *(int32_t *)(g + 0xc8) = 64;
        *(uint16_t *)(g + 0x84) = 1; *(uint32_t *)(g + 0x78) = 0x3000; *(uint32_t *)(g + 0xc4) = 6;
    }
    etr_vkn_wrap_test_mode(B, 1);
}
static void tw_begin(void *cx, int ctx) {   // the engine's state block of the context: ctx+0x110 (cb at +0x5b8)
    pp_begin(cx, ctx);
    uint8_t *st = g_ctx[ctx] + 0x110;
    *(uint64_t *)(st + 0x5b8) = (uint64_t)(uintptr_t)cx;
    *(int32_t *)(st + 0x5a8) = -1; *(int32_t *)(st + 0x5ac) = -1;
    *(uint64_t *)(st + 0x328) = A(P_R2); *(uint64_t *)(st + 0x330) = 0x10000;   // VS slot 2 (fixed: the joints word of 0x5a8 is -1)
    *(uint64_t *)(st + 0x388) = A(0x1800); *(uint64_t *)(st + 0x390) = 256;   // the 16-byte block
    st[0x6d] = 1;   // fragment blocks
}
// draw k: the surface record's blocks 0 (a: the draw record, new every draw) / 1 (b: the material, runs of 2); W_Draw_B, every 9th W_DrawInd, every 13th W_Draw_C
static void tw_draw(void *cx, int ctx, uint32_t k) {
    uint8_t *st = g_ctx[ctx] + 0x110;
    uint8_t rec[12] = {0};   // (its words 0: the twin keeps the blocks the loop wrote - here written as the loop's record would: 64 KiB windows)
    const uint64_t ra = A(P_REC + 256 * (uint64_t)(k % 256)), rb = A(P_MAT + 0x100 * (uint64_t)(k / 2 % NMAT));
    *(uint64_t *)(st + 0x308) = ra; *(uint64_t *)(st + 0x310) = 0x10000; *(uint64_t *)(st + 0x318) = rb; *(uint64_t *)(st + 0x320) = 0x10000;
    *(uint64_t *)(st + 0x3e8) = ra; *(uint64_t *)(st + 0x3f0) = 0x10000; *(uint64_t *)(st + 0x3f8) = rb; *(uint64_t *)(st + 0x400) = 0x10000;
    const int n = k % 7 == 3 ? 2 : 1;
    if (k % 9 == 4) etr_vkn_wrap_draw_ind(st, rec, g_wP, g_wpar, n, g_wgeo[0], 0, A(0x3100), 0, A(0x3000));
    else if (k % 13 == 6) etr_vkn_wrap_draw_c(st, rec, g_wP, g_wpar, n, g_wgeo[0], 0, k);
    else etr_vkn_wrap_draw_b(st, rec, g_wP, g_wpar, n, g_wgeo[0], 0);
    (void)cx;
}
static void tw_census(void) {
    uint64_t s[64]; memset(s, 0, sizeof s); etr_vkn_wrap_stats(s);
    fprintf(stderr, "\nTWSTATS draws %llu fused %llu table %llu ddraw %llu dubos %llu ddcmp %llu ddbad %llu\n", (unsigned long long)s[ETR_WRC_DRAWS], (unsigned long long)s[ETR_WRC_FUSED],
           (unsigned long long)s[ETR_WRC_TABLE], (unsigned long long)s[ETR_WRC_DDRAW], (unsigned long long)s[ETR_WRC_DUBOS], (unsigned long long)s[ETR_WRC_DDCMP], (unsigned long long)s[ETR_WRC_DDBAD]);
}
static void j_twin(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1);
    setup(NULL); prep_p(); tw_setup();
    const uint32_t indirect[5] = {6, 1, 0, 0, 0}; memcpy(g_mem + 0x3100, indirect, 20);
    uint64_t hs = 0, nev = 0;
    for (int f = 0; f < 4; f++) {
        const int slot = f & 1;
        dl_frame_begin(slot);
        void *c7 = cbuf(7, slot); tw_begin(c7, 7);
        for (uint32_t k = 0; k < 80; k++) tw_draw(c7, 7, k + (uint32_t)f * 5);
        void *c5 = cbuf(5, slot); tw_begin(c5, 5);   // a second context in the same frame
        for (uint32_t k = 0; k < 20; k++) tw_draw(c5, 5, k);
        dl_frame_end(slot);
        uint64_t n = 0; const uint64_t h = dl_canon(&n); hs = mk_jr_mix(hs, h); nev += n;
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
    }
    tw_census();
    fprintf(stderr, "\nJOURNAL %016llx events %llu\n", (unsigned long long)hs, (unsigned long long)nev);
    printf("CHECKS %d\n", g_checks);
}
static void b_twin(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1); setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;
    mk_validate_on = 0;
    setup(NULL); prep_p(); tw_setup();
    const uint32_t indirect[5] = {6, 1, 0, 0, 0}; memcpy(g_mem + 0x3100, indirect, 20);
    const int BF = getenv("ETR_BF") ? atoi(getenv("ETR_BF")) : 60;
    double t = 0; uint64_t n = 0;
    for (int f = 0; f < BF; f++) {
        const int slot = f & 1;
        dl_frame_begin(slot);
        const int tc = getenv("ETR_TWCTX") ? atoi(getenv("ETR_TWCTX")) : 7;   // (12: the last of the 13 - the longest lookup of a buffer)
        void *c7 = cbuf(tc, slot); tw_begin(c7, tc);
        const double t0 = now_s();
        for (uint32_t k = 0; k < 1500; k++) tw_draw(c7, tc, k);
        if (f >= 2) { t += now_s() - t0; n += 1500 + 1500 / 7; }   // (every 7th wrapper call draws two)
        dl_frame_end(slot);
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);
        vkn_mprof_frame_end((uint64_t)f + 1);
    }
    etr_vkn_prof_census();
    fprintf(stderr, "BENCH twin DIRECTDRAW=%s SET0FAST=%s: %.0f ns a draw (the twins W_Draw_B / C / Ind with their cache writes, BindUniformBuffers, the draw; mock Vulkan)\n",
            getenv("DM_VK_NATIVE_DIRECTDRAW") ? getenv("DM_VK_NATIVE_DIRECTDRAW") : "-", getenv("DM_VK_NATIVE_SET0FAST") ? getenv("DM_VK_NATIVE_SET0FAST") : "-", t / (double)n * 1e9);
    tw_census();
}

#ifndef ETR_DL_NO_MAIN   // [5.1b 30.11] etr_vkn_ceil_test.c includes this file for its twin helpers (it has its own main)
static void line_of(const char *out, const char *key, char *l, size_t n) {
    const char *b = strstr(out, key); snprintf(l, n, "%s", "?");
    if (b) { snprintf(l, n, "%.*s", (int)n - 1, b); char *e = strchr(l, '\n'); if (e) *e = 0; }
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 21];
    const char *only = getenv("ETR_ONLY");
    if (getenv("ETR_DIRECT")) { setvbuf(stderr, NULL, _IONBF, 0); if (!strcmp(getenv("ETR_DIRECT"), "twin")) b_twin(); else if (!strcmp(getenv("ETR_DIRECT"), "rec1")) b_rec1(); else b_set0(); return g_fails; }   // (no fork: gprof / timing)
    if (!only || !strcmp(only, "set0")) {
        char j[3][80];
        for (int m = 0; m <= 2; m++) {
            char v[2] = {(char)('0' + m), 0}; setenv("DM_VK_NATIVE_SET0FAST", v, 1); setenv("DM_VK_NATIVE_DRAWFAST", m == 2 ? "2" : "1", 1);
            CHECK(run(j_set0, "j_set0", out, sizeof out) == 0);
            line_of(out, "JOURNAL ", j[m], sizeof j[m]);
            char l[900]; line_of(out, "[vkn] drawfast [3.14]", l, sizeof l);
            printf("set0 SET0FAST=%d: %s\n  %s\n", m, j[m], l);
            line_of(out, "[vkn] set0 [dl] DM_VK_NATIVE_SET0FAST=", l, sizeof l); printf("  %s\n", l);
            if (m == 2) { CHECK(strstr(out, "mismatches 0, lookups") != NULL); CHECK(strstr(out, "set0 [dl] verify") == NULL); CHECK(strstr(out, "rebases compared 0,") == NULL); CHECK(strstr(out, "mismatches 0") != NULL); }
            if (m >= 1) CHECK(strstr(out, "dynamic blocks rebased 0 ") == NULL);
        }
        CHECK(!strcmp(j[0], j[1]));
        printf("journal set0: =0 and =1 %s\n", strcmp(j[0], j[1]) ? "DIFFERENT" : "same");
        unsetenv("DM_VK_NATIVE_DRAWFAST");
    }
    // [5.15б 30.11] the window of the record (program X: the game's bundles; skipped without them): the per-draw blocks in the last 64 KB
    // of their pool (their ranges cut there) - REC1_WIN=0 (5.15) binds the window set at every draw ("the set's other descriptors": the
    // delta block's range), =1 (the pool's window, the base below the block) only where the material's block read at any row moves; the
    // validator clean; =2 decodes every record (bases included) with 0 mismatches; the full program sets not made at =1
    if (!only || !strcmp(only, "rec1")) {
        static const struct { const char *win, *r1; } k_rc[3] = {{"0", "1"}, {"1", "1"}, {"1", "2"}};
        unsigned long long bd[3] = {0, 0, 0}, nd[3] = {0, 0, 0}, ob[3] = {0, 0, 0}; int have = 1;
        for (int q = 0; q < 3 && have; q++) {
            setenv("DM_VK_NATIVE_REC1_WIN", k_rc[q].win, 1); setenv("ETR_R1", k_rc[q].r1, 1); setenv("ETR_PX", "2", 1); setenv("ETR_VAL", "1", 1);
            setenv("ETR_BF", "4", 1); setenv("ETR_ND", "240", 1); setenv("DM_VK_NATIVE_SET0FAST", "1", 1);
            CHECK(run(b_rec1, "b_rec1", out, sizeof out) == 0);
            if (strstr(out, "bundles absent")) { printf("rec1: program X's bundles absent - skipped\n"); have = 0; break; }
            char l[400], w[1200]; line_of(out, "BENCH rec1", l, sizeof l); line_of(out, "[vkn] rec1 window [5.15б]/10s", w, sizeof w);
            CHECK(sscanf(strstr(l, "record draws") ? strstr(l, "record draws") : "", "record draws %llu, window set binds %llu, old path %llu", &nd[q], &bd[q], &ob[q]) == 3);
            printf("rec1 WIN=%s REC1=%s: %s\n  %.400s\n", k_rc[q].win, k_rc[q].r1, l, w);
            CHECK(strstr(out, "MISMATCHES 0") != NULL); CHECK(strstr(out, "rec1 verify") == NULL);
            if (q == 1) CHECK(strstr(out, "full program sets not made (the record binds the window set) 0.0 a frame") == NULL);
        }
        if (have) {
            CHECK_EQ(nd[0], 4 * 240ull); CHECK_EQ(nd[1], 4 * 240ull); CHECK_EQ(ob[0] + ob[1] + ob[2], 0);
            CHECK(bd[0] >= nd[0] - 8);          // 5.15: every draw (the range of the block cut at its pool's end)
            CHECK(bd[1] * 2 <= nd[1] + 8);      // the pool's window: only the material changes (runs of 2) bind
            CHECK_EQ(bd[2], bd[1]);             // =2: the binds =1 makes
        }
        unsetenv("DM_VK_NATIVE_REC1_WIN"); unsetenv("ETR_R1"); unsetenv("ETR_PX"); unsetenv("ETR_VAL"); unsetenv("ETR_BF"); unsetenv("ETR_ND");
    }
    // [5.15г 30.11] DM_VK_NATIVE_REC1_S0 (program X, 8 materials of 6 textures): =1 takes the record draws' textures from the texture cache
    // (resolved once per binding and handle) and the heap answers from their cache; =2 compares every cache answer with the full resolve -
    // 0 mismatches; the record draws, window binds and old-path draws are those of =0; the validator clean
    if (!only || !strcmp(only, "rec1s0")) {
        unsigned long long nd[3] = {0, 0, 0}, bd[3] = {0, 0, 0}, ob[3] = {0, 0, 0}, th[3] = {0, 0, 0}, tc[3] = {0, 0, 0}, tm[3] = {0, 0, 0}; int have = 1;
        for (int q = 0; q < 3 && have; q++) {
            char v[2] = {(char)('0' + q), 0}; setenv("DM_VK_NATIVE_REC1_S0", v, 1);
            setenv("ETR_R1", "1", 1); setenv("ETR_PX", "1", 1); setenv("ETR_VAL", "1", 1); setenv("ETR_BF", "4", 1); setenv("ETR_ND", "240", 1); setenv("DM_VK_NATIVE_SET0FAST", "1", 1);
            CHECK(run(b_rec1, "b_rec1", out, sizeof out) == 0);
            if (strstr(out, "bundles absent")) { printf("rec1s0: program X's bundles absent - skipped\n"); have = 0; break; }
            char l[400], w[1600]; line_of(out, "BENCH rec1", l, sizeof l); line_of(out, "[vkn] set0 [dl] DM_VK_NATIVE_SET0FAST", w, sizeof w);
            CHECK(sscanf(strstr(l, "record draws") ? strstr(l, "record draws") : "", "record draws %llu, window set binds %llu, old path %llu", &nd[q], &bd[q], &ob[q]) == 3);
            const char *z = strstr(w, "from the texture cache"); CHECK(z && sscanf(z, "from the texture cache %llu", &th[q]) == 1);
            z = strstr(w, "textures compared"); CHECK(z && sscanf(z, "textures compared %llu, MISMATCHES %llu", &tc[q], &tm[q]) == 2);
            CHECK(strstr(w, "kept heap answers wrong 0") != NULL); CHECK(strstr(out, "rec1 set0 [5.15г] verify") == NULL);
            printf("rec1s0 REC1_S0=%d: %s\n  %.300s\n", q, l, strstr(w, "[5.15г]") ? strstr(w, "[5.15г]") : w);
        }
        if (have) {
            CHECK_EQ(nd[0], 4 * 240ull); CHECK_EQ(nd[1], nd[0]); CHECK_EQ(nd[2], nd[0]); CHECK_EQ(ob[0] + ob[1] + ob[2], 0);
            CHECK_EQ(bd[1], bd[0]); CHECK_EQ(bd[2], bd[0]);
            CHECK_EQ(th[0], 0); CHECK(th[1] > 0); CHECK_EQ(tc[2], th[2]); CHECK(tc[2] > 0); CHECK_EQ(tm[2], 0);
        }
        unsetenv("DM_VK_NATIVE_REC1_S0"); unsetenv("ETR_R1"); unsetenv("ETR_PX"); unsetenv("ETR_VAL"); unsetenv("ETR_BF"); unsetenv("ETR_ND");
    }
    if (!only || !strcmp(only, "twin")) {
        char j[3][80];
        for (int m = 0; m <= 2; m++) {
            char v[2] = {(char)('0' + m), 0}; setenv("DM_VK_NATIVE_DIRECTDRAW", v, 1);
            CHECK(run(j_twin, "j_twin", out, sizeof out) == 0);
            line_of(out, "JOURNAL ", j[m], sizeof j[m]);
            char l[300]; line_of(out, "TWSTATS", l, sizeof l);
            printf("twin DIRECTDRAW=%d: %s\n  %s\n", m, j[m], l);
            unsigned long long dr = 0, fu = 0, tb = 0, dd = 0, du = 0, dc = 0, db = 0;
            CHECK(sscanf(l, "TWSTATS draws %llu fused %llu table %llu ddraw %llu dubos %llu ddcmp %llu ddbad %llu", &dr, &fu, &tb, &dd, &du, &dc, &db) == 7);
            CHECK(dr > 0 && fu == dr && db == 0);
            if (m == 0) CHECK(dd == 0 && tb > 0);
            if (m >= 1) CHECK(dd == dr && du > 0 && tb == 0 && (m == 2 ? dc == du + dd : dc == 0));
        }
        CHECK(!strcmp(j[0], j[1])); CHECK(!strcmp(j[0], j[2]));
        printf("journal twin: =0 / =1 / =2 %s\n", strcmp(j[0], j[1]) || strcmp(j[0], j[2]) ? "DIFFERENT" : "same");
        unsetenv("DM_VK_NATIVE_DIRECTDRAW");
    }
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    const int bench = 0;
#else
    const int bench = !getenv("ETR_NO_BENCH");
#endif
    if (bench && (!only || !strcmp(only, "bench"))) for (int m = 0; m <= 1; m++) {
        char v[2] = {(char)('0' + m), 0}; setenv("DM_VK_NATIVE_SET0FAST", v, 1);
        CHECK(run(b_set0, "b_set0", out, sizeof out) == 0);
        char l1[200], l2[600], l3[900]; line_of(out, "BENCH ", l1, sizeof l1); line_of(out, "draw by part", l2, sizeof l2); line_of(out, "[vkn] drawfast [3.14]", l3, sizeof l3);
        printf("%s\n  %s\n  %.400s\n", l1, l2, l3);
    }
    if (bench && (!only || !strcmp(only, "bench"))) for (int m = 0; m <= 1; m++) {
        char v[2] = {(char)('0' + m), 0}; setenv("DM_VK_NATIVE_DIRECTDRAW", v, 1); setenv("DM_VK_NATIVE_SET0FAST", "1", 1);
        CHECK(run(b_twin, "b_twin", out, sizeof out) == 0);
        char l1[300], l2[600], l3[300]; line_of(out, "BENCH ", l1, sizeof l1); line_of(out, "draw by part", l2, sizeof l2); line_of(out, "TWSTATS", l3, sizeof l3);
        printf("%s\n  %s\n  %s\n", l1, l2, l3);
    }
    (void)etr_vkn_draw_test_main;
    if (g_fails) { printf("etr_vkn_dl_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_dl_test: %d checks passed\n", g_checks);
    return 0;
}
#endif
