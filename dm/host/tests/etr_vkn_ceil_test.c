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
//   [5.1b 30.11] paths: a frame through EVERY way the phone records a draw of the two passes (DM_VK_NATIVE_VIS=3 "в" with the folded
//                 shading conditions 2.2, the 2.1 draw twins W_Draw_B / W_Draw_C / W_DrawInd that the own loops 2.3 / 2.4 call, at
//                 DIRECTDRAW=1 (default) and 0, plain NVN draws, PARREC P3 splitting both lists into 3 chunks on shadow contexts on worker
//                 threads + the tail): each bit changes ALL draws of its pass in part A, every chunk and the tail; the other pass stays as
//                 at mask 0; the coverage counters (etr_vkn_ceil_cov) see every draw of the pass, all of them changed.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_ceil_test for this one).
#define ETR_DL_NO_MAIN   // [5.1b] the dl test (the draw test + the twins on its stack), without its main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_dl_test.c"
#pragma GCC diagnostic pop
#include "../hle_etr_vkn_ceil.h"
#include "../hle_etr_vkn_parrec.h"
#include "../hle_etr_vkn_ctx.h"
#include "../../gfx/vkn/vkn_pso.h"
#include "../hle_etr_vkn_merge.h"   // [5.15 30.11]
#include "../hle_etr_vkn_rec1.h"    // [5.15 30.11]

typedef struct { int draws, ind, zero, zero_count_ok, sc1, sc_other, binds, cull_both, stub, fs_binds, sets, after; } pass_scan;   // [5.11] sets: graphics set binds; after: binds after the first draw
// what cb recorded since g_since (the events copied under the journal's lock, the objects looked up after it)
static void scan(VkCommandBuffer cb, VkShaderModule stub, uint32_t direct_count, pass_scan *o) {
    memset(o, 0, sizeof *o);
    enum { MAXE = 4096 }; static mk_ev ev[MAXE]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq && n < MAXE; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb) ev[n++] = *e; }
    pthread_mutex_unlock(&mk_mu);
    int drawn = 0;
    for (int k = 0; k < n; k++) {
        const mk_ev *e = &ev[k];
        // [5.11 30.11] what a draw binds (graphics): pipeline, sets, streams, index buffer, push constants - after the cb's first draw
        const int gb = (e->op == MK_E_BIND_PIPE || e->op == MK_E_BIND_SETS) ? e->u[0] == (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS
                     : e->op == MK_E_BIND_VB || e->op == MK_E_BIND_IB ? 1 : e->op == MK_E_PUSH ? !(e->u[6] & VK_SHADER_STAGE_COMPUTE_BIT) : 0;
        if (gb && drawn) o->after++;
        if (e->op == MK_E_BIND_SETS && e->u[0] == (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS) o->sets++;
        if (e->op == MK_E_DRAW_IDX) {
            drawn = 1;
            const uint32_t nd = e->u[5] == 20 && e->u[1] > 1 ? e->u[1] : 1;   // [5.16 30.11] a series (DM_VK_NATIVE_RUNS): its commands
            o->draws += (int)nd;
            if (e->u[5] == 20) {   // (the test's vkCmdDrawIndexedIndirect: buffer a[3], offset off[0], stride u[5], u[1] commands)
                o->ind += (int)nd;
                mk_obj *b = mk_obj_of(e->a[3]); const uint32_t *w = b && b->cpu ? (const uint32_t *)(const void *)((const uint8_t *)b->cpu + e->off[0]) : NULL;
                for (uint32_t j = 0; w && j < nd; j++, w += 5) if (w[1] == 0) { o->zero++; if (w[0] == direct_count || w[0] == 0) o->zero_count_ok++; }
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
    fprintf(stderr, "CEIL %#x pre: draws %d ind %d zero %d sc1 %d sc %d binds %d cull %d stub %d/%d sets %d after %d; opaque: draws %d ind %d zero %d sc1 %d sc %d binds %d cull %d stub %d/%d sets %d after %d; sorted %llu\n",
            mask, p5.draws, p5.ind, p5.zero, p5.sc1, p5.sc_other, p5.binds, p5.cull_both, p5.stub, p5.fs_binds, p5.sets, p5.after, p7.draws, p7.ind, p7.zero, p7.sc1, p7.sc_other, p7.binds,
            p7.cull_both, p7.stub, p7.fs_binds, p7.sets, p7.after, (unsigned long long)etr_vkn_sort_stat("taken"));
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
    // [5.11 30.11] 0x200: OPAQUE's 70 draws move their 16-byte block (a new dynamic offset each): the set is bound again at every one at mask 0,
    // kept at 0x200; 0x400 with a zero bit: after the pass's first draw nothing is bound
    if (!mask) { CHECK(p7.sets > 50); CHECK(p7.after > 50); }
    if (mask & ETR_CEIL_KEEPSET) { CHECK(p7.sets < 10); CHECK(etr_vkn_ceil_stat(ETR_CEIL_N_KEEPSET) > 50); } else CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_KEEPSET), 0);
    if ((mask & ETR_CEIL_BARE) && (mask & ETR_CEIL_PRE_ZERO)) CHECK_EQ(p5.after, 0);
    if ((mask & ETR_CEIL_BARE) && (mask & ETR_CEIL_OPQ_ZERO)) { CHECK_EQ(p7.after, 0); CHECK(etr_vkn_ceil_stat(ETR_CEIL_N_BARE) >= 70); }
    if (!(mask & ETR_CEIL_BARE)) CHECK_EQ(etr_vkn_ceil_stat(ETR_CEIL_N_BARE), 0);
    if ((mask & ETR_CEIL_BARE) && !(mask & ETR_CEIL_OPQ_ZERO)) CHECK(p7.after > 50);   // (0x400 acts on zero draws only)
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
static void c_keep(void) { one(ETR_CEIL_KEEPSET, 0); }   // [5.11 30.11]
static void c_bare(void) { one(0x444, 0); }
static void c_bare_alone(void) { one(ETR_CEIL_BARE, 0); }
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
// ---------------------------------------------------------------- [5.1b 30.11] every recording path of the two passes
// The engine's two parallel loops as C stand-ins with the image's structure (as etr_vkn_parrec_test.c): chunk i records into context
// [[arg] + 8 i] (its +0x6c8 command buffer, the twins' state block at +0x110); chunk 0 does the setup, draws part A, asks the range (PARREC
// splits the list into K chunks on shadow contexts, worker threads), draws the tail; chunks >= 1 set viewport / scissor (the targets only
// when the context's cache names others) and draw their range. A pre-pass surface = ResetCounter + W_Draw_C (the twin the own loop 2.3
// calls) or a plain draw + ReportCounter (the "в" bracket); a shading surface = SetRenderEnableConditional on its slot (folded at
// DM_VK_NATIVE_VIS_FOLD=1, 2.2) + W_Draw_B / W_DrawInd (the twins of 2.4) or a plain draw.
enum { PT_NS = 30, PT_L_PRE = 0x300028, PT_L_OP = 0x100008, PT_K = 3, PT_CBS = 16 };
typedef struct { uint64_t blk_ptr, cnt_ptr; int32_t i, limit; uint32_t z18, z1c; } pt_job;
static uint8_t *pt_list[2]; static uint8_t pt_arg[2][0x200] __attribute__((aligned(16))); static uint64_t pt_ctxarr[2][2]; static uint8_t pt_zero[64];
static pthread_mutex_t pt_mu = PTHREAD_MUTEX_INITIALIZER;
static VkCommandBuffer pt_chunk_cb[2][PT_CBS]; static int pt_nchunk[2];   // the chunk recordings of this frame (by pass)
static void pt_chunk_add(int w, VkCommandBuffer cb) {
    pthread_mutex_lock(&pt_mu);
    int have = 0; for (int k = 0; k < pt_nchunk[w]; k++) have |= pt_chunk_cb[w][k] == cb;
    if (!have && pt_nchunk[w] < PT_CBS) pt_chunk_cb[w][pt_nchunk[w]++] = cb;
    pthread_mutex_unlock(&pt_mu);
}
static void pt_state(uint8_t *x, void *cb, int fs) {   // the twins' state block (tw_begin's words) of the context x
    uint8_t *st = x + 0x110;
    *(uint64_t *)(st + 0x5b8) = (uint64_t)(uintptr_t)cb;
    *(int32_t *)(st + 0x5a8) = -1; *(int32_t *)(st + 0x5ac) = -1;
    *(uint64_t *)(st + 0x328) = A(P_R2); *(uint64_t *)(st + 0x330) = 0x10000;
    *(uint64_t *)(st + 0x388) = A(0x1800); *(uint64_t *)(st + 0x390) = 256;
    st[0x6d] = (uint8_t)fs;
}
static void pt_twin(uint8_t *x, uint32_t k, int kind) {   // kind 0 W_Draw_B, 1 W_Draw_C, 2 W_DrawInd (the record at 0x3100)
    uint8_t *st = x + 0x110; uint8_t rec[12] = {0};
    const uint64_t ra = A(P_REC + 256 * (uint64_t)(k % 256)), rb = A(P_MAT + 0x100 * (uint64_t)(k / 2 % NMAT));
    *(uint64_t *)(st + 0x308) = ra; *(uint64_t *)(st + 0x310) = 0x10000; *(uint64_t *)(st + 0x318) = rb; *(uint64_t *)(st + 0x320) = 0x10000;
    *(uint64_t *)(st + 0x3e8) = ra; *(uint64_t *)(st + 0x3f0) = 0x10000; *(uint64_t *)(st + 0x3f8) = rb; *(uint64_t *)(st + 0x400) = 0x10000;
    if (kind == 2) etr_vkn_wrap_draw_ind(st, rec, g_wP, g_wpar, 1, g_wgeo[0], 0, A(0x3100), 0, A(0x3000));
    else if (kind == 1) etr_vkn_wrap_draw_c(st, rec, g_wP, g_wpar, 1, g_wgeo[0], 0, k);
    else etr_vkn_wrap_draw_b(st, rec, g_wP, g_wpar, 1, g_wgeo[0], 0);
}
static void pt_surface(uint8_t *x, void *cb, int w, uint32_t s) {
    if (!w) {   // the pre-pass: the bracket of slot s around W_Draw_C (every 4th: a plain draw)
        reset_c(cb);
        if (s % 4 == 3) draw_el(cb, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(0x3000)); else pt_twin(x, s, 1);
        report_c(cb, A(SURF) + 32 * s);
        return;
    }
    cond_c(cb, A(SURF) + 32 * s);   // the shading: the slot's condition (2.2 folds it into the draw's record), then W_Draw_B / W_DrawInd / plain
    if (s % 7 == 5) pp_draw(cb, s); else pt_twin(x, s, s % 5 == 2 ? 2 : 0);
}
static int g_pt_m;   // [5.15 30.11] both passes draw the merged program M of the draw test (its real SPIR-V: the merge's rewrite takes it)
static void pt_setup_pass(uint8_t *x, void *cb, int w) {   // chunk 0's setup (the game's: targets, viewport / scissor, program, streams)
    const int c = w ? 7 : 5;
    if (w) { engine_cache(c, &g_tex[c], &g_tex[CTX_N], 0x4000); pp_begin(cb, c); }   // OPAQUE: program P (VS + FS), its blocks
    else {
        engine_cache(c, NULL, &g_tex[CTX_N], 0x4000); setrt(cb, NULL, &g_tex[CTX_N]); set4(i_vp, cb, 0, 0, 64, 32); set4(i_sc, cb, 0, 0, 64, 32);
        bind_prog(cb, g_prog[1]);   // the pre-pass: the vertex-only program B (the "в" writer variant)
        const NVNbufferRange b1 = {A(0x1500), 256}, v0 = {A(0x2000), 64 * 16}; bind_ubos(cb, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1); bind_vbs(cb, 0, 1, &v0);
    }
    if (g_pt_m) { bind_prog(cb, g_progM); bind_ubo(cb, NVN_SHADER_STAGE_VERTEX, 8, A(PC_BUF), PC_SZ); }   // [5.15 30.11]
    pt_state(x, cb, w);
    *(uint64_t *)(x + 0x980) = 0x5254000000ull + (uint64_t)w;   // (the engine's target cache: the chunks' copies skip SetRenderTargets)
}
static void pt_loop(void *jv, void *av, int w) {
    const pt_job *j = jv; uint8_t *arg = av; const int ci = j->i;
    uint8_t *x = (uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)*(const uint64_t *)arg)[ci];
    void *cb = (void *)(uintptr_t)*(const uint64_t *)(x + 0x6c8);
    const uint8_t *list = *(uint8_t *const *)(arg + (w ? 0xc8 : 0x68));
    if (ci == 0) {
        pt_setup_pass(x, cb, w);
        for (uint32_t s = 0; s < 4; s++) pt_surface(x, cb, w, 100 + s);   // part A: a few surfaces before the range (slots 100..)
    } else {
        if (*(uint64_t *)(x + 0x980) != 0x5254000000ull + (uint64_t)w) { const tex_t *col = w ? &g_tex[7] : NULL; setrt(cb, col, &g_tex[CTX_N]); }
        set4(i_vp, cb, 0, 0, 64, 32); set4(i_sc, cb, 0, 0, 64, 32);
        etr_vkn_rec *r = etr_vkn_rec_cur(cb); CHECK(r != NULL); if (r) { CHECK(etr_vkn_rec_ctx_index(r) >= ETR_CTX_CHUNK0); pt_chunk_add(w, etr_vkn_rec_cb(r)); }
    }
    const uint64_t rg = etr_vkn_parrec_range(jv, arg, list, (uint32_t)ci, (uint32_t)w);
    for (uint32_t s = (uint32_t)rg; s < (uint32_t)(rg >> 32); s++) pt_surface(x, cb, w, s);
    if (ci == 0) for (uint32_t s = 0; s < 2; s++) pt_surface(x, cb, w, 110 + s);   // the tail (after the split: the parent's tail buffer)
}
static void pt_pre(void *j, void *a) { pt_loop(j, a, 0); }
static void pt_op(void *j, void *a) { pt_loop(j, a, 1); }
// what the cbs of a set recorded since g_since (scan's rules over several buffers)
static void scan_n(const VkCommandBuffer *cbs, int n, VkShaderModule stub, pass_scan *o) {
    memset(o, 0, sizeof *o);
    for (int k = 0; k < n; k++) {
        pass_scan q; scan(cbs[k], stub, 6, &q);
        o->draws += q.draws; o->ind += q.ind; o->zero += q.zero; o->sc1 += q.sc1; o->sc_other += q.sc_other; o->binds += q.binds; o->cull_both += q.cull_both;
        o->stub += q.stub; o->fs_binds += q.fs_binds;
        o->zero_count_ok += q.zero_count_ok;
    }
}
static int g_pt_draws[2];
// [jobs2 3.12] PARREC_STEAL (default 1) adds STEAL_N (2) pieces a pass, bounded by ETR_PR_KMAX - 1 recorders: the recordings of a split list
static int pt_k_want(void) {
    const char *e = getenv("DM_VK_NATIVE_PARREC_STEAL"); if (e && atoi(e) == 0) return PT_K;
    const char *n = getenv("DM_VK_NATIVE_PARREC_STEAL_N"); int s = n ? atoi(n) : 2; if (s < 1) s = 1;
    if (PT_K + s > ETR_PR_KMAX - 1) s = ETR_PR_KMAX - 1 - PT_K;
    return PT_K + s;
}
static void pt_frame(int f, uint32_t mask, uint64_t cov0[2][3], int split) {
    const int slot = f & 1;
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    VkCommandBuffer part_a[2], tail[2];
    g_since = mk_seq; pt_nchunk[0] = pt_nchunk[1] = 0;
    for (int w = 0; w < 2; w++) {
        const int c = w ? 7 : 5; void *cx = cbuf(c, slot);
        part_a[w] = etr_vkn_rec_cb(etr_vkn_rec_cur(cx));
        *(uint64_t *)(g_ctx[c] + 0x6c8) = (uint64_t)(uintptr_t)cx;
        pt_job j; memset(&j, 0, sizeof j); j.limit = 1;
        pt_loop(&j, pt_arg[w], w);
        tail[w] = etr_vkn_rec_cb(etr_vkn_rec_cur(cx));
    }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
    const VkShaderModule stub = (mask & ETR_CEIL_OPQ_FS) ? etr_vkn_ceil_fs(1) : VK_NULL_HANDLE;
    for (int w = 0; w < 2; w++) {
        VkCommandBuffer all[PT_CBS + 2]; int n = 0;
        all[n++] = part_a[w]; if (tail[w] != part_a[w]) all[n++] = tail[w];
        for (int k = 0; k < pt_nchunk[w]; k++) all[n++] = pt_chunk_cb[w][k];
        pass_scan p, ch; scan_n(all, n, w ? stub : VK_NULL_HANDLE, &p); scan_n(all + (n - pt_nchunk[w]), pt_nchunk[w], w ? stub : VK_NULL_HANDLE, &ch);
        uint64_t cov[3]; etr_vkn_ceil_cov(w, cov);
        const uint64_t cd = cov[0] + cov[1] - cov0[w][0] - cov0[w][1], cc = cov[2] - cov0[w][2], cchunk = cov[1] - cov0[w][1];
        memcpy(cov0[w], cov, sizeof cov);
        const uint32_t b = w ? mask >> 4 & 0xf : mask & 0x7;
        fprintf(stderr, "PATHS %#x f%d %s: buffers %d (chunks %d) draws %d (chunks %d) ind %d zero %d sc1 %d sc %d binds %d cull %d stub %d/%d; coverage %llu (chunks %llu) changed %llu\n",
                mask, f, w ? "opaque" : "pre", n, pt_nchunk[w], p.draws, ch.draws, p.ind, p.zero, p.sc1, p.sc_other, p.binds, p.cull_both, p.stub, p.fs_binds,
                (unsigned long long)cd, (unsigned long long)cchunk, (unsigned long long)cc);
        if (split) {   // (the list was split: K chunk recordings + the tail)
            CHECK_EQ(pt_nchunk[w], pt_k_want()); CHECK(tail[w] != part_a[w]); CHECK_EQ(ch.draws, PT_NS);
            if (mask) CHECK_EQ(cchunk, (uint64_t)ch.draws);
        } else { CHECK_EQ(pt_nchunk[w], 0); CHECK(tail[w] == part_a[w]); CHECK_EQ(cchunk, 0); }   // (the serial frame: one recording)
        CHECK_EQ(p.draws, PT_NS + 6);                                         // (part A 4, the list, the tail 2)
        if (!g_pt_draws[w]) g_pt_draws[w] = p.draws; else CHECK_EQ(p.draws, g_pt_draws[w]);
        if (mask) CHECK_EQ(cd, (uint64_t)p.draws);                           // the coverage sees every draw (the chunks' as chunks)
        if (b & 1) { CHECK(!split || ch.binds > 0); CHECK_EQ(p.cull_both, p.binds); } else CHECK_EQ(p.cull_both, 0);
        if (b & 2) { CHECK(!split || ch.sc1 > 0); CHECK(p.sc1 > 0); CHECK_EQ(p.sc_other, 0); } else CHECK_EQ(p.sc1, 0);
        if (b & 4) { CHECK_EQ(p.ind, p.draws); CHECK_EQ(p.zero, p.draws); CHECK_EQ(p.zero_count_ok, p.draws); } else CHECK_EQ(p.zero, 0);
        if (w && (b & 8)) { CHECK(!split || ch.fs_binds > 0); CHECK(p.fs_binds > 0); CHECK_EQ(p.stub, p.fs_binds); } else CHECK_EQ(p.stub, 0);
        if (b) CHECK_EQ(cc, cd);                                              // every draw of a pass with bits changed
        else if (mask) CHECK_EQ(cc, 0);
    }
}
static int g_pt_r1 = -1;   // [5.15 30.11] DM_VK_NATIVE_REC1 of a paths case (-1: the device lacks multi-draw, as the other cases)
static int g_pt_rn = 1;    // [5.16 30.11] DM_VK_NATIVE_RUNS of a REC1 paths case
static void one_paths(uint32_t mask) {
    if (g_pt_r1 >= 0) { etr_vkn_merge_test_dev(1, 32); etr_vkn_rec1_test_set(g_pt_r1); etr_vkn_runs_test_set(g_pt_rn); }   // (before the programs are built: their merged modules; [5.16] the series)
    if (mask) { char m[16]; snprintf(m, sizeof m, "%#x", mask); setenv("DM_VK_NATIVE_CEIL", m, 1); } else unsetenv("DM_VK_NATIVE_CEIL");
    setenv("DM_VK_NATIVE_PARREC", "0", 1);   // (the install sees the fake main; the test drives the module through its test door)
    setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_VIS_FOLD", "1", 1); setenv("DM_VK_NATIVE_WRAP", "1", 1);
    setenv("DM_VK_NATIVE_WARM", "0", 1); setenv("DM_VK_NATIVE_FBBREAK", "0", 1);
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setup(NULL); prep_p(); tw_setup();
    if (g_pt_m) {   // [5.15 30.11]
        bundle_pc16(); const uint8_t *pm[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, pm); etr_vkn_draw_drain();
        for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    }
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint32_t indirect[5] = {6, 1, 0, 0, 0}; memcpy(g_mem + 0x3100, indirect, 20);
    CHECK_EQ(etr_vkn_ceil_mask(), mask);
    for (int w = 0; w < 2; w++) {
        pt_list[w] = calloc(1, (size_t)(w ? PT_L_OP : PT_L_PRE) + 64);
        *(int32_t *)(pt_list[w] + (w ? PT_L_OP : PT_L_PRE)) = PT_NS;
        pt_ctxarr[w][0] = (uint64_t)(uintptr_t)g_ctx[w ? 7 : 5];
        *(uint64_t *)pt_arg[w] = (uint64_t)(uintptr_t)pt_ctxarr[w];
        *(uint64_t *)(pt_arg[w] + 8) = (uint64_t)(uintptr_t)pt_zero;                       // the drawing-mode flags (byte 8 = 0)
        *(uint64_t *)(pt_arg[w] + (w ? 0xc8 : 0x68)) = (uint64_t)(uintptr_t)pt_list[w];
    }
    // frame 0 serial (a list shorter than _MIN): it arms the fold of both contexts (2.2: the first recording after a quiet stretch draws
    // under conditional blocks, and the mock tracks those as one state at record time - one recording thread only); then 3 split frames
    etr_vkn_parrec_test_set(pt_pre, pt_op, B, 1, PT_K, 1000);
    uint64_t cov0[2][3]; memset(cov0, 0, sizeof cov0);
    pt_frame(0, mask, cov0, 0);
    etr_vkn_parrec_test_set(pt_pre, pt_op, B, 1, PT_K, 8);
    for (int f = 1; f < 4; f++) pt_frame(f, mask, cov0, 1);
    uint64_t ps[4]; etr_vkn_parrec_stats(ps); CHECK_EQ(ps[0], 3); CHECK_EQ(ps[1], 3); CHECK_EQ(ps[3], 0);
    uint64_t ws[64]; memset(ws, 0, sizeof ws); etr_vkn_wrap_stats(ws);
    const char *dd = getenv("DM_VK_NATIVE_DIRECTDRAW");
    fprintf(stderr, "PATHS %#x twins: draws %llu ddraw %llu fused %llu; fold: drawn from a record %llu (draw_fold %llu)\n", mask, (unsigned long long)ws[ETR_WRC_DRAWS],
            (unsigned long long)ws[ETR_WRC_DDRAW], (unsigned long long)ws[ETR_WRC_FUSED], (unsigned long long)etr_vkn_vis_stat("f_one"), (unsigned long long)etr_vkn_draw_stat("draw_fold"));
    CHECK(ws[ETR_WRC_DRAWS] > 0); CHECK_EQ(ws[ETR_WRC_FUSED], ws[ETR_WRC_DRAWS]);
    if (dd && !strcmp(dd, "0")) CHECK_EQ(ws[ETR_WRC_DDRAW], 0); else CHECK_EQ(ws[ETR_WRC_DDRAW], ws[ETR_WRC_DRAWS]);   // the direct path / the fused call
    CHECK(etr_vkn_vis_stat("f_one") > 0);   // (the shading conditions were drawn from their records: the fold path ran)
    etr_vkn_ceil_census(); etr_vkn_parrec_census();
    etr_vkn_parrec_test_stop();
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_paths_0(void) { one_paths(0); }
static void c_paths_pre_cull(void) { one_paths(ETR_CEIL_PRE_CULL); }
static void c_paths_pre_sc1(void) { one_paths(ETR_CEIL_PRE_SC1); }
static void c_paths_pre_zero(void) { one_paths(ETR_CEIL_PRE_ZERO); }
static void c_paths_opq_cull(void) { one_paths(ETR_CEIL_OPQ_CULL); }
static void c_paths_opq_sc1(void) { one_paths(ETR_CEIL_OPQ_SC1); }
static void c_paths_opq_zero(void) { one_paths(ETR_CEIL_OPQ_ZERO); }
static void c_paths_opq_fs(void) { one_paths(ETR_CEIL_OPQ_FS); }
static void c_paths_41(void) { one_paths(0x41); }
static void c_paths_all(void) { one_paths(0xf7); }
static void c_paths_all_dd0(void) { setenv("DM_VK_NATIVE_DIRECTDRAW", "0", 1); one_paths(0xf7); }
static void c_paths_511(void) { one_paths(0x644); }   // [5.11 30.11] the set kept + bare zero draws on every path (chunks on worker threads)
// [5.15 30.11] DM_VK_NATIVE_REC1 on every path of the two passes (the twins, plain draws, the fold, PARREC chunks on worker threads + the
// tail): =1 the same draws a pass, record draws on the chunks too, the validator clean, TSan clean; =2 every record decoded back (0 mismatches)
static void paths_r1(int m) {
    g_pt_r1 = m; g_pt_m = 1; one_paths(0);
    const uint64_t d = etr_vkn_rec1_stat("draws"), o = etr_vkn_rec1_stat("old");
    fprintf(stderr, "PATHSR1 %d: own-loop draws through the record %llu (from a counter record %llu), old path %llu (program not merged %llu, other visibility %llu, "
            "indirect %llu, no pipeline yet %llu); window set binds %llu / would %llu; checked %llu, mismatches %llu\n", m, (unsigned long long)d,
            (unsigned long long)etr_vkn_rec1_stat("fold"), (unsigned long long)o, (unsigned long long)etr_vkn_rec1_stat("old:2"), (unsigned long long)etr_vkn_rec1_stat("old:3"),
            (unsigned long long)etr_vkn_rec1_stat("old:0"), (unsigned long long)etr_vkn_rec1_stat("old:34"), (unsigned long long)etr_vkn_rec1_stat("binds"),
            (unsigned long long)etr_vkn_rec1_stat("shbinds"), (unsigned long long)etr_vkn_rec1_stat("checks"), (unsigned long long)etr_vkn_rec1_stat("bad"));
    CHECK(d > 100); CHECK_EQ(etr_vkn_rec1_stat("bad"), 0);
    if (m == 1) { CHECK(etr_vkn_rec1_stat("binds") < d); CHECK(etr_vkn_rec1_stat("fold") > 0); }
    else { CHECK_EQ(etr_vkn_rec1_stat("checks"), d); CHECK_EQ(etr_vkn_rec1_stat("binds"), 0); }
    etr_vkn_rec1_census();
    // [5.16 30.11] the series on every path (chunks on worker threads + the tail): none lost, =2 none would bind; =1 fewer commands than draws
    fprintf(stderr, "PATHSRN %d/%d: record draws %llu -> commands %llu (series %llu holding %llu, from counter records %llu, longest %llu); ends: pipeline %llu, window %llu, chunk %llu, "
            "binds %llu, buffer %llu, visibility %llu, old path %llu, other %llu; joins checked %llu, bad %llu, lost %llu\n", m, g_pt_rn,
            (unsigned long long)etr_vkn_runs_stat("draws"), (unsigned long long)etr_vkn_runs_stat("cmds"), (unsigned long long)etr_vkn_runs_stat("series"),
            (unsigned long long)etr_vkn_runs_stat("sdraws"), (unsigned long long)etr_vkn_runs_stat("fold"), (unsigned long long)etr_vkn_runs_stat("longest"),
            (unsigned long long)etr_vkn_runs_stat("end:0"), (unsigned long long)etr_vkn_runs_stat("end:1"), (unsigned long long)etr_vkn_runs_stat("end:2"),
            (unsigned long long)etr_vkn_runs_stat("end:3"), (unsigned long long)etr_vkn_runs_stat("end:4"), (unsigned long long)etr_vkn_runs_stat("end:5"),
            (unsigned long long)etr_vkn_runs_stat("end:6"), (unsigned long long)etr_vkn_runs_stat("end:7"), (unsigned long long)etr_vkn_runs_stat("joins"),
            (unsigned long long)etr_vkn_runs_stat("bad"), (unsigned long long)etr_vkn_runs_stat("lost"));
    CHECK_EQ(etr_vkn_runs_stat("lost"), 0); CHECK_EQ(etr_vkn_runs_stat("bad"), 0);
    if (m == 1 && g_pt_rn) { CHECK_EQ(etr_vkn_runs_stat("draws"), d); CHECK(etr_vkn_runs_stat("cmds") < d); CHECK(etr_vkn_runs_stat("series") > 0); }
    if (m == 1 && g_pt_rn == 2) CHECK(etr_vkn_runs_stat("joins") > 0);
    if (m == 1 && g_pt_rn) etr_vkn_runs_census();
}
static void c_paths_r1(void) { paths_r1(1); }
static void c_paths_r1v(void) { paths_r1(2); }
static void c_paths_r1_rn2(void) { g_pt_rn = 2; paths_r1(1); }   // [5.16 30.11]
static void c_paths_r1_rn0(void) { g_pt_rn = 0; paths_r1(1); }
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
        {c_sort, "c_sort", "CEIL sort: draws 16"},
        {c_keep, "c_keep", "the program set kept when only its offsets change"}, {c_bare, "c_bare", "zero draws bind nothing"},   // [5.11 30.11]
        {c_bare_alone, "c_bare_alone", "0x400 without a zero bit"}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) {
        CHECK(run(k[i].fn, k[i].name, out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        HAS(k[i].line);
        const char *c = strstr(out, "CEIL "); if (c) printf("%.*s\n", (int)strcspn(c, "\n"), c);
    }
    // [5.1b 30.11] every recording path (twins direct / fused, plain, the fold, PARREC chunks + tail): each bit reaches all draws of its pass
    struct { void (*fn)(void); const char *name, *line; } pk[] = {
        {c_paths_0, "c_paths_0", "PATHS 0 twins"}, {c_paths_pre_cull, "c_paths_pre_cull", "coverage [5.1b]"}, {c_paths_pre_sc1, "c_paths_pre_sc1", "coverage [5.1b]"},
        {c_paths_pre_zero, "c_paths_pre_zero", "coverage [5.1b]"}, {c_paths_opq_cull, "c_paths_opq_cull", "coverage [5.1b]"}, {c_paths_opq_sc1, "c_paths_opq_sc1", "coverage [5.1b]"},
        {c_paths_opq_zero, "c_paths_opq_zero", "coverage [5.1b]"}, {c_paths_opq_fs, "c_paths_opq_fs", "coverage [5.1b]"}, {c_paths_41, "c_paths_41", "coverage [5.1b]"},
        {c_paths_all, "c_paths_all", "coverage [5.1b]"}, {c_paths_all_dd0, "c_paths_all_dd0", "coverage [5.1b]"}, {c_paths_511, "c_paths_511", "coverage [5.1b]"},
        {c_paths_r1, "c_paths_r1", "PATHSR1 1"}, {c_paths_r1v, "c_paths_r1v", "PATHSR1 2"},   // [5.15 30.11]
        {c_paths_r1_rn2, "c_paths_r1_rn2", "[vkn] runs [5.16]/10s (RUNS=2"}, {c_paths_r1_rn0, "c_paths_r1_rn0", "PATHSRN 1/0"}};   // [5.16 30.11]
    for (unsigned i = 0; i < sizeof pk / sizeof *pk; i++) {
        CHECK(run(pk[i].fn, pk[i].name, out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        HAS(pk[i].line);
        if (i && strncmp(pk[i].name, "c_paths_r1", 10)) { CHECK(strstr(out, "coverage [5.1b]") != NULL); CHECK(strstr(out, "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91[vkn] ceil [5.1] (") == NULL); }   // (no pass left short: not red)
        for (const char *c = out; (c = strstr(c, "PATHS ")); c++) if (strstr(c, " f3 ") && strstr(c, " f3 ") < strchr(c, '\n')) printf("%.*s\n", (int)strcspn(c, "\n"), c);
        const char *l = strstr(out, "coverage [5.1b]"); if (l) printf("  %.*s\n", (int)strcspn(l, "\n"), l);
        const char *r1 = strstr(out, "PATHSR1"); if (r1) printf("  %.*s\n", (int)strcspn(r1, "\n"), r1);   // [5.15 30.11]
        const char *rn = strstr(out, "PATHSRN"); if (rn) printf("  %.*s\n", (int)strcspn(rn, "\n"), rn);   // [5.16 30.11]
    }
    if (g_fails) { printf("etr_vkn_ceil_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_ceil_test: %d checks passed\n", g_checks);
    return 0;
}
