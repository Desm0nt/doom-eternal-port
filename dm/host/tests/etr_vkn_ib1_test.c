// [ETERNAL route B 5.12 30.11] Host test of DM_VK_NATIVE_IB1 (hle_etr_vkn_draw.c: ib1_plan, draw_body, emit_core, fold_rec) on the whole
// route-B draw stack of etr_vkn_draw_test.c (included: its fake main image, bundles, HLE, the mock Vulkan with its journal + validator).
// A frame like the phone's: the pre-pass (context 5) with "в" brackets of 16- and 32-bit draws at moving offsets of one index buffer;
// OPAQUE (context 7) with draws under the brackets' conditions (DM_VK_NATIVE_VIS=3: from frame 1 drawn from the VIS_FOLD records), plain
// draws at 24 offsets of the same buffer, an indirect draw (the engine's record: its firstIndex counts from the bound offset), 32-bit draws,
// a byte-index draw (widened into the ring). Three frames each at IB1=0, 1 and 2 (child processes):
//   - what every draw reads is the SAME list at 0, 1 and 2: per draw the index buffer, the bytes of its indices (bound offset + firstIndex x
//     size, count - for a draw from a record: the record's count / firstIndex), its vertexOffset; and every other command of the two
//     buffers (their sequence, the draws' counts / instances) is the same;
//   - IB1=1 binds the index buffer far fewer times (once a buffer and type, the indirect draw at its own offset); =2 binds as 0 and counts
//     the binds =1 would make (= =1's), first indices checked, 0 mismatches; the validator stays clean.
// Build + run: dm/host/tests/etr_vkn_test.sh (ETR_ONLY=etr_vkn_ib1_test for this one).
#define main etr_vkn_draw_test_main
#include "etr_vkn_draw_test.c"
#undef main

enum { IB16 = 0x6000, IB32 = 0x6400, IB8 = 0x6600, NPLAIN = 24, NCOND = 6 };
typedef struct { int draws, ind, binds, nev; uint64_t h, ops; } ib_scan;   // nev / ops: the other commands (count, op sequence + draw counts)
static uint64_t ib_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
// what cb's draws read since g_since (the events copied under the journal's lock, the objects looked up after it)
static void scan_ib(VkCommandBuffer cb, ib_scan *o) {
    enum { MAXE = 4096 }; static mk_ev ev[MAXE]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = g_since; s < mk_seq && n < MAXE; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->cb == cb) ev[n++] = *e; }
    pthread_mutex_unlock(&mk_mu);
    uint64_t ib_buf = 0, ib_off = 0; uint32_t ib_t = 0; int have = 0;
    for (int k = 0; k < n; k++) {
        const mk_ev *e = &ev[k];
        if (e->op == MK_E_BIND_IB) { ib_buf = e->a[0]; ib_off = e->off[0]; ib_t = e->u[0]; have = 1; o->binds++; continue; }
        o->nev++; o->ops = ib_mix(o->ops, (uint64_t)e->op);
        if (e->op == MK_E_DRAW_IDX) { o->ops = ib_mix(o->ops, e->u[0]); o->ops = ib_mix(o->ops, e->u[1]); o->ops = ib_mix(o->ops, e->u[4]); }   // (not firstIndex: it moves)
        if (e->op != MK_E_DRAW_IDX) continue;
        o->draws++;
        uint32_t cnt = e->u[0], fi = e->u[2], vo = e->u[3];
        if (e->u[5] == 20) {   // (the test's vkCmdDrawIndexedIndirect: one record at a[3] + off[0])
            o->ind++;
            mk_obj *b = mk_obj_of(e->a[3]); const uint32_t *w = b && b->cpu ? (const uint32_t *)(const void *)((const uint8_t *)b->cpu + e->off[0]) : NULL;
            if (!w) { o->h = ib_mix(o->h, 0xbad0); continue; }
            cnt = w[0]; fi = w[2]; vo = w[3];
        }
        if (!have) { o->h = ib_mix(o->h, 0xbad1); continue; }
        const uint64_t isz = ib_t == (uint32_t)VK_INDEX_TYPE_UINT32 ? 4 : 2, at = ib_off + (uint64_t)fi * isz, nb = (uint64_t)cnt * isz;
        mk_obj *bo = mk_obj_of(ib_buf);
        o->h = ib_mix(o->h, mk_jr_hnd(ib_buf)); o->h = ib_mix(o->h, isz); o->h = ib_mix(o->h, cnt); o->h = ib_mix(o->h, vo);
        if (!bo || !bo->cpu || at + nb > bo->size) { o->h = ib_mix(o->h, 0xbad2); continue; }
        o->h = mk_jr_bytes(o->h, (const uint8_t *)bo->cpu + at, nb);
    }
}
static void frame_ib(int slot, ib_scan *p5, ib_scan *p7) {   // (scanned before the submits: with mk_jr_on the log starts again once nothing records)
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    void *c7 = cbuf(7, slot), *c5 = cbuf(5, slot);
    g_cb7 = etr_vkn_rec_cb(etr_vkn_rec_cur(c7)); g_cb5 = etr_vkn_rec_cb(etr_vkn_rec_cur(c5));
    const NVNbufferRange v0 = {A(0x2000), 64 * 16};
    // DEPTH_OCCLUSION: brackets of program B (the "в" writer), 16- and 32-bit draws at moving offsets
    engine_cache(5, NULL, &g_tex[CTX_N], 0x4000); setrt(c5, NULL, &g_tex[CTX_N]);
    bind_prog(c5, g_prog[1]);
    const NVNbufferRange b1 = {A(0x1500), 256}; bind_ubos(c5, NVN_SHADER_STAGE_VERTEX, 1, 1, &b1);
    bind_vbs(c5, 0, 1, &v0);
    for (int s = 0; s < NCOND; s++) {
        reset_c(c5);
        if (s & 1) draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(IB32 + 12 * (uint64_t)s)); else draw_el(c5, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(IB16 + 12 * (uint64_t)s));
        report_c(c5, A(SURF) + 32 * (uint64_t)s);
    }
    // OPAQUE: program A; the draws under the brackets' conditions, plain draws at 24 offsets, an indirect draw, 32-bit draws, a byte draw
    engine_cache(7, &g_tex[7], &g_tex[CTX_N], 0x4000); setrt(c7, &g_tex[7], &g_tex[CTX_N]);
    bind_prog(c7, g_prog[0]);
    const NVNbufferRange vs[3] = {{A(0x1100), 256}, {A(0x1200), 256}, {A(0x1300), 256}}, fs[2] = {{A(0x1000), 256}, {A(0x1400), 256}};
    bind_ubos(c7, NVN_SHADER_STAGE_VERTEX, 0, 3, vs); bind_ubos(c7, NVN_SHADER_STAGE_FRAGMENT, 0, 2, fs);
    bind_ubo(c7, NVN_SHADER_STAGE_VERTEX, 8, A(0x1800), 16); bind_vbs(c7, 0, 1, &v0);
    for (int s = 0; s < NCOND; s++) { cond_c(c7, A(SURF) + 32 * (uint64_t)s); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(IB16 + 12 * (uint64_t)(s + 3))); }
    enable_c(c7, 1);
    for (int k = 0; k < NPLAIN; k++) { const uint32_t d[4] = {(uint32_t)k, 1, 2, 3}; update_ubo(c7, A(0x1800), 16, 0, 16, d); draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(IB16 + 12 * (uint64_t)k)); }
    draw_ind(c7, A(IB16 + 24), A(0x3100));   // the engine's record {6, 1, 0, 0, 0}: its indices from the draw's address
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(IB16 + 36));
    for (int k = 0; k < 4; k++) draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_INT, 3, A(IB32 + 12 * (uint64_t)k));
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_BYTE, 6, A(IB8));
    draw_el(c7, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, A(IB16 + 60));
    memset(p5, 0, sizeof *p5); memset(p7, 0, sizeof *p7);
    scan_ib(g_cb5, p5); scan_ib(g_cb7, p7);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    swait(&g_frame_sync[slot], UINT64_MAX);
}
static void one(int mode) {
    char m[8]; snprintf(m, sizeof m, "%d", mode); setenv("DM_VK_NATIVE_IB1", m, 1);
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    setup(NULL);
    *(uint64_t *)(B + 0x76a2978) = A(SURF);
    for (int k = 0; k < 128; k++) ((uint16_t *)(g_mem + IB16))[k] = (uint16_t)((k * 7 + 3) % 64);
    for (int k = 0; k < 64; k++) ((uint32_t *)(g_mem + IB32))[k] = (uint32_t)((k * 5 + 1) % 64);
    for (int k = 0; k < 16; k++) g_mem[IB8 + k] = (uint8_t)((k * 3) % 64);
    uint64_t h = 0x1b1, jr = 0x77; int draws = 0, ind = 0, binds = 0, nevs = 0;
    for (int f = 0; f < 3; f++) {
        ib_scan p5, p7;
        g_since = mk_seq; frame_ib(f & 1, &p5, &p7);
        CHECK_EQ(p5.draws, NCOND); CHECK_EQ(p7.draws, NCOND + NPLAIN + 1 + 1 + 4 + 2);
        h = ib_mix(ib_mix(h, p5.h), p7.h); draws += p5.draws + p7.draws; ind += p5.ind + p7.ind; binds += p5.binds + p7.binds;
        jr = ib_mix(ib_mix(jr, p5.ops), p7.ops); jr = ib_mix(jr, (uint64_t)(p5.nev + p7.nev)); nevs += p5.nev + p7.nev;
        fprintf(stderr, "IBF %d f%d: pre draws %d binds %d; opaque draws %d (from records %d) binds %d\n", mode, f, p5.draws, p5.binds, p7.draws, p7.ind, p7.binds);
    }
    const uint32_t njr = (uint32_t)nevs;
    etr_vkn_draw_census();
    fprintf(stderr, "IB1 %d: draws %d (from records %d) binds %d reads %016llx journal %016llx (%u commands) fi %llu old %llu would %llu cmp %llu mis %llu\n", mode, draws, ind, binds,
            (unsigned long long)h, (unsigned long long)jr, njr, (unsigned long long)etr_vkn_draw_stat("ib1_fi"), (unsigned long long)etr_vkn_draw_stat("ib1_old"),
            (unsigned long long)etr_vkn_draw_stat("ib1_would"), (unsigned long long)etr_vkn_draw_stat("ib1_cmp"), (unsigned long long)etr_vkn_draw_stat("ib1_mis"));
    CHECK(etr_vkn_vis_stat("f_one") > 0);   // (the shading conditions were drawn from their records: the fold path ran)
    CHECK_EQ(etr_vkn_draw_stat("ib1_mis"), 0);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void c_0(void) { one(0); }
static void c_1(void) { one(1); }
static void c_2(void) { one(2); }
typedef struct { int draws, ind, binds; unsigned long long reads, jr, fi, would; } ib_res;
static int parse(const char *out, int mode, ib_res *r) {
    char key[16]; snprintf(key, sizeof key, "IB1 %d: ", mode);
    const char *l = strstr(out, key); if (!l) return 0;
    unsigned njr = 0, old = 0, cmp = 0, mis = 0;
    return sscanf(l + strlen(key), "draws %d (from records %d) binds %d reads %llx journal %llx (%u commands) fi %llu old %u would %llu cmp %u mis %u",
                  &r->draws, &r->ind, &r->binds, &r->reads, &r->jr, &njr, &r->fi, &old, &r->would, &cmp, &mis) == 11;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mk_dyn_check = 1;
    static char out[1 << 21];
    ib_res r[3]; memset(r, 0, sizeof r);
    void (*fn[3])(void) = {c_0, c_1, c_2};
    for (int m = 0; m < 3; m++) {
        char nm[8]; snprintf(nm, sizeof nm, "c_%d", m);
        CHECK(run(fn[m], nm, out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        CHECK(parse(out, m, &r[m]));
        const char *l = strstr(out, "IB1 "); if (l) printf("%.*s\n", (int)strcspn(l, "\n"), l);
        if (m) HAS("[vkn] ib1 [5.12] (DM_VK_NATIVE_IB1=");
        if (m == 2) HAS("[vkn] ib1 [5.12] verify: binds =1 would make");
    }
    // the same reads and the same journal in every mode
    CHECK(r[0].draws > 0); CHECK_EQ(r[1].draws, r[0].draws); CHECK_EQ(r[2].draws, r[0].draws); CHECK_EQ(r[1].ind, r[0].ind); CHECK(r[0].ind > 0);
    CHECK(r[0].reads == r[1].reads); CHECK(r[0].reads == r[2].reads);
    CHECK(r[0].jr == r[1].jr); CHECK(r[0].jr == r[2].jr);
    // the binds: =1 far fewer; =2 binds as 0 and counts =1's
    CHECK_EQ(r[2].binds, r[0].binds); CHECK(r[1].binds * 3 < r[0].binds);
    CHECK_EQ(r[0].fi, 0); CHECK(r[1].fi > 0); CHECK_EQ(r[2].fi, r[1].fi);
    CHECK_EQ((long long)r[2].would, (long long)r[1].binds);
    printf("binds: IB1=0 %d, =1 %d, =2 %d (=1 would %llu)\n", r[0].binds, r[1].binds, r[2].binds, r[2].would);
    if (g_fails) { printf("etr_vkn_ib1_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_ib1_test: %d checks passed\n", g_checks);
    return 0;
}
