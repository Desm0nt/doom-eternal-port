// [ETERNAL route B, roadmap 4.4 29.11] Host test of DM_VK_NATIVE_LIGHT1 (dm/host/hle_etr_vkn_light1.c) alone:
//   1. the words: the complement of every stencil compare (the light passes exactly where the fog draw does not, for every reference /
//      mask / stencil value), the =3 rules on the state words (vkn_pso_decode, the real one);
//   2. the picture: a CPU model of the two passes (light into every pixel, then the fog draw where its stencil test passes) against the
//      merged stream of =3 (the light with the complement test, then the fog draw) on random stencil buffers / references / masks /
//      compares - bit for bit; and the cases the rules refuse (a blending fog draw) do differ in the model;
//   3. the stream: a model of the pass layer (begin / end / the flush hook / a held dependency run right after the end) and of the draw
//      path's order (pre -> the pass -> take or record) gives, per mode, the journal of what reaches the command buffer: =1 the light and
//      the fog in one pass with the barrier after it, =3 the variant, =2 the stream of =0, and every refusal the stream of =0.
// Build + run: dm/host/tests/etr_vkn_test.sh (plain, ASan, TSan).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn_light1.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define CHECK_STR(a, b) do { g_checks++; if (strcmp((a), (b))) { g_fails++; fprintf(stdout, "FAIL %s:%d: journal \"%s\", want \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

// ---------------------------------------------------------------- the model of the pass layer and the recorder
struct vkn_rp_rec { int open, ctx; uint32_t pdraws; uint64_t work; void (*hf)(VkCommandBuffer, void *); void *hu; VkCommandBuffer cb; uint32_t n; vkn_rp_att c[VKN_RP_COLORS], d; int has_d; };
struct etr_vkn_rec { vkn_rp_rec rp; VkCommandBuffer cb; };
static char g_j[4096]; static size_t g_jn;
static void jr(const char *s) { g_jn += (size_t)snprintf(g_j + g_jn, sizeof g_j - g_jn, "%s%s", g_jn ? " " : "", s); }
static void jreset(void) { g_j[0] = 0; g_jn = 0; }
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r) { return r ? &r->rp : NULL; }
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { return r ? r->cb : VK_NULL_HANDLE; }
int vkn_rp_hold(vkn_rp_rec *r, void (*fn)(VkCommandBuffer, void *), void *u) { if (!r || !r->open || !fn || r->hf) return 0; r->hf = fn; r->hu = u; return 1; }
int vkn_rp_held(const vkn_rp_rec *r) { return r && r->hf; }
uint64_t vkn_rp_work(const vkn_rp_rec *r) { return r ? r->work : 0; }
uint32_t vkn_rp_pass_draws(const vkn_rp_rec *r) { return r && r->open ? r->pdraws : 0; }
int vkn_rp_is_open(const vkn_rp_rec *r) { return r && r->open; }
int vkn_rp_note_no_ds_write(vkn_rp_rec *r) { (void)r; return 0; }   // [5.3в] (the model has no FBDEPTH: etr_vkn_light1_flow_test runs the real pass layer)
int vkn_rp_last_end(const vkn_rp_rec *r, int *fb) { (void)r; if (fb) *fb = 0; return VKN_RP_WHY_OTHER; }
static void end(vkn_rp_rec *r) {
    if (!r->open) return;
    etr_vkn_light1_flush(r->ctx);   // (the flush hook: the sort's, which calls light1 first)
    jr("E"); r->open = 0; r->pdraws = 0;
    if (r->hf) { void (*f)(VkCommandBuffer, void *) = r->hf; void *u = r->hu; r->hf = NULL; f(r->cb, u); }
}
void vkn_rp_outside_why(vkn_rp_rec *r, int why) { (void)why; r->work++; end(r); }
void vkn_rp_outside(vkn_rp_rec *r) { vkn_rp_outside_why(r, VKN_RP_WHY_OTHER); }
int vkn_rp_inside(vkn_rp_rec *r, vkn_rp_info *info) { (void)info; if (!r->open) { r->open = 1; r->work++; r->pdraws = 0; jr("B"); } r->pdraws++; return 0; }
int vkn_rp_cur(const vkn_rp_rec *r, uint32_t *n, vkn_rp_att *col, vkn_rp_att *dep, int *has_d) { *n = r->n; memcpy(col, r->c, sizeof r->c); *dep = r->d; *has_d = r->has_d; return 0; }
void vkn_rp_targets(vkn_rp_rec *r, uint32_t n, const vkn_rp_att *c, const vkn_rp_att *d) { end(r); r->n = n; memcpy(r->c, c, sizeof *c * n); r->has_d = d && d->img; if (d) r->d = *d; }
void vkn_rp_clear_color(vkn_rp_rec *r, uint32_t i, const VkClearColorValue *v, uint32_t m) { (void)r; (void)i; (void)v; (void)m; }
int vkn_rp_use(vkn_img *im) { (void)im; return 0; }
VkImageLayout vkn_rp_rest(const vkn_img *im) { (void)im; return VK_IMAGE_LAYOUT_GENERAL; }
void vkn_cmd_dep(VkCommandBuffer cb, const vkn_dep *d) { (void)cb; jr(d->src_stage == 0x77 ? "D" : "D?"); }
const vkn_dev *vkn_device(void) { return NULL; }   // (=2: no device here - the comparison is refused and counted, the stream is what is checked)
int etr_vkn_sort_hooked(void) { return 1; }
uint64_t etr_vkn_frame_presents(void) { return 0; }
enum { P_LIGHT = 0x111, P_FOG = 0x222, P_VAR = 0x333, P_OTHER = 0x444 };
static etr_vkn_dynv g_vdv; static uint64_t g_vword; static int g_builds;
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int fi) {
    (void)ctx; (void)cb; (void)first; (void)fi;
    const uintptr_t k = (uintptr_t)p->pipe;
    jr(k == P_LIGHT ? "L" : k == P_FOG ? "F" : k == P_VAR ? "V" : "?");
    if (k == P_VAR) g_vdv = p->dv;
    return 0;
}
void etr_vkn_draw_emit_end(int ctx) { (void)ctx; }
static VkPipeline fake_get(const vkn_pso_key *k, const vkn_pso_src *s, int *built, uint64_t *ns) { (void)s; g_vword = k->word; g_builds++; if (built) *built = 1; if (ns) *ns = 0; return (VkPipeline)(uintptr_t)P_VAR; }

// ---------------------------------------------------------------- the draw path's order
static const uint64_t LKEY = 0x4d47d50a08522a1cull, FKEY = 0xd4f5bd4c496610c3ull;
// the words of the rtdump (f37e-r28-map.log): light 000c000000008040 (no depth / stencil test, no blend), fog 000000500000c040 (stencil EQUAL, depth ALWAYS)
static const uint64_t LWORD = 0x000c000000008040ull, FWORD = 0x000000500000c040ull;
static void draw(etr_vkn_rec *r, int ctx, uint64_t key, uint64_t word, int reads, int count, const etr_vkn_dynv *dv) {
    etr_vkn_l1_draw d; memset(&d, 0, sizeof d);
    d.fs_key = key; d.word = word; d.count = count; d.reads_colour = reads;
    const int l1 = etr_vkn_light1_pre(ctx, r, r->cb, &d);
    vkn_rp_inside(&r->rp, NULL);
    if (l1) {
        etr_vkn_pkt q; memset(&q, 0, sizeof q);
        q.pipe = (VkPipeline)(uintptr_t)(key == LKEY ? P_LIGHT : key == FKEY ? P_FOG : P_OTHER); q.count = (uint32_t)count; if (dv) q.dv = *dv;
        vkn_pso_key pk; memset(&pk, 0, sizeof pk); pk.word = vkn_pso_key_word(word, 2, 3); pk.nrt = 2; pk.fmt[0] = pk.fmt[1] = 1; pk.depth_fmt = 0x35;
        static const VkShaderModule mods[5];
        const etr_vkn_state_bind b = {.layout = (VkPipelineLayout)(uintptr_t)0x10, .mod = mods};
        const vkn_rp_info pi = {.rp = (VkRenderPass)(uintptr_t)0x20, .ncolor = 2, .w = 1280, .h = 720};
        if (etr_vkn_light1_take(ctx, r, r->cb, &q, &pk, &b, &pi)) return;
        etr_vkn_light1_flush(ctx);   // (the draw path before a draw it records itself)
    }
    jr(key == LKEY ? "l" : key == FKEY ? "f" : "n");   // recorded by the draw path itself
}
static void barrier(etr_vkn_rec *r, int ctx) {
    const vkn_dep d = {0x77, 0x77, 1, 1, 0};
    if (etr_vkn_light1_barrier(ctx, r, r->cb, &d)) return;
    vkn_rp_outside_why(&r->rp, VKN_RP_WHY_BARRIER); vkn_cmd_dep(r->cb, &d); etr_vkn_light1_dep_done(ctx, r);
}
static void dispatch(etr_vkn_rec *r) { vkn_rp_outside_why(&r->rp, VKN_RP_WHY_DISPATCH); jr("C"); }
static etr_vkn_rec *mkrec(int ctx) { static etr_vkn_rec rr[4]; etr_vkn_rec *r = &rr[ctx & 3]; memset(r, 0, sizeof *r); r->rp.ctx = ctx; r->cb = r->rp.cb = (VkCommandBuffer)(uintptr_t)(0x900 + ctx); return r; }
static etr_vkn_dynv dyn(uint32_t ref, uint32_t cmp) {
    etr_vkn_dynv v; memset(&v, 0, sizeof v);
    v.vp = (VkViewport){0, 720, 1280, -720, 0, 1}; v.sc = (VkRect2D){{0, 0}, {1280, 720}};
    v.ref[0] = v.ref[1] = ref; v.cmp[0] = v.cmp[1] = cmp; v.wr[0] = v.wr[1] = 0xff;
    return v;
}
// the context of the heavy spot: the fog volumes (compute), a barrier, the light, the engine barrier, the fog application, the next barrier
static void frame(etr_vkn_rec *r, int ctx, int reads) {
    const etr_vkn_dynv ld = dyn(0, 0xff), fd = dyn(0x40, 0x40);
    dispatch(r); barrier(r, ctx);
    draw(r, ctx, LKEY, LWORD, 0, 3, &ld);
    barrier(r, ctx);
    draw(r, ctx, FKEY, FWORD, reads, 3, &fd);
    barrier(r, ctx);
}
static void test_stream(void) {
    etr_vkn_light1_test_pso(fake_get);
    const char *want[4] = {"C D B l E D B f E D", "C D B L F E D D", "C D B L E D B F E D", "C D B V F E D D"};
    for (int m = 0; m < 4; m++) {
        etr_vkn_light1_test_reset(m); jreset();
        etr_vkn_rec *r = mkrec(9); frame(r, 9, 0); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, want[m]);
        if (m == 1 || m == 3) { CHECK_EQ(etr_vkn_light1_stat("join"), 1); CHECK_EQ(etr_vkn_light1_stat("bar"), 1); CHECK_EQ(etr_vkn_light1_stat("skip"), m == 3); }
        if (m == 2) CHECK_EQ(etr_vkn_light1_stat("vf_fail"), 1);   // (no device: not compared - the stream of =0 all the same)
        if (m == 3) {   // the variant: the complement of the fog's EQUAL (NOTEQUAL, index 6) with the fog's reference / masks
            vkn_pso_nvn n; vkn_pso_decode(g_vword, &n);
            CHECK_EQ(n.stencil_test, 1); CHECK_EQ(n.stencil_func, 6); CHECK_EQ(n.sfail, 1); CHECK_EQ(n.szfail, 1); CHECK_EQ(n.szpass, 1);
            CHECK_EQ(g_vdv.ref[0], 0x40); CHECK_EQ(g_vdv.cmp[0], 0x40); CHECK_EQ(g_vdv.ref[1], 0x40);
        }
    }
    // refusals: each one is the stream of =0 (the light where it was, the pass ended by the barrier right there)
    etr_vkn_light1_test_reset(ETR_L1_SKIP); jreset();
    { etr_vkn_rec *r = mkrec(9); frame(r, 9, 1); vkn_rp_outside(&r->rp); }   // the fog reads a colour target of the pass
    CHECK_STR(g_j, "C D B L E D B f E D"); CHECK_EQ(etr_vkn_light1_stat("r8"), 1);
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    { etr_vkn_rec *r = mkrec(9); frame(r, 9, -1); vkn_rp_outside(&r->rp); }   // not known (no memo): as a read
    CHECK_STR(g_j, "C D B L E D B f E D");
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    {   // another draw after the barrier: the light, the end, the barrier, then the draw in a pass of its own
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff);
        dispatch(r); barrier(r, 9); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); draw(r, 9, 0x1234, 0, 0, 3, NULL); barrier(r, 9); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "C D B L E D B n E D"); CHECK_EQ(etr_vkn_light1_stat("r7"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    {   // work after the last barrier (a dispatch): the barrier is not held - two passes as before
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff), fd = dyn(0x40, 0x40);
        barrier(r, 9); dispatch(r); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); draw(r, 9, FKEY, FWORD, 0, 3, &fd); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D C B L E D B f E"); CHECK_EQ(etr_vkn_light1_stat("r5"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    {   // the light and the fog without a barrier between: one pass as before (nothing held)
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff), fd = dyn(0x40, 0x40);
        barrier(r, 9); draw(r, 9, LKEY, LWORD, 0, 3, &ld); draw(r, 9, FKEY, FWORD, 0, 3, &fd); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D B L F E"); CHECK_EQ(etr_vkn_light1_stat("bar"), 0);
    }
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    {   // the light not first in its pass: recorded by the draw path (nothing held)
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff);
        barrier(r, 9); draw(r, 9, 0x1234, 0, 0, 3, NULL); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D B n l E D"); CHECK_EQ(etr_vkn_light1_stat("r2"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_JOIN); jreset();
    {   // the recording ends after the light: emitted at the pass end (the flush hook), the held barrier after it
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff);
        barrier(r, 9); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D B L E D"); CHECK_EQ(etr_vkn_light1_stat("emit_flush"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_SKIP); jreset();
    {   // =3, a fog draw that blends: one pass, the light as recorded (the words refuse the complement)
        etr_vkn_rec *r = mkrec(9); const etr_vkn_dynv ld = dyn(0, 0xff), fd = dyn(0x40, 0x40);
        barrier(r, 9); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); draw(r, 9, FKEY, FWORD | 1, 0, 3, &fd); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D B L F E D"); CHECK_EQ(etr_vkn_light1_stat("w2"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_SKIP); jreset();
    {   // =3, front / back reference differ: one pass, the light as recorded
        etr_vkn_rec *r = mkrec(9); etr_vkn_dynv ld = dyn(0, 0xff), fd = dyn(0x40, 0x40); fd.ref[1] = 0x41;
        barrier(r, 9); draw(r, 9, LKEY, LWORD, 0, 3, &ld); barrier(r, 9); draw(r, 9, FKEY, FWORD, 0, 3, &fd); vkn_rp_outside(&r->rp);
        CHECK_STR(g_j, "D B L F E D"); CHECK_EQ(etr_vkn_light1_stat("dyn"), 1);
    }
    etr_vkn_light1_test_reset(ETR_L1_OFF); jreset();
    { etr_vkn_rec *r = mkrec(9); frame(r, 9, 0); vkn_rp_outside(&r->rp); CHECK_EQ(etr_vkn_light1_stat("taken"), 0); }
    etr_vkn_light1_test_pso(NULL);
}

// ---------------------------------------------------------------- the words and the picture
static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }
static uint64_t fog_word(uint32_t idx) { return idx ? (uint64_t)idx << 36 | 0xc040ull : 0xc040ull; }   // (func index 0 + KEEP = no stencil test)
static void test_words(void) {
    for (uint32_t idx = 0; idx < 8; idx++) {   // every compare: the light's complement passes exactly where the fog's does not
        const uint64_t fw = fog_word(idx), cw = etr_vkn_light1_cword(LWORD, fw);
        vkn_pso_nvn f, c; vkn_pso_decode(fw, &f); vkn_pso_decode(cw, &c);
        const uint32_t ffn = f.stencil_test ? f.stencil_func : 8, cfn = c.stencil_test ? c.stencil_func : 8;
        CHECK(c.sfail == 1 && c.szfail == 1 && c.szpass == 1);
        CHECK_EQ(c.depth_test, 0); CHECK_EQ(c.blend_en, 0); CHECK_EQ(c.depth_write, 0);   // (the light's other state is kept)
        int bad = 0;
        for (int k = 0; k < 20000; k++) {
            const uint32_t ref = rnd() & 0xff, mask = rnd() & 0xff, s = rnd() & 0xff;
            if (etr_vkn_light1_stencil_pass(ffn, ref, mask, s) == etr_vkn_light1_stencil_pass(cfn, ref, mask, s)) bad++;
        }
        CHECK_EQ(bad, 0);
    }
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD), ETR_L1_W_OK);
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD | 1ull << 36, FWORD), ETR_L1_W_LSTENCIL);
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD | 1), ETR_L1_W_FBLEND);
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD | 1ull << 8), ETR_L1_W_FMASK);
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD & ~(3ull << 13)), ETR_L1_W_FDEPTH);   // (LEQUAL)
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD | 1ull << 51), ETR_L1_W_OK);          // (depth test off)
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD | 2ull << 45), ETR_L1_W_FOPS);
    CHECK_EQ(etr_vkn_light1_words_ok(LWORD, FWORD & ~(1ull << 15)), ETR_L1_W_FRASTER);   // (culls)
}
// The two streams on one picture: separate = light into every pixel (its own tests: none), then the fog draw where its stencil test passes
// (a full write, or - the refused case - an additive blend); merged = the light with the complement test, then the fog draw.
static void test_picture(void) {
    enum { W = 64, H = 48 };
    static uint8_t sten[W * H]; static uint32_t a[W * H], b[W * H];
    int cases = 0, differ_blend = 0;
    for (int t = 0; t < 400; t++) {
        const uint32_t idx = rnd() & 7, ref = rnd() & 0xff, mask = (t & 3) ? rnd() & 0xff : 0xff;
        const uint64_t fw = fog_word(idx), cw = etr_vkn_light1_cword(LWORD, fw);
        vkn_pso_nvn f, c; vkn_pso_decode(fw, &f); vkn_pso_decode(cw, &c);
        const uint32_t ffn = f.stencil_test ? f.stencil_func : 8, cfn = c.stencil_test ? c.stencil_func : 8;
        for (int p = 0; p < W * H; p++) { sten[p] = (uint8_t)(rnd() & ((t & 1) ? 0xff : 0x41)); a[p] = b[p] = 0xdead0000u | (uint32_t)p; }   // (the targets' old texels)
        for (int blend = 0; blend < 2; blend++) {
            for (int p = 0; p < W * H; p++) {
                const uint32_t light = 0x10000000u ^ (uint32_t)p * 2654435761u, fog = 0x20000000u ^ (uint32_t)p * 40503u;
                uint32_t x = a[p] = 0xdead0000u | (uint32_t)p, y = 0xdead0000u | (uint32_t)p;
                x = light; if (etr_vkn_light1_stencil_pass(ffn, ref, mask, sten[p])) x = blend ? x + fog : fog;   // separate
                if (etr_vkn_light1_stencil_pass(cfn, ref, mask, sten[p])) y = light;                             // merged (=3)
                if (etr_vkn_light1_stencil_pass(ffn, ref, mask, sten[p])) y = blend ? y + fog : fog;
                a[p] = x; b[p] = y;
            }
            const int eq = !memcmp(a, b, sizeof a);
            if (!blend) { CHECK(eq); cases++; }
            else if (!eq) differ_blend++;   // (a blending fog draw needs the light under it: the words refuse it)
        }
    }
    CHECK_EQ(cases, 400);
    CHECK(differ_blend > 0);
    printf("picture: %d cases equal bit for bit; the blending fog draw differs in %d of 400 (refused by the words)\n", cases, differ_blend);
}

int main(void) {
    test_words();
    test_picture();
    test_stream();
    printf("etr_vkn_light1_test: %d checks, %d failed\n", g_checks, g_fails);
    if (g_fails) return 1;
    printf("etr_vkn_light1_test: %d checks passed\n", g_checks);
    return 0;
}
