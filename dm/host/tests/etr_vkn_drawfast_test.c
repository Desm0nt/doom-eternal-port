// [ETERNAL route B 3.14 26.11] Host test of the draw's CPU-cost package (docs/NATIVE_PLAN_2026-11-25.md row 3.14; dm/host/hle_etr_vkn_draw.c
// header "[3.14 26.11]"): the memo of the program sets by content, the per-context lookup cache (hle_etr_vkn_pool.c etr_vkn_lk), the
// per-thread texture-view answers (hle_etr_vkn_tex.c), the per-thread pool readers (vkn_pool.c), DM_VK_NATIVE_DRAWFAST 0 / 1 / 2. It is
// the draw test (etr_vkn_draw_test.c, included whole: the same fake main image, HLE, mock Vulkan with its validator) plus:
//   journal   the scenarios of the draw test (draw, pc16, pc16 + sort, sort, "в" visibility, copies, reused buffers) and the memo scenario below,
//             each recorded with DRAWFAST=0 and with DRAWFAST=1: the canonical command journal (every command of every buffer in order,
//             objects by kind + number, a bound set by what it holds, dynamic offsets) must be the SAME;
//   verify    the same scenarios at DRAWFAST=2: every draw's memo result against today's full resolve, every cached lookup against the
//             uncached one - 0 mismatches, comparisons made;
//   memo      an engine-like program M (support, per-draw record at a new address every draw, a storage block from uniform words, four
//             textures + a sampler from uniform words, the bindless pools): the set reused across draws (only dynamic offsets move); a texture
//             registered again at its id, a texture word changed in memory, the storage size word changed, a pool made / released (the lookup
//             map's generation), a new recording: each seen by the next draw (its set names the new view / range); [3.14б] an id no binding reads
//             registered: the textures are not resolved again (DM_VK_NATIVE_MEMO_TEXID=0: they are);
//   stress    3 recording threads (contexts 5 / 6 / 7, program M, 400 draws a frame, 6 frames) while a 4th thread registers textures at
//             other ids and makes / releases pools all the time: at DRAWFAST=2 no mismatch (TSan build included);
//   lkbench   [3.14б] the lookup micro-benchmark of С11's layout (81 physical pools / 620 MB on arenas, 4 virtual ranges, 4000 meshes): ns a
//             draw and lookups / misses a draw for DM_VK_NATIVE_LKRUN=0 (the 1 MB walk) and 1 (the run tables); =2: 0 mismatches with the map changed;
//   bench     the host micro-benchmark: one context, 1500 draws a frame (four materials of program M in runs of 3), 60 frames, DRAWFAST=0 against 1: ns a draw on the
//             recording thread and the draw parts of DM_VK_NATIVE_PROF=3 (the mock's vkCmd* costs are inside "vb/ib", "vkCmdDraw" etc.).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#define main etr_vkn_draw_test_main
#include "etr_vkn_draw_test.c"
#undef main
#include "../hle_etr_vkn_pool.h"
#include "../hle_etr_vkn_tex.h"
#include <stdatomic.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>
int etr_vkn_drawfast(void);   // hle_etr_vkn_draw.c

// ---- the canonical journal of everything recorded so far (single-threaded scenarios: the log order is the recording order) ----
static uint64_t jr_canon(uint64_t *nev) {
    uint64_t h = 0x243f6a8885a308d3ull; *nev = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t q = mk_ev_base; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q);
        if (!e || e->op == MK_E_TIMESTAMP || e->op == MK_E_RESET_QP) continue;
        (*nev)++;
        if (getenv("ETR_JR_DUMP")) fprintf(stderr, "EV %s cb %llx a %llx %llx %llx %llx u %x %x %x %x %x off %llx n %u dyn %x %x %x %x\n", mk_ev_name[e->op], (unsigned long long)mk_jr_hnd(MK_H(e->cb)),
                                           (unsigned long long)mk_jr_hnd(e->a[0]), (unsigned long long)mk_jr_hnd(e->a[1]), (unsigned long long)mk_jr_hnd(e->a[2]), (unsigned long long)mk_jr_hnd(e->a[3]),
                                           e->u[0], e->u[1], e->u[2], e->u[3], e->u[4], (unsigned long long)e->off[0], e->n, e->dyn[0], e->dyn[1], e->dyn[2], e->dyn[3]);
        if (getenv("ETR_JR_DUMP")) { fprintf(stderr, "PCX %x %x %x %x %x %x %x %x", e->pcx[0], e->pcx[1], e->pcx[2], e->pcx[3], e->pcx[4], e->pcx[5], e->pcx[6], e->pcx[7]); mk_obj *so = e->op == MK_E_BIND_SETS ? mk_any(e->a[1]) : NULL; if (so && so->kind == MK_DSET) for (uint32_t c = 0; c < so->ndw; c++) fprintf(stderr, " [%u %llx %llx %llx %llx]", so->dw[c].binding, (unsigned long long)mk_jr_hnd(MK_H(so->dw[c].buf)), (unsigned long long)so->dw[c].off, (unsigned long long)so->dw[c].range, (unsigned long long)mk_jr_hnd(MK_H(so->dw[c].view))); fprintf(stderr, "\n"); }
        h = mk_jr_mix(h, (uint64_t)e->op); h = mk_jr_mix(h, mk_jr_hnd(MK_H(e->cb)));
        if (e->op == MK_E_BIND_SETS) {
            h = mk_jr_mix(h, e->u[0]); h = mk_jr_mix(h, mk_jr_hnd(e->a[0])); h = mk_jr_mix(h, e->u[1]); h = mk_jr_mix(h, e->u[2]);
            for (uint32_t s = 0; s < e->u[2] && s < 3; s++) {
                mk_obj *so = mk_any(e->a[1 + s]);
                if (!so || so->kind != MK_DSET) { h = mk_jr_mix(h, e->a[1 + s]); continue; }
                for (uint32_t c = 0; c < so->ndw && c < 256; c++) {   // (in write order: both modes write a set the same way)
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
static void jr_print(void) { uint64_t n = 0; const uint64_t h = jr_canon(&n); fprintf(stderr, "\nJR %016llx %llu\n", (unsigned long long)h, (unsigned long long)n); }
static void v_print(void) {
    uint64_t lh, lm, lf, ls, lc, lv; etr_vkn_lk_stats(&lh, &lm, &lf, &ls, &lc, &lv);
    fprintf(stderr, "\nVFY sets %llu mis %llu lookups %llu mis %llu\n", (unsigned long long)etr_vkn_draw_stat("v_cmp"), (unsigned long long)etr_vkn_draw_stat("v_mis"),
            (unsigned long long)lc, (unsigned long long)lv);
}

// ---- program M (engine-like) ----
static uint8_t g_progM[0x2c10] __attribute__((aligned(16))), g_progMx[3][0x2c10] __attribute__((aligned(16)));   // (Mx: three more program objects of the same bundles: the bench's other materials)
static tex_t g_mt[8];   // textures for ids 4.. 9 and the "registered again" one
enum { M_FS0 = 0x1000, M_VS1 = 0x5000, M_SSBO = 0x6000, M_REC = 0x8000 };
static uint8_t g_ctrlM[0x880];
static void treg(int id, const tex_t *t) { ((void (*)(const void *, int, const void *, const void *))i_treg)(g_tpool, id, t, NULL); }
// (the control blocks: VS under g_ctrl[6], FS under g_ctrlM; write_bundle takes the block it keys by)
static void bundles_m(void) {
    memset(g_ctrlM, 0x5a, sizeof g_ctrlM);
    const uint32_t in0 = 0;
    const xb vs[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 1392, 1, ~0u, ~0u, 0}, {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0},
                     {7, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 1, ~0u, 0}, {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, 11, 4u << 16 | 0, ~0u, 0},
                     {9, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 2, ~0u, 0}};
    spv_with((const uint32_t[][2]){{40, 0}, {41, 6}, {42, 7}, {43, 8}, {44, 9}}, 5);
    write_bundle(g_ctrl[6], 0, vs, 5, 0, &in0, 1, g_spv, g_nspv);
    xb fs[7]; memset(fs, 0, sizeof fs);
    fs[0] = (xb){4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 256, 2, 0, ~0u, 0};
    for (int k = 0; k < 4; k++) fs[1 + k] = (xb){10u + (uint32_t)k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, 9, 3u << 16 | (uint32_t)k, 3u << 16 | 8, 2u << 20 | 0x80000100u};
    fs[5] = (xb){16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64, 0, 12, 0, ~0u, 0x80000100u}; fs[6] = (xb){22, VK_DESCRIPTOR_TYPE_SAMPLER, 64, 0, 13, 0, ~0u, 0};
    spv_with((const uint32_t[][2]){{50, 4}, {51, 10}, {52, 11}, {53, 12}, {54, 13}, {55, 16}, {56, 22}}, 7);
    write_bundle(g_ctrlM, 4, fs, 7, 0, NULL, 0, g_spv, g_nspv);
}
static void prep_m(void) {   // after setup(): program M, its textures and memory
    bundles_m();
    const uint8_t *p[2] = {g_ctrl[6], g_ctrlM}; set_shaders(g_progM, 2, p); for (int k = 0; k < 3; k++) set_shaders(g_progMx[k], 2, p); etr_vkn_draw_drain();
    for (int k = 0; k < 8; k++) mktex(&g_mt[k], NVN_FORMAT_RGBA8, 16, 16, 600 + (uint64_t)k);
    for (int k = 0; k < 4; k++) treg(4 + k, &g_mt[k]);   // ids 4..7
    uint32_t *w = (uint32_t *)(g_mem + M_FS0); w[0] = 3; w[1] = 4; w[2] = 5; w[3] = 6; w[8] = 0;
    for (uint32_t k = 1; k < 4; k++) { uint32_t *x = (uint32_t *)(g_mem + M_FS0 + 0x100 * k); x[0] = 4 + (k & 1); x[1] = 3; x[2] = 6; x[3] = 5 + (k >> 1); x[8] = 0; }
    uint32_t *v = (uint32_t *)(g_mem + M_VS1); const uint64_t sa = A(M_SSBO); v[0] = (uint32_t)sa; v[1] = (uint32_t)(sa >> 32); v[2] = 0x400;
}
static void m_begin(void *cx, int ctx, const tex_t *col, const tex_t *dep) {
    engine_cache(ctx, col, dep, 0x4000); setrt(cx, col, dep); set4(i_vp, cx, 0, 0, 64, 32); set4(i_sc, cx, 0, 0, 64, 32);
    const NVNbufferRange v0 = {A(0x2000), 64 * 16}; bind_vbs(cx, 0, 1, &v0);
}
static void m_draw(void *cx, uint32_t rec) {   // the engine's way: the program and every block bound again, the draw record at a new address
    bind_prog(cx, g_progM);
    const NVNbufferRange vs[3] = {{A(M_REC + 256 * (uint64_t)rec), 256}, {A(M_VS1), 256}, {A(0x1300), 256}}, fs[1] = {{A(M_FS0), 256}};
    bind_ubos(cx, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(cx, NVN_SHADER_STAGE_FRAGMENT, 0, 1, fs);
    draw_el(cx, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
}
static uint64_t g_fs_base;   // [3.14б] bench2: the fragment blocks in a second pool (0 = g_mem + M_FS0)
static void m_draw_mat(void *cx, uint32_t rec, int mat) {   // the bench: one of four materials (program objects + their texture words)
    bind_prog(cx, mat ? g_progMx[mat - 1] : g_progM);
    const uint64_t fb = g_fs_base ? g_fs_base : A(M_FS0);
    const NVNbufferRange vs[3] = {{A(M_REC + 256 * (uint64_t)rec), 256}, {A(M_VS1), 256}, {A(0x1300), 256}}, fs[1] = {{fb + 0x100 * (uint64_t)mat, 256}};
    bind_ubos(cx, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(cx, NVN_SHADER_STAGE_FRAGMENT, 0, 1, fs);
    draw_el(cx, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000));
}
static void frame_begin(int slot) { for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); } }
static void frame_end(int slot) {
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
}
static VkImageView view_of_id(uint32_t id) { VkImageView v = VK_NULL_HANDLE; VkImageUsageFlags u = 0; uint64_t g = 0; vkn_img *im = NULL; etr_vkn_tex_id_view(id, &v, &u, &g, &im); return v; }
static const mk_dw *dw_at(VkCommandBuffer cb, int k, uint32_t binding, mk_ev *e) { return sets_at(cb, 2, e, k) ? mk_set_dw((VkDescriptorSet)(uintptr_t)e->a[1], binding, 0) : NULL; }

// ================================================================ memo
static void run_memo(void) {
    setup(NULL); prep_m();
    const int fast = etr_vkn_drawfast();
    g_since = mk_seq; frame_begin(0);
    void *c7 = cbuf(7, 0); VkCommandBuffer cb = etr_vkn_rec_cb(etr_vkn_rec_cur(c7));
    m_begin(c7, 7, &g_tex[7], &g_tex[CTX_N]);
    m_draw(c7, 0); m_draw(c7, 1);                       // d0, d1: only the draw record moved
    const VkImageView v3old = view_of_id(3);
    treg(3, &g_mt[6]); m_draw(c7, 2);                   // d2: id 3 registered again (another texture)
    ((uint32_t *)(g_mem + M_FS0))[1] = 7; m_draw(c7, 3);   // d3: the texture word of binding 11 now names id 7
    { const uint64_t sb = A(M_SSBO + 0x1000); ((uint32_t *)(g_mem + M_VS1))[0] = (uint32_t)sb; ((uint32_t *)(g_mem + M_VS1))[1] = (uint32_t)(sb >> 32); }
    m_draw(c7, 4);   // d4: the storage block's address moved (range = pool rest under SSBO_WIDEN=1)
    { const char *why = NULL; vkn_pool *p = vkn_pool_create(1 << 16, 4096, VKN_PU_STREAM, 77, &why); CHECK(p != NULL); vkn_pool_release(p); }
    m_draw(c7, 5);                                      // d5: after a pool was made and released (the lookup map moved)
    treg(8, &g_tex[7]); ((uint32_t *)(g_mem + M_FS0))[2] = 8; m_draw(c7, 6);   // d6: binding 12 samples the pass's own colour target (the feedback census)
    ((uint32_t *)(g_mem + M_FS0))[2] = 5;
    frame_end(0);
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 7);
    if (fast) { CHECK_EQ(etr_vkn_draw_stat("fb_draws"), 1); CHECK_EQ(etr_vkn_draw_stat("fb_col"), 1); }
    mk_ev e[6]; const mk_dw *t10[6], *t11[6], *s8[6];
    for (int k = 0; k < 6; k++) { t10[k] = dw_at(cb, k, 10, &e[k]); t11[k] = dw_at(cb, k, 11, &e[k]); s8[k] = dw_at(cb, k, 8, &e[k]); CHECK(t10[k] && t11[k] && s8[k]); }
    if (t10[5] && s8[5]) {
        CHECK(e[0].a[1] == e[1].a[1]);                                            // the same set, another dynamic offset
        CHECK(e[0].dyn[0] != e[1].dyn[0] || e[0].dyn[1] != e[1].dyn[1]);
        CHECK(t10[1]->view == v3old);                                             // (before: the first texture of id 3)
        CHECK(t10[2]->view == view_of_id(3) && t10[2]->view != t10[1]->view);    // id 3 again: the new view
        CHECK(t11[3]->view == view_of_id(7) && t11[3]->view != t11[2]->view);    // the word changed: id 7
        CHECK_EQ(s8[3]->range, (1u << 20) - M_SSBO); CHECK_EQ(s8[4]->range, (1u << 20) - (M_SSBO + 0x1000));   // [fast40] SSBO_WIDEN=1: pool rest
        CHECK(e[5].a[1] == e[4].a[1]);                                            // the lookup map moved: resolved again, the same content
    }
    if (fast == 1) { CHECK(etr_vkn_draw_stat("mm_set") >= 2); CHECK(etr_vkn_draw_stat("mm_hit") > 0); }
    // a second frame (a new recording): the memo starts again, the sets are found again in the cache
    g_since = mk_seq; frame_begin(1);
    void *d7 = cbuf(7, 1); cb = etr_vkn_rec_cb(etr_vkn_rec_cur(d7));
    m_begin(d7, 7, &g_tex[7], &g_tex[CTX_N]); m_draw(d7, 7); m_draw(d7, 8);
    const uint64_t r0 = etr_vkn_draw_stat("mm_res") + etr_vkn_draw_stat("s0_rb");
    treg(41, &g_mt[1]); m_draw(d7, 9);                   // [3.14б] an id no binding reads registered: only the draw record is resolved again
    if (fast == 1) CHECK_EQ(etr_vkn_draw_stat("mm_res") + etr_vkn_draw_stat("s0_rb") - r0, getenv("DM_VK_NATIVE_MEMO_TEXID") ? 5 : 1);   // (=0: the epoch moved - the four textures too; [dl 28.11] SET0FAST: the record rebased)
    frame_end(1);
    CHECK_EQ(count_ops(cb, MK_E_DRAW_IDX), 3);
    if (fast == 1) CHECK(etr_vkn_draw_stat("mm_fresh") >= 2);
    if (fast == 2) { CHECK(etr_vkn_draw_stat("v_cmp") >= 8); CHECK_EQ(etr_vkn_draw_stat("v_mis"), 0); }
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 2);   /* d6: the mock validator sees the feedback loop too (layout + sampled attachment) */ CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}

// ================================================================ stress (3 recording threads + a churn thread)
static _Atomic int g_churn_stop; static _Atomic uint64_t g_churned;
static void *churn(void *arg) {
    (void)arg; uint32_t k = 0;
    while (!atomic_load(&g_churn_stop)) {
        treg(40 + (int)(k % 20), &g_mt[k % 4]);   // ids no draw reads: the texture epoch moves, the answers must not
        const char *why = NULL; vkn_pool *p = vkn_pool_create(1 << 16, 4096, VKN_PU_STREAM, 900 + k, &why);
        if (p) vkn_pool_release(p);                 // the lookup map's generation moves
        vkn_pool_collect(0);
        k++; atomic_fetch_add(&g_churned, 1);
    }
    return NULL;
}
typedef struct { int ctx, slot; } st_arg;
static tex_t g_sd[3];
static void *recorder(void *arg) {
    const st_arg *a = arg; void *cx = cbuf(a->ctx, a->slot);
    m_begin(cx, a->ctx, &g_tex[a->ctx], &g_sd[a->ctx - 5]);
    for (uint32_t k = 0; k < 400; k++) m_draw(cx, (uint32_t)(a->ctx - 5) * 1000 + k % 512);
    return NULL;
}
static _Atomic int g_sdyn;   // (the draw test's dynamic-state hooks count with plain ints: three recording threads need atomic ones)
static void VKAPI_CALL s_st(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v) { (void)c; (void)f; (void)v; atomic_fetch_add(&g_sdyn, 1); }
static void VKAPI_CALL s_bias(VkCommandBuffer c, float a, float cl, float sl) { (void)c; (void)a; (void)cl; (void)sl; atomic_fetch_add(&g_sdyn, 1); }
static void VKAPI_CALL s_lw(VkCommandBuffer c, float w) { (void)c; (void)w; atomic_fetch_add(&g_sdyn, 1); }
static void run_stress(void) {
    setup(NULL); prep_m();
    etr_vkn_state_test_dyn((void *)s_st, (void *)s_st, (void *)s_st, (void *)s_bias, (void *)s_lw);
    for (int k = 0; k < 3; k++) mktex(&g_sd[k], NVN_FORMAT_DEPTH32F_STENCIL8, 64, 32, 700 + (uint64_t)k);
    pthread_t ch; pthread_create(&ch, NULL, churn, NULL);
    for (int f = 0; f < 6; f++) {
        const int slot = f & 1;
        frame_begin(slot);
        pthread_t t[3]; st_arg a[3];
        for (int k = 0; k < 3; k++) { a[k] = (st_arg){5 + k, slot}; pthread_create(&t[k], NULL, recorder, &a[k]); }
        for (int k = 0; k < 3; k++) pthread_join(t[k], NULL);
        frame_end(slot);
    }
    atomic_store(&g_churn_stop, 1); pthread_join(ch, NULL);
    CHECK_EQ(etr_vkn_draw_stat("draws"), 6 * 3 * 400);
    CHECK(atomic_load(&g_churned) > 0);
    if (etr_vkn_drawfast() == 2) { CHECK(etr_vkn_draw_stat("v_cmp") >= 7200); CHECK_EQ(etr_vkn_draw_stat("v_mis"), 0); }
    uint64_t lh, lm, lf, ls, lc, lv; etr_vkn_lk_stats(&lh, &lm, &lf, &ls, &lc, &lv);
    if (etr_vkn_drawfast()) CHECK(lh > 0);
    if (etr_vkn_drawfast() == 2) { CHECK(lc > 0); CHECK_EQ(lv, 0); }
    etr_vkn_draw_census();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "STRESS churned %llu draws %llu lookups %llu / %llu VAL %d MK %d\n", (unsigned long long)atomic_load(&g_churned), (unsigned long long)etr_vkn_draw_stat("draws"),
            (unsigned long long)lh, (unsigned long long)lm, mk_val_errors, mk_errors);
}

// ================================================================ bench
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void run_bench(void) {
    setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;
    mk_validate_on = 0;   // (no replay at submit; the log starts again after each frame, below)
    setup(NULL); prep_m();
    if (getenv("ETR_BENCH_FS2")) {   // [3.14б] bench2: the material blocks (texture words) in another pool than the vertex blocks (storage words): the words alternate pools
        const char *why = NULL; vkn_pool *p2 = vkn_pool_create(1 << 16, 4096, VKN_PU_STREAM, 88, &why); CHECK(p2 != NULL);
        if (p2) { memcpy(p2->cpu, g_mem + M_FS0, 0x400); g_fs_base = (uint64_t)(uintptr_t)p2->cpu; }
    }
    double t = 0; uint64_t n = 0;
    for (int f = 0; f < 60; f++) {
        const int slot = f & 1;
        frame_begin(slot);
        void *c7 = cbuf(7, slot); m_begin(c7, 7, &g_tex[7], &g_tex[CTX_N]);
        const double t0 = now_s();
        for (uint32_t k = 0; k < 1500; k++) m_draw_mat(c7, k % 512, (int)(k / 3 % 4));   // (runs of 3 draws of one material)
        if (f >= 2) { t += now_s() - t0; n += 1500; }   // (two frames warm the caches: programs, pipelines, sets)
        frame_end(slot);
        pthread_mutex_lock(&mk_mu); mk_ev_base = mk_seq; pthread_mutex_unlock(&mk_mu);   // (nothing records now: the log starts again)
        vkn_mprof_frame_end((uint64_t)f + 1);
    }
    etr_vkn_prof_census();
    fprintf(stderr, "BENCH%s DRAWFAST=%d: %.0f ns a draw (the whole entry sequence of a draw: bind program, 2 x bind blocks, draw; mock Vulkan)\n", g_fs_base ? "2 (words from two pools)" : "", etr_vkn_drawfast(), t / (double)n * 1e9);
    etr_vkn_draw_census();
}

// ================================================================ lkbench [3.14б 27.11]
// The lookup micro-benchmark of С11's layout: 81 physical pools (620 MB) on arenas of 128 MB of our memory (vkn_pool_create_shared, the 3.4
// path), 4 virtual ranges whose pages map them with 95 requests (some pools in two pieces, gaps between some), 4000 meshes (two vertex streams
// + indices in one mapped region each) spread over all of it; a draw names one mesh (the previous one again 1 time in 4, else any) and asks
// the context's lookup cache for its two streams and its indices as the draw does (etr_vkn_lk_resolve / etr_vkn_lk_piece). 20 frames of
// 8400 draws. DM_VK_NATIVE_LKRUN=0: a miss walks 1 MB either way (as before); 1: the run tables. At DRAWFAST=2 (verify) every cached answer
// is compared with the uncached lookup, and the map is changed in between (a region remapped, a pool released): 0 mismatches.
void etr_vkn_pool_test_vrange(uint64_t base, uint64_t len, vkn_vpool *vv);   // hle_etr_vkn_pool.c (tests)
typedef struct { uint64_t a0, n0, a1, n1, ib, nib; } lk_mesh;
static uint64_t lk_rng = 0x9e3779b97f4a7c15ull;
static uint64_t lk_rand(void) { lk_rng ^= lk_rng << 13; lk_rng ^= lk_rng >> 7; lk_rng ^= lk_rng << 17; return lk_rng; }
static void run_lkbench(void) {
    setup(NULL);
    mk_validate_on = 0; mk_fd_ext = 1;
    vkn_pool_shared_config(VKN_SHARED_EXPORT, 128ull << 20);
    enum { NPH = 81, NV = 4, NMESH = 4000, DRAWS = 8400, FRAMES = 20 };
    static const uint32_t mb[8] = {8, 8, 8, 8, 4, 12, 6, 8};
    static vkn_pool *ph[NPH]; static uint64_t phsz[NPH];
    uint64_t total = 0; int made = 0;
    for (int k = 0; k < NPH; k++) {
        phsz[k] = (uint64_t)mb[k % 8] << 20;
        void *st = mmap(NULL, (size_t)phsz[k], PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); CHECK(st != MAP_FAILED);
        int fd = -1; uint64_t fo = 0; const char *why = NULL;
        ph[k] = st != MAP_FAILED ? vkn_pool_create_shared(st, phsz[k], 5000 + (uint64_t)k, &fd, &fo, &why) : NULL;
        if (fd >= 0) close(fd);
        if (ph[k]) { made++; total += phsz[k]; } else if (k < 2) fprintf(stderr, "lkbench: shared pool refused: %s\n", why ? why : "?");
    }
    CHECK_EQ(made, NPH);
    // the virtual ranges: pool k goes to range k % 4, one after another; every 3rd pool after a 1 MB gap, every 6th in two requests
    static vkn_vpool *vv[NV]; static uint8_t *vb[NV]; static uint64_t vsz[NV], vat[NV];
    typedef struct { int v; uint64_t voff, n; } lk_reg; static lk_reg reg[2 * NPH]; int nreg = 0, reqs = 0;
    for (int k = 0; k < NPH; k++) vsz[k % NV] += phsz[k] + (k % 3 == 0 ? 1u << 20 : 0);
    for (int v = 0; v < NV; v++) {
        vsz[v] += 1u << 20;
        vb[v] = mmap(NULL, (size_t)vsz[v], PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); CHECK(vb[v] != MAP_FAILED);
        vv[v] = vkn_vpool_create(vsz[v], 7000 + (uint64_t)v); CHECK(vv[v] != NULL);
        etr_vkn_pool_test_vrange((uint64_t)(uintptr_t)vb[v], vsz[v], vv[v]);
    }
    for (int k = 0; k < NPH; k++) {
        const int v = k % NV; if (!ph[k]) continue;
        if (k % 3 == 0) vat[v] += 1u << 20;
        if (k % 6 == 0) { const uint64_t h = phsz[k] / 2; CHECK(!vkn_vpool_map(vv[v], vat[v], ph[k], 0, h) && !vkn_vpool_map(vv[v], vat[v] + h, ph[k], h, phsz[k] - h)); reqs += 2; }
        else { CHECK(!vkn_vpool_map(vv[v], vat[v], ph[k], 0, phsz[k])); reqs++; }
        reg[nreg++] = (lk_reg){v, vat[v], phsz[k]}; vat[v] += phsz[k];
    }
    static lk_mesh me[NMESH];
    for (int m = 0; m < NMESH; m++) {   // a mesh inside one region: stream 0, stream 1, indices one after another
        const lk_reg *r = &reg[lk_rand() % (uint64_t)nreg];
        const uint64_t n0 = 16384 + (lk_rand() % 80) * 1024, n1 = 8192 + (lk_rand() % 40) * 1024, ni = 4096 + (lk_rand() % 28) * 1024, all = n0 + n1 + ni;
        const uint64_t at = r->voff + ((lk_rand() % (r->n - all)) & ~255ull), base = (uint64_t)(uintptr_t)vb[r->v];
        me[m] = (lk_mesh){base + at, n0, base + at + n0, n1, base + at + n0 + n1, ni};
    }
    const int verify = etr_vkn_drawfast() == 2;
    if (verify) etr_vkn_lk_set_verify(1);
    static etr_vkn_lk lk; etr_vkn_lk_reset(&lk);
    uint64_t h0, m0, f0, s0, c0, x0; etr_vkn_lk_stats(&h0, &m0, &f0, &s0, &c0, &x0);
    double t = 0; uint64_t nd = 0, bad = 0; int cur = 0;
    for (int f = 0; f < FRAMES; f++) {
        if (verify && f == 7) { const lk_reg *r = &reg[3]; CHECK(!vkn_vpool_map(vv[r->v], r->voff, ph[3], 0, r->n / 2)); CHECK(!vkn_vpool_map(vv[r->v], r->voff + r->n / 2, NULL, 0, r->n - r->n / 2)); }   // half unmapped
        if (verify && f == 11) { vkn_pool_release(ph[5]); ph[5] = NULL; }   // a physical pool gone: its pages resolve to nothing
        const double t0 = now_s();
        for (int d = 0; d < DRAWS; d++) {
            if (lk_rand() % 4) cur = (int)(lk_rand() % NMESH);
            const lk_mesh *x = &me[cur]; VkBuffer b; uint64_t o, l;
            if (etr_vkn_lk_resolve(&lk, (const void *)(uintptr_t)x->a0, x->n0, &b, &o) < 0) bad++;
            if (etr_vkn_lk_resolve(&lk, (const void *)(uintptr_t)x->a1, x->n1, &b, &o) < 0) bad++;
            if (etr_vkn_lk_piece(&lk, (const void *)(uintptr_t)x->ib, x->nib, &b, &o, &l) < 0) bad++;
        }
        if (f >= 2) { t += now_s() - t0; nd += DRAWS; }
    }
    uint64_t h1, m1, f1, s1, c1, x1; etr_vkn_lk_stats(&h1, &m1, &f1, &s1, &c1, &x1);
    vkn_pool_stats ps; vkn_pool_stats_get(&ps);
    const double dr = (double)FRAMES * DRAWS;
    fprintf(stderr, "LKBENCH LKRUN=%s DRAWFAST=%d: %.0f ns a draw (2 streams + indices, %d physical pools %.0f MB on arenas, %d virtual ranges, %d map requests, %d meshes); "
            "lookups %.2f a draw: hits %.2f misses %.3f, flushes %llu, past the cache %llu; walked runs %llu; run tables built %llu, answers %llu, walks while building %llu; "
            "unresolved %llu; [=2] compared %llu, mismatches %llu\n",
            getenv("DM_VK_NATIVE_LKRUN") ? getenv("DM_VK_NATIVE_LKRUN") : "1", etr_vkn_drawfast(), nd ? t / (double)nd * 1e9 : 0.0, made, total / 1048576.0, NV, reqs, NMESH,
            (double)(h1 - h0 + m1 - m0) / dr, (double)(h1 - h0) / dr, (double)(m1 - m0) / dr, (unsigned long long)(f1 - f0), (unsigned long long)(s1 - s0), (unsigned long long)ps.vruns,
            (unsigned long long)ps.vtab_builds, (unsigned long long)ps.vtab_answers, (unsigned long long)ps.vtab_busy, (unsigned long long)bad, (unsigned long long)(c1 - c0), (unsigned long long)(x1 - x0));
    if (verify) { CHECK(c1 - c0 > 0); CHECK_EQ(x1 - x0, 0); }
    else CHECK_EQ(bad, 0);
    (void)vsz;   // (the child ends here: the pools and ranges go with it)
}

// ================================================================ the scenarios, wrapped
static void j_draw(void) { run_draw(); jr_print(); v_print(); }
static void j_pc16(void) { pc16_setup("1"); g_since = mk_seq; frame_pc16(0); frame_pc16(1); jr_print(); v_print(); }
static void j_pc16s(void) { run_pc16_sort(); jr_print(); v_print(); }
static void j_sort(void) { run_sort(); jr_print(); v_print(); }
static void j_v(void) { run_v(); jr_print(); v_print(); }
static void j_copyfb(void) { run_copyfb(); jr_print(); v_print(); }
static void j_reuse(void) { run_reuse(); jr_print(); v_print(); }
static void j_memo(void) { run_memo(); jr_print(); v_print(); }
static int jr_of(const char *out, char *dst, size_t n) { const char *j = strstr(out, "\nJR "); if (!j) return -1; snprintf(dst, n, "%.40s", j + 4); char *e = strchr(dst, '\n'); if (e) *e = 0; return 0; }
static void vfy_of(const char *out, unsigned long long v[4]) { v[0] = v[1] = v[2] = v[3] = ~0ull; const char *j = strstr(out, "\nVFY "); if (j) sscanf(j, "\nVFY sets %llu mis %llu lookups %llu mis %llu", &v[0], &v[1], &v[2], &v[3]); }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;   // [ubo 29.11] the mock checks every dynamic offset (aligned, inside its buffer)
    static char out[1 << 21];
    static const struct { const char *name; void (*fn)(void); } sc[] = {{"draw", j_draw}, {"pc16", j_pc16}, {"pc16_sort", j_pc16s}, {"sort", j_sort}, {"v", j_v},
                                                                       {"copyfb", j_copyfb}, {"reuse", j_reuse}, {"memo", j_memo}};
    const char *only = getenv("ETR_ONLY");
    setenv("DM_VK_NATIVE_WARM", "0", 1);
    setenv("DM_VK_NATIVE_FBBREAK", "0", 1);   // [ghost2 27.11] the feedback pass break needs the DRAWFAST memo: =0 and =1 journals would differ by it (d6)   // (the 3.3 warm-up builds pipelines on its own threads: their numbering in the journal would follow its timing)
    for (unsigned k = 0; k < sizeof sc / sizeof *sc; k++) {
        if (only && strcmp(only, sc[k].name)) continue;
        // (a scenario's journal is not always the same from run to run even in one mode - the build worker makes the layouts of two
        // programs in either order; the reuse scenario's compute and graphics workers give 3+ orders - so each mode runs up to 8 times and one
        // journal of =1 must be one of =0's)
        char j0[8][48], j1[8][48]; memset(j0, 0, sizeof j0); memset(j1, 0, sizeof j1); int same = 0; const char *j0s = j0[0], *j1s = j1[0];
        for (int r = 0; r < 8 && !same; r++) {
            setenv("DM_VK_NATIVE_DRAWFAST", "0", 1); CHECK(run(sc[k].fn, sc[k].name, out, sizeof out) == 0); CHECK(jr_of(out, j0[r], sizeof j0[r]) == 0);
            setenv("DM_VK_NATIVE_DRAWFAST", "1", 1); CHECK(run(sc[k].fn, sc[k].name, out, sizeof out) == 0); CHECK(jr_of(out, j1[r], sizeof j1[r]) == 0);
            if (k == 0 && !r) { HAS("DM_VK_NATIVE_DRAWFAST=1"); HAS("[vkn] drawfast [3.14] DM_VK_NATIVE_DRAWFAST=1: draws 14;"); }
            for (int x = 0; x <= r && !same; x++) for (int y = 0; y <= r && !same; y++) if (j0[x][0] && !strcmp(j0[x], j1[y])) { same = 1; j0s = j0[x]; j1s = j1[y]; }
        }
        CHECK(same);
        printf("journal %-10s DRAWFAST=0 %s | =1 %s %s\n", sc[k].name, j0s, j1s, same ? "same" : "DIFFERENT");
        setenv("DM_VK_NATIVE_DRAWFAST", "2", 1); CHECK(run(sc[k].fn, sc[k].name, out, sizeof out) == 0);
        unsigned long long v[4]; vfy_of(out, v);
        CHECK(v[0] != ~0ull && v[0] > 0 && v[1] == 0 && v[3] == 0);
        printf("verify  %-10s sets compared %llu, mismatches %llu; lookups compared %llu, mismatches %llu\n", sc[k].name, v[0], v[1], v[2], v[3]);
    }
    for (int f = 1; f <= 2 && (!only || !strcmp(only, "stress")); f++) {
        setenv("DM_VK_NATIVE_DRAWFAST", f == 1 ? "1" : "2", 1);
        CHECK(run(run_stress, "run_stress", out, sizeof out) == 0);
        const char *s = strstr(out, "STRESS "); char l[200] = "?"; if (s) { snprintf(l, sizeof l, "%.190s", s); char *e = strchr(l, '\n'); if (e) *e = 0; }
        printf("stress DRAWFAST=%d: %s\n", f, l);
    }
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    const int bench = 0;   // (the timings of a sanitizer build mean nothing)
#else
    const int bench = !getenv("ETR_NO_BENCH");
#endif
    if (!only || !strcmp(only, "lkbench")) {   // [3.14б] the lookup micro-benchmark: verify (=2, with map changes) in every build, the timings in the plain one
        for (int f = bench ? 0 : 2; f <= 2; f++) {
            setenv("DM_VK_NATIVE_DRAWFAST", f == 2 ? "2" : "1", 1); setenv("DM_VK_NATIVE_LKRUN", f == 0 ? "0" : "1", 1);
            CHECK(run(run_lkbench, "run_lkbench", out, sizeof out) == 0);
            const char *b = strstr(out, "LKBENCH "); char l[900] = "?"; if (b) { snprintf(l, sizeof l, "%.890s", b); char *e = strchr(l, '\n'); if (e) *e = 0; }
            printf("%s\n", l);
        }
        unsetenv("DM_VK_NATIVE_LKRUN");
    }
    if (bench && (!only || !strcmp(only, "bench"))) for (int f = 0; f <= 3; f++) {   // [3.14б] 2, 3: bench2 (the words from two pools)
        setenv("DM_VK_NATIVE_DRAWFAST", f & 1 ? "1" : "0", 1); if (f >= 2) setenv("ETR_BENCH_FS2", "1", 1); else unsetenv("ETR_BENCH_FS2");
        CHECK(run(run_bench, "run_bench", out, sizeof out) == 0);
        const char *b = strstr(out, "BENCH "); const char *p = strstr(out, "draw by part");
        char l1[200] = "?", l2[600] = "?";
        if (b) { snprintf(l1, sizeof l1, "%.190s", b); char *e = strchr(l1, '\n'); if (e) *e = 0; }
        if (p) { snprintf(l2, sizeof l2, "%.590s", p); char *e = strchr(l2, '\n'); if (e) *e = 0; }
        const char *df = strstr(out, "[vkn] drawfast [3.14]"); char l3[700] = "-";
        if (df) { snprintf(l3, sizeof l3, "%.690s", df); char *e = strchr(l3, '\n'); if (e) *e = 0; }
        printf("%s\n  %s\n  %s\n", l1, l2, l3);
    }
    (void)etr_vkn_draw_test_main;
    if (g_fails) { printf("etr_vkn_drawfast_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_drawfast_test: %d checks passed\n", g_checks);
    return 0;
}
