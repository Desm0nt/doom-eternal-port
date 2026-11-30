// [ETERNAL route B, roadmap 4.4 29.11] The light and the fog application in one pass (DM_VK_NATIVE_LIGHT1): the rule, why it is exact and
// the switches are in hle_etr_vkn_light1.h. One recording per context at a time: the per-context state needs no lock.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_drvw.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_rec.h"
#include "hle_etr_vkn_ctx.h"
#include "hle_etr_vkn_light1.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
// neighbours (weak: the host test gives its own or links without them)
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) __attribute__((weak));   // hle_etr_vkn_draw.c
void etr_vkn_draw_emit_end(int ctx) __attribute__((weak));
int etr_vkn_sort_hooked(void) __attribute__((weak));               // hle_etr_vkn_sort.c: the pass layer's flush hook is the sort's (it calls ours)
void etr_vkn_comp_new_recording(int ctx) __attribute__((weak));    // hle_etr_vkn_comp.c: its cache of the compute binds of a context
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));

static const uint32_t k_cmp_spv[] = {
#include "hle_etr_vkn_light1_cmp.inc"
};
enum { CTX_N = ETR_CTX_REC, NKEYS = 8, NSCR = 4 };
// the light and the fog application of the heavy spot (work/AUDIT-1127.md 1.2; rtdump f37e-r28-map.log; gpu by pass f43-4-c1p3.log)
static const uint64_t k_lkeys[] = {0x4d47d50a08522a1cull}, k_fkeys[] = {0xd4f5bd4c496610c3ull};

// ---------------------------------------------------------------- the switches, the counters
static int g_mode = -1;
static uint64_t g_lk[NKEYS], g_fk[NKEYS]; static int g_nl, g_nf;
enum { R_LCOUNT, R_LSTORAGE, R_LFIRST, R_LNOPASS,                                   // the light not taken
       R_BNOTONLY, R_BWORK, R_BHELD,                                                // the barrier after it not held
       R_FOTHER, R_FREADS, R_FCOUNT, R_FSTORAGE, R_FCB,                             // the next draw is not a fog draw that can join
       R_FENDED,                                                                    // [5.3в] the light's pass ended between pre() and take() of the fog
       R_N };
static const char *const k_rn[R_N] = {"the light is not one direct 3-vertex draw", "the light's fragment stage writes storage", "the light is not the first draw of its pass",
    "no open pass at the light", "the pass holds another draw", "work recorded outside the pass since the last barrier", "a barrier is held already",
    "the next draw is not the fog (another key / command)", "the fog draw reads a colour target of the pass", "the fog draw is not one direct 3-vertex draw",
    "the fog draw's fragment stage writes storage", "another command buffer", "the light's pass ended before the fog draw"};
enum { K_SEEN, K_TAKEN, K_BAR, K_JOIN, K_SKIP, K_EMIT_PLAIN, K_EMIT_FLUSH, K_DYN, K_PIPE, K_BUILDS, K_LOST, K_VF_CMP, K_VF_EQ, K_VF_NE, K_VF_FAIL, K_VF_LOST, K_NOTRD, K_N };
static const char *const k_kn[K_N] = {"seen", "taken", "bar", "join", "skip", "emit_plain", "emit_flush", "dyn", "pipe", "builds", "lost", "vf_cmp", "vf_eq", "vf_ne", "vf_fail", "vf_lost", "notrd"};
// [5.3в 30.11] R_FENDED by what ended the light's pass (vkn_rp_last_end): a feedback read (a colour target the pass wrote / its depth in
// place = FBDEPTH / the depth the pass wrote), a 4.2 grow, anything else (a barrier, a set change, ...)
enum { E_FB_COLOUR, E_FB_DEPTH, E_FB_DEPTHW, E_GROW, E_OTHER, E_N };
static const char *const k_en[E_N] = {"a read of a colour target it wrote", "a read of its depth in place (FBDEPTH)", "a read of the depth it wrote", "a 4.2 grow", "another end"};
static _Atomic uint64_t c_end[E_N];
static _Atomic uint64_t c_k[K_N], c_r[R_N], c_w[ETR_L1_W_N], c_rkey[R_N];
static _Atomic uint64_t c_vf_texels; static _Atomic uint32_t c_vf_max;
#define KADD(k, v) atomic_fetch_add_explicit(&c_k[k], (uint64_t)(v), RLX)
static void why(int r, uint64_t key) { atomic_fetch_add_explicit(&c_r[r], 1, RLX); atomic_store_explicit(&c_rkey[r], key, RLX); }

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
static int keys_of(const char *n, const uint64_t *def, int ndef, uint64_t *out) {
    const char *e = getenv(n); int k = 0;
    if (!e || !*e) { for (int i = 0; i < ndef && i < NKEYS; i++) out[k++] = def[i]; return k; }
    while (*e && k < NKEYS) { char *end = NULL; const unsigned long long v = strtoull(e, &end, 16); if (end == e) break; if (v) out[k++] = v; e = *end ? end + 1 : end; }
    return k;
}
static int in(const uint64_t *l, int n, uint64_t k) { for (int i = 0; i < n; i++) if (l[i] == k) return 1; return 0; }
void etr_vkn_light1_install(void) {
    if (g_mode >= 0) return;
    int m = env_int("DM_VK_NATIVE_LIGHT1", ETR_L1_JOIN);
    if (m < 0 || m > 3) m = ETR_L1_JOIN;
    const int hooked = etr_vkn_sort_hooked && etr_vkn_sort_hooked();
    if (m && (!hooked || !etr_vkn_draw_emit || !etr_vkn_draw_emit_end)) {
        LOG(RED "[vkn] light1 [4.4]: DM_VK_NATIVE_LIGHT1=%d refused: %s - off", m, !hooked ? "the pass layer's flush hook is not the sort's (a held light would never be emitted)" : "no packet replay in this link");
        m = 0;
    }
    g_nl = keys_of("DM_VK_NATIVE_LIGHT1_L", k_lkeys, (int)(sizeof k_lkeys / sizeof *k_lkeys), g_lk);
    g_nf = keys_of("DM_VK_NATIVE_LIGHT1_F", k_fkeys, (int)(sizeof k_fkeys / sizeof *k_fkeys), g_fk);
    g_mode = m;
    static const char *const k_m[4] = {"off (the light and the fog application in two passes, as before)", "the light and the fog application in one pass (no engine barrier between them on the phone; one there is held to the pass end)",
                                       "verify: the stream as before into the targets, the =3 stream into scratch images, compared on the GPU",
                                       "one pass + the light skips the pixels the fog draw overwrites (the complement of its stencil test)"};
    LOG("[vkn] light1 [4.4]: DM_VK_NATIVE_LIGHT1=%d = %s; light keys %d (first %016llx), fog keys %d (first %016llx); the velocity pass 9f13654986ffa0f3 and the fog volume "
        "compute stay as they are (roadmap 4.4: the velocity draw would have to move past the atlas pass and the compute into a pass with a third target - "
        "new pipelines for all three draws -, the compute writes 80x45x64 volumes the light samples)",
        m, k_m[m], g_nl, (unsigned long long)(g_nl ? g_lk[0] : 0), g_nf, (unsigned long long)(g_nf ? g_fk[0] : 0));
}
int etr_vkn_light1_mode(void) { return g_mode > 0 ? g_mode : 0; }

// ---------------------------------------------------------------- pure
static const uint8_t k_inv[8] = {7, 4, 3, 2, 1, 6, 5, 0};   // the word's func index (0x502cf50 order: ALWAYS LESS LEQUAL GREATER GEQUAL EQUAL NOTEQUAL NEVER) -> its complement
uint64_t etr_vkn_light1_cword(uint64_t lw, uint64_t fw) {
    const int on = (fw & VKN_PSO_STENCIL_BITS) != 0;
    const uint64_t inv = on ? k_inv[(fw >> 36) & 7] : 7;   // (no test = ALWAYS: the complement is NEVER)
    uint64_t w = lw & ~(0xfffull << 36) & ~(0xffffull << 20);
    return w | inv << 36 | (fw & 0xffffull << 20);         // KEEP ops (0); the fog's reference / mask bits (the pipeline takes them dynamic)
}
int etr_vkn_light1_words_ok(uint64_t lw, uint64_t fw) {
    vkn_pso_nvn l, f; vkn_pso_decode(lw, &l); vkn_pso_decode(fw, &f);
    if (l.stencil_test) return ETR_L1_W_LSTENCIL;
    if (f.blend_en) return ETR_L1_W_FBLEND;
    if (!f.write[0] || !f.write[1] || !f.write[2] || !f.write[3]) return ETR_L1_W_FMASK;
    if (f.depth_test && f.depth_func != 8) return ETR_L1_W_FDEPTH;
    if (f.stencil_test && (f.sfail != 1 || f.szfail != 1 || f.szpass != 1)) return ETR_L1_W_FOPS;
    if (f.cull || f.poly_mode != 2 || f.a2c) return ETR_L1_W_FRASTER;
    return ETR_L1_W_OK;
}
int etr_vkn_light1_stencil_pass(uint32_t fn, uint32_t ref, uint32_t mask, uint32_t s) {
    const uint32_t a = ref & mask, b = s & mask;
    switch (fn) { case 1: return 0; case 2: return a < b; case 3: return a == b; case 4: return a <= b; case 5: return a > b; case 6: return a != b; case 7: return a >= b; default: return 1; }
}
static const char *const k_wn[ETR_L1_W_N] = {"ok", "the light has a stencil test of its own", "the fog draw blends", "the fog draw masks a channel", "the fog draw has a depth test",
                                             "the fog draw writes the stencil", "the fog draw culls / is not a fill / alpha to coverage"};

// ---------------------------------------------------------------- the state of a context
typedef struct l1c {
    int held, fwd, bar;                       // a light packet held; pre() said yes to its fog draw; the barrier after the light held in the pass
    int pre;                                  // [5.3в] what pre() said yes to for the coming take(): 1 a light, 2 the fog draw after the held light
    VkCommandBuffer cb; vkn_rp_rec *rp;
    etr_vkn_pkt lp; vkn_pso_key lk; vkn_pso_src ls; uint64_t lword, lkey, pend_word, pend_key;
    vkn_dep dep;
    VkCommandBuffer work_cb; uint64_t work_dep;   // vkn_rp_work right after the last barrier recorded in work_cb
} l1c;
static l1c g_c[CTX_N];
static l1c *st(int i) { return i >= 0 && i < CTX_N ? &g_c[i] : NULL; }

static void emit(int i, VkCommandBuffer cb, const etr_vkn_pkt *p, int first) { (void)etr_vkn_draw_emit(i, cb, p, first, 0); }   // (its bits: binds - not counted here)
static void hold_fn(VkCommandBuffer cb, void *u) {   // the held barrier, right after the pass ended
    l1c *s = u; vkn_cmd_dep(cb, &s->dep); s->bar = 0;
    s->work_cb = cb; s->work_dep = vkn_rp_work(s->rp);
}
// The held light where it is (the pass is open): as recorded. end: then the pass ends with a held barrier right there (the stream as it was).
static void release(int i, l1c *s, int end, int k) {
    if (!s->held) return;
    s->held = 0; s->fwd = 0;
    emit(i, s->cb, &s->lp, 1); etr_vkn_draw_emit_end(i); KADD(k, 1);
    if (end && s->bar) vkn_rp_outside_why(s->rp, VKN_RP_WHY_BARRIER);   // (hold_fn records the barrier)
}
void etr_vkn_light1_flush(int i) {   // the pass layer's flush hook (before vkCmdEndRenderPass / vkCmdClearAttachments): the pass is open
    l1c *s = st(i); if (!s || !s->held) return;
    release(i, s, 0, K_EMIT_FLUSH);
}

// ---------------------------------------------------------------- the barriers
int etr_vkn_light1_barrier(int i, etr_vkn_rec *r, VkCommandBuffer cb, const vkn_dep *d) {
    l1c *s = st(i);
    if (g_mode <= 0 || !s || !s->held || !d) return 0;
    vkn_rp_rec *rp = etr_vkn_rec_rp(r);
    if (rp != s->rp || cb != s->cb) { why(R_FCB, s->lkey); return 0; }
    if (s->bar || vkn_rp_held(rp)) { why(R_BHELD, s->lkey); return 0; }
    if (vkn_rp_pass_draws(rp) != 1) { why(R_BNOTONLY, s->lkey); return 0; }
    if (s->work_cb != cb || vkn_rp_work(rp) != s->work_dep + 1) { why(R_BWORK, s->lkey); return 0; }   // (+1: this pass's begin)
    s->dep = *d;
    if (!vkn_rp_hold(rp, hold_fn, s)) { why(R_BHELD, s->lkey); return 0; }
    s->bar = 1; KADD(K_BAR, 1);
    return 1;
}
void etr_vkn_light1_dep_done(int i, etr_vkn_rec *r) {
    l1c *s = st(i); if (!s || g_mode <= 0) return;
    vkn_rp_rec *rp = etr_vkn_rec_rp(r);
    s->work_cb = etr_vkn_rec_cb(r); s->work_dep = vkn_rp_work(rp);
}

// ---------------------------------------------------------------- the draws
int etr_vkn_light1_pre(int i, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_l1_draw *d) {
    l1c *s = st(i);
    if (g_mode <= 0 || !s || !d) return 0;
    s->fwd = 0; s->pre = 0;
    if (s->held) {
        int no = -1;
        if (s->cb != cb || etr_vkn_rec_rp(r) != s->rp || !vkn_rp_is_open(s->rp)) no = R_FCB;
        else if (!in(g_fk, g_nf, d->fs_key)) no = R_FOTHER;
        else if (d->reads_colour) no = R_FREADS;   // (-1, not known: as a read)
        else if (d->indirect || d->count != 3) no = R_FCOUNT;
        else if (d->fs_storage) no = R_FSTORAGE;
        if (no < 0) { s->fwd = 1; s->pre = 2; s->pend_word = d->word; s->pend_key = d->fs_key; return 1; }
        why(no, no == R_FOTHER ? d->fs_key : s->lkey);
        release(i, s, 1, K_EMIT_PLAIN);
    }
    if (!in(g_lk, g_nl, d->fs_key)) return 0;
    KADD(K_SEEN, 1);
    if (d->indirect || d->count != 3) { why(R_LCOUNT, d->fs_key); return 0; }
    if (d->fs_storage) { why(R_LSTORAGE, d->fs_key); return 0; }
    s->pend_word = d->word; s->pend_key = d->fs_key; s->pre = 1;
    return 1;
}

// ---- =2: the comparison (the 4.3 machinery, its own objects)
typedef struct l1job { vkn_block res; uint32_t n, w, h; uint64_t lkey, fkey; } l1job;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static VkPipeline g_cmp_pipe; static VkPipelineLayout g_cmp_pl; static VkDescriptorSetLayout g_cmp_dsl; static VkDescriptorPool g_cmp_pool; static int g_cmp_state;
static uint32_t g_cmp_used;
static struct { vkn_img *im; VkFormat f; uint32_t w, h, slot; } g_scr[NSCR]; static int g_nscr;
static const uint32_t *g_test_res;
void etr_vkn_light1_test_result(const uint32_t *r) { g_test_res = r; }
static int cmp_make(void) {   // under g_mu
    if (g_cmp_state) return g_cmp_state == 1;
    const vkn_dev *d = vkn_device(); g_cmp_state = 2; if (!d) return 0;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_cmp_spv, .pCode = k_cmp_spv};
    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkn_drvw_csm(d->dev, &mi, NULL, &m) || vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g_cmp_dsl)) return 0;
    const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_cmp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g_cmp_pl)) return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_cmp_pl};
    ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"};
    if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_cmp_pipe) || !g_cmp_pipe) return 0;
    g_cmp_state = 1; return 1;
}
enum { CMP_SETS = 256 };
static void cmp_pool_destroy(void *p) { const vkn_dev *d = vkn_device(); if (d) vkDestroyDescriptorPool(d->dev, (VkDescriptorPool)(uintptr_t)p, NULL); }
static VkDescriptorSet cmp_set(void) {   // under g_mu; a full pool is destroyed three frames later (no recording names its sets then)
    const vkn_dev *d = vkn_device(); if (!d) return VK_NULL_HANDLE;
    for (int tries = 0; tries < 2; tries++) {
        if (g_cmp_pool && g_cmp_used < CMP_SETS) {
            const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_cmp_pool, .descriptorSetCount = 1, .pSetLayouts = &g_cmp_dsl};
            VkDescriptorSet s = VK_NULL_HANDLE;
            if (!vkAllocateDescriptorSets(d->dev, &ai, &s) && s) { g_cmp_used++; return s; }
        }
        if (g_cmp_pool) vkn_retire(cmp_pool_destroy, (void *)(uintptr_t)g_cmp_pool);
        g_cmp_pool = VK_NULL_HANDLE; g_cmp_used = 0;
        const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * CMP_SETS}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, CMP_SETS}};
        const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = CMP_SETS, .poolSizeCount = 2, .pPoolSizes = ps};
        if (vkCreateDescriptorPool(d->dev, &dci, NULL, &g_cmp_pool)) { g_cmp_pool = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    }
    return VK_NULL_HANDLE;
}
static vkn_img *scratch(VkFormat f, uint32_t w, uint32_t h, uint32_t slot) {   // under g_mu; one per (format, size, target slot)
    for (int i = 0; i < g_nscr; i++) if (g_scr[i].f == f && g_scr[i].w == w && g_scr[i].h == h && g_scr[i].slot == slot) return g_scr[i].im;
    if (g_nscr >= NSCR) return NULL;
    const vkn_img_desc d = {.type = VK_IMAGE_TYPE_2D, .format = f, .w = w, .h = h, .d = 1, .layers = 1, .levels = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    const char *why_ = NULL; vkn_img *im = vkn_img_create(&d, 0x4c494748ull + slot, &why_);
    if (!im || !vkn_img_bind(im)) return NULL;
    g_scr[g_nscr].im = im; g_scr[g_nscr].f = f; g_scr[g_nscr].w = w; g_scr[g_nscr].h = h; g_scr[g_nscr].slot = slot; g_nscr++;
    return im;
}
static _Atomic int g_vf_logged;
static void job_free(l1job *j) { if (j->res.buf) vkn_block_free(&j->res); free(j); }
static void job_read(void *p) {   // three frames later: the GPU is done with the recording
    l1job *j = p; const volatile uint32_t *r = g_test_res ? g_test_res : (const volatile uint32_t *)j->res.cpu;
    const uint32_t ne = r[0], n = r[5], nan = r[6]; uint32_t mx = 0; for (int c = 1; c <= 4; c++) if (r[c] > mx) mx = r[c];
    KADD(K_VF_CMP, 1);
    if (!ne && n == j->n * j->w * j->h) KADD(K_VF_EQ, 1);
    else {
        KADD(K_VF_NE, 1); atomic_fetch_add_explicit(&c_vf_texels, ne, RLX);
        uint32_t old = atomic_load_explicit(&c_vf_max, RLX); while (mx > old && !atomic_compare_exchange_weak_explicit(&c_vf_max, &old, mx, RLX, RLX)) {}
        if (atomic_fetch_add_explicit(&g_vf_logged, 1, RLX) < 16) {
            float fm[4]; for (int c = 0; c < 4; c++) { const uint32_t b = r[1 + c]; memcpy(&fm[c], &b, 4); }
            LOG(RED "[vkn] light1 verify [4.4] (DM_VK_NATIVE_LIGHT1=2): light %016llx + fog %016llx into %u targets %ux%u: the merged stream (=3) differs from the recorded one in %u "
                "texels (%.3f %% of %u compared of %u; largest |a - b| by channel %g %g %g %g; NaN / infinity on one side %u) - keep DM_VK_NATIVE_LIGHT1=1 until the owner judges the frames, tell the 4.4 owner",
                (unsigned long long)j->lkey, (unsigned long long)j->fkey, j->n, j->w, j->h, ne, n ? 100.0 * ne / n : 0.0, n, j->n * j->w * j->h, (double)fm[0], (double)fm[1], (double)fm[2], (double)fm[3], nan);
        }
    }
    job_free(j);
}
static void job_drop(void *p) { job_free(p); KADD(K_VF_LOST, 1); }
// After the recorded stream (the pass of the fog draw open): the =3 stream into scratch images of the targets' formats and the comparison.
// The light's variant lv and the fog packet fq are emitted into a pass of the scratch images + the same depth / stencil (read-only for both
// draws: no depth write, KEEP), then the set of the engine comes back (no pass open: the engine's next command opens what it needs).
static void verify(int i, l1c *s, VkCommandBuffer cb, const etr_vkn_pkt *lv, const etr_vkn_pkt *fq) {
    uint32_t n = 0; vkn_rp_att col[VKN_RP_COLORS], dep, sc[VKN_RP_COLORS]; int has_d = 0;
    if (vkn_rp_cur(s->rp, &n, col, &dep, &has_d) || !n || n > VKN_RP_COLORS) { KADD(K_VF_FAIL, 1); return; }
    uint32_t w = 0, h = 0; vkn_img *im[VKN_RP_COLORS];
    pthread_mutex_lock(&g_mu);
    int ok = cmp_make();
    for (uint32_t k = 0; ok && k < n; k++) {
        vkn_img *t = col[k].img;
        if (!t || col[k].level || col[k].layer || (col[k].fmt && col[k].fmt != t->d.format) || t->d.samples != VK_SAMPLE_COUNT_1_BIT) { ok = 0; break; }
        if (!k) { w = t->d.w; h = t->d.h; } else if (t->d.w != w || t->d.h != h) { ok = 0; break; }
        im[k] = scratch(t->d.format, w, h, k);
        if (!im[k] || vkn_rp_use(im[k]) || vkn_rp_use(t)) ok = 0;
        sc[k] = (vkn_rp_att){im[k], 0, 0, VK_FORMAT_UNDEFINED};
    }
    VkDescriptorSet set[VKN_RP_COLORS]; memset(set, 0, sizeof set);
    for (uint32_t k = 0; ok && k < n; k++) if (!(set[k] = cmp_set())) ok = 0;
    pthread_mutex_unlock(&g_mu);
    l1job *j = ok ? calloc(1, sizeof *j) : NULL;
    if (!j || vkn_block_alloc(VKN_ARENA_STAGING, 64, 256, &j->res) || !j->res.cpu) { free(j); KADD(K_VF_FAIL, 1); return; }
    memset(j->res.cpu, 0, 32); j->n = n; j->w = w; j->h = h; j->lkey = s->lkey; j->fkey = s->pend_key;
    vkn_rp_targets(s->rp, n, sc, has_d ? &dep : NULL);   // (ends the fog's pass of the engine's targets)
    const VkClearColorValue sent = {{65024.0f, 0.0f, 64512.0f, 0.0f}};   // (R11G11B10F's largest finite R / B: a light that skipped and a fog that missed leave it)
    for (uint32_t k = 0; k < n; k++) vkn_rp_clear_color(s->rp, k, &sent, 0xf);
    if (vkn_rp_inside(s->rp, NULL)) { vkn_rp_targets(s->rp, n, col, has_d ? &dep : NULL); vkn_retire(job_drop, j); KADD(K_VF_FAIL, 1); return; }
    emit(i, cb, lv, 1); emit(i, cb, fq, 0); etr_vkn_draw_emit_end(i);
    vkn_rp_outside(s->rp);
    const vkn_dev *d = vkn_device(); const VkSampler smp = vkn_sampler_default();
    for (uint32_t k = 0; d && k < n; k++) {
        const vkn_view_desc va = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = col[k].img->d.format, .base_level = 0, .levels = 1, .base_layer = 0, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
        const vkn_view_desc vb = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = im[k]->d.format, .base_level = 0, .levels = 1, .base_layer = 0, .layers = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
        const VkImageView a = vkn_img_view(col[k].img, &va), b = vkn_img_view(im[k], &vb);
        if (!a || !b) { KADD(K_VF_FAIL, 1); continue; }
        const VkDescriptorImageInfo ia = {smp, a, vkn_rp_rest(col[k].img)}, ib = {smp, b, vkn_rp_rest(im[k])};
        const VkDescriptorBufferInfo br = {j->res.buf, j->res.off, 32};
        const VkWriteDescriptorSet wr[3] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set[k], .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ia},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set[k], .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ib},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set[k], .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &br}};
        vkUpdateDescriptorSets(d->dev, 3, wr, 0, NULL);
        const uint32_t channels = 3;   // (R11G11B10F: the only format of the keys' targets; another format compares its first three too)
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_cmp_pl, 0, 1, &set[k], 0, NULL);
        vkCmdPushConstants(cb, g_cmp_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &channels);
        vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    }
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(i);   // (its cache of this context's compute binds no longer holds)
    vkn_rp_targets(s->rp, n, col, has_d ? &dep : NULL);   // the engine's set again (nothing open)
    vkn_retire(job_read, j);
}

static VkPipeline (*g_pso_get)(const vkn_pso_key *, const vkn_pso_src *, int *, uint64_t *) = vkn_pso_get;
void etr_vkn_light1_test_pso(VkPipeline (*fn)(const vkn_pso_key *, const vkn_pso_src *, int *, uint64_t *)) { g_pso_get = fn ? fn : vkn_pso_get; }
// The light's variant for the fog draw f: its key with the complement word, built once (vkn_pso: a key is never built twice).
static VkPipeline variant(l1c *s, uint64_t fword) {
    vkn_pso_key k = s->lk;
    k.word = vkn_pso_key_word(etr_vkn_light1_cword(s->lword, fword), k.nrt, vkn_pso_depth_aspects(k.depth_fmt));
    int built = 0; uint64_t ns = 0;
    const VkPipeline p = g_pso_get(&k, &s->ls, &built, &ns);
    if (built) KADD(K_BUILDS, 1);
    return p;
}
static int dyn_ok(const etr_vkn_dynv *l, const etr_vkn_dynv *f) {   // =3: the fog's stencil values for both faces, the same viewport, its scissor holds the light's
    if (f->cmp[0] != f->cmp[1] || f->ref[0] != f->ref[1]) return 0;
    if (memcmp(&l->vp, &f->vp, sizeof l->vp)) return 0;
    const int64_t lx1 = (int64_t)l->sc.offset.x + l->sc.extent.width, ly1 = (int64_t)l->sc.offset.y + l->sc.extent.height;
    const int64_t fx1 = (int64_t)f->sc.offset.x + f->sc.extent.width, fy1 = (int64_t)f->sc.offset.y + f->sc.extent.height;
    return f->sc.offset.x <= l->sc.offset.x && f->sc.offset.y <= l->sc.offset.y && fx1 >= lx1 && fy1 >= ly1;
}
int etr_vkn_light1_take(int i, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_pkt *q, const vkn_pso_key *pk, const etr_vkn_state_bind *b, const vkn_rp_info *pi) {
    l1c *s = st(i);
    if (g_mode <= 0 || !s || !q || !pk || !b || !pi) return 0;
    vkn_rp_rec *rp = etr_vkn_rec_rp(r);
    const int pre = s->pre; s->pre = 0;
    if (pre == 2 && !s->fwd) {   // [5.3в 30.11] the fog draw pre() said yes to, but the light's pass ended in between (the flush hook emitted the
        // light where it was): the fog is recorded as always - never held as a "light" (s49 / s53: it was, taken 2.00 a frame for 1.00 light,
        // and the barrier after the fog refused it as "work recorded outside the pass" with the fog's key)
        int fb = 0; const int w = vkn_rp_last_end(rp, &fb);
        atomic_fetch_add_explicit(&c_end[fb == VKN_RP_FB_COLOUR ? E_FB_COLOUR : fb == VKN_RP_FB_DEPTH_IN_PLACE ? E_FB_DEPTH : fb == VKN_RP_FB_DEPTH_WRITTEN ? E_FB_DEPTHW :
                                         w == VKN_RP_WHY_GROW ? E_GROW : E_OTHER], 1, RLX);
        why(R_FENDED, s->lkey);
        return 0;
    }
    if (s->fwd) {   // the fog draw after the held light (pre checked that it can join)
        s->fwd = 0;
        if (!s->held || s->cb != cb || s->rp != rp) { why(R_FCB, s->lkey); return 0; }
        etr_vkn_pkt lv = s->lp; int skip = 0;
        if (g_mode >= ETR_L1_VERIFY) {   // =3 / =2: the light with the complement of the fog's stencil test
            const int wk = etr_vkn_light1_words_ok(s->lword, s->pend_word);
            if (wk) atomic_fetch_add_explicit(&c_w[wk], 1, RLX);
            else if (!dyn_ok(&s->lp.dv, &q->dv)) KADD(K_DYN, 1);
            else if (!(lv.pipe = variant(s, s->pend_word))) KADD(K_PIPE, 1);
            else {
                skip = 1;
                for (int f = 0; f < 2; f++) { lv.dv.cmp[f] = q->dv.cmp[f]; lv.dv.ref[f] = q->dv.ref[f]; lv.dv.wr[f] = q->dv.wr[f]; }
            }
        }
        s->held = 0;
        if (g_mode == ETR_L1_VERIFY) {   // the targets get the stream as it was: light, the barrier (the pass ends), the fog in a pass of its own
            emit(i, cb, &s->lp, 1); etr_vkn_draw_emit_end(i);
            if (s->bar) { vkn_rp_outside_why(rp, VKN_RP_WHY_BARRIER); if (vkn_rp_inside(rp, NULL)) { KADD(K_LOST, 1); return 0; } }
            emit(i, cb, q, 1); etr_vkn_draw_emit_end(i);
            if (skip) verify(i, s, cb, &lv, q); else KADD(K_VF_FAIL, 1);
            return 1;
        }
        emit(i, cb, skip && g_mode == ETR_L1_SKIP ? &lv : &s->lp, 1); emit(i, cb, q, 0); etr_vkn_draw_emit_end(i);
        KADD(K_JOIN, 1); if (skip && g_mode == ETR_L1_SKIP) KADD(K_SKIP, 1);
        return 1;   // (a held barrier is recorded when this pass ends)
    }
    // a light draw (pre said so): only as the first draw of its pass
    if (pre != 1) return 0;   // (cannot be: pre said yes to this draw)
    if (!rp || !vkn_rp_is_open(rp)) { why(R_LNOPASS, s->pend_key); return 0; }
    if (vkn_rp_pass_draws(rp) != 1) { why(R_LFIRST, s->pend_key); return 0; }
    if (s->held) release(i, s, 1, K_EMIT_PLAIN);   // (cannot be: pre released it)
    s->held = 1; s->bar = 0; s->cb = cb; s->rp = rp; s->lp = *q; s->lk = *pk; s->lword = s->pend_word; s->lkey = s->pend_key;
    memset(&s->ls, 0, sizeof s->ls);
    if (b->mod) memcpy(s->ls.mod, b->mod, sizeof s->ls.mod);
    s->ls.layout = b->layout; s->ls.pass = pi->rp; s->ls.subpass = 0; s->ls.vs_inputs = b->vs_inputs;   // (as etr_vkn_state_draw builds the draw's own)
    {   // [5.3в 30.11] the light writes neither depth nor stencil (its word: no depth write, no stencil test; its pipeline is built from it): the
        // fog's in-place read of the depth of this pass must not end the pass by FBDEPTH (ghost5 ends a pass at such a read when the pass holds
        // a draw that does not read the depth - one that could have written it unnoticed; the phone's light counts as such a draw: s49 / s53,
        // the pass ended at the fog's read and the light went alone - the census "not seen as a reader" says how often)
        vkn_pso_nvn ln; vkn_pso_decode(s->lword, &ln);
        if (!(ln.depth_test && ln.depth_write) && !ln.stencil_test && vkn_rp_note_no_ds_write(rp)) KADD(K_NOTRD, 1);
    }
    KADD(K_TAKEN, 1);
    return 1;
}

// ---------------------------------------------------------------- census, tests
void etr_vkn_light1_census(void) {
    if (g_mode < 0) return;
    static uint64_t lk[K_N], lr[R_N], lw[ETR_L1_W_N], pf;
    uint64_t k[K_N], r[R_N], w[ETR_L1_W_N], any = 0;
    for (int x = 0; x < K_N; x++) { const uint64_t v = atomic_load_explicit(&c_k[x], RLX); k[x] = v - lk[x]; lk[x] = v; any |= k[x]; }
    for (int x = 0; x < R_N; x++) { const uint64_t v = atomic_load_explicit(&c_r[x], RLX); r[x] = v - lr[x]; lr[x] = v; any |= r[x]; }
    for (int x = 0; x < ETR_L1_W_N; x++) { const uint64_t v = atomic_load_explicit(&c_w[x], RLX); w[x] = v - lw[x]; lw[x] = v; any |= w[x]; }
    const uint64_t f = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, df = f > pf ? f - pf : 0; pf = f;
    if (!any) return;
    const double fr = df ? (double)df : 1.0;
    char rs[1400]; size_t o = 0; rs[0] = 0;
    for (int x = 0; x < R_N && o < sizeof rs - 160; x++)
        if (r[x]) o += (size_t)snprintf(rs + o, sizeof rs - o, "%s%s %llu (key %016llx)", o ? ", " : "", k_rn[x], (unsigned long long)r[x], (unsigned long long)atomic_load_explicit(&c_rkey[x], RLX));
    uint64_t en[E_N]; static uint64_t len_[E_N]; int anye = 0;
    for (int x = 0; x < E_N; x++) { const uint64_t v = atomic_load_explicit(&c_end[x], RLX); en[x] = v - len_[x]; len_[x] = v; anye |= en[x] != 0; }
    if (anye && o < sizeof rs - 300) {   // [5.3в] what ended the light's pass before the fog draw
        o += (size_t)snprintf(rs + o, sizeof rs - o, " (by");
        for (int x = 0, f = 0; x < E_N; x++) if (en[x]) { o += (size_t)snprintf(rs + o, sizeof rs - o, "%s %s %llu", f ? "," : "", k_en[x], (unsigned long long)en[x]); f = 1; }
        o += (size_t)snprintf(rs + o, sizeof rs - o, ")");
    }
    char ws[600]; size_t p = 0; ws[0] = 0;
    for (int x = 1; x < ETR_L1_W_N && p < sizeof ws - 80; x++) if (w[x]) p += (size_t)snprintf(ws + p, sizeof ws - p, "%s%s %llu", p ? ", " : "", k_wn[x], (unsigned long long)w[x]);
    const int bad = k[K_VF_NE] || k[K_LOST];
    LOG("%s[vkn] light1 [4.4] (DM_VK_NATIVE_LIGHT1=%d): light draws %.2f a frame, taken %.2f; the barrier after it held %.2f; ONE PASS with the fog application %.2f a frame "
        "(the light skipping the fog's pixels %.2f); the light emitted as recorded: the next draw / command was another %.2f, at its pass end %.2f; [5.3в] the light not "
        "seen as a reader of its depth (FBDEPTH would have ended its pass at the fog's read; it writes neither depth nor stencil) %.2f a frame; not merged: %s; "
        "=3 refused by the state words: %s, by the dynamic state %llu, no variant pipeline %llu (built %llu); lost %llu; =2: compared %llu, equal %llu, DIFFER %llu "
        "(texels %llu, largest %g), not compared %llu, dropped %llu",
        bad ? RED : "", g_mode, (double)k[K_SEEN] / fr, (double)k[K_TAKEN] / fr, (double)k[K_BAR] / fr, (double)k[K_JOIN] / fr, (double)k[K_SKIP] / fr,
        (double)k[K_EMIT_PLAIN] / fr, (double)k[K_EMIT_FLUSH] / fr, (double)k[K_NOTRD] / fr, o ? rs : "none", p ? ws : "none", (unsigned long long)k[K_DYN], (unsigned long long)k[K_PIPE],
        (unsigned long long)k[K_BUILDS], (unsigned long long)k[K_LOST], (unsigned long long)k[K_VF_CMP], (unsigned long long)k[K_VF_EQ], (unsigned long long)k[K_VF_NE],
        (unsigned long long)atomic_load_explicit(&c_vf_texels, RLX), (double)({ float m_; const uint32_t b_ = atomic_load_explicit(&c_vf_max, RLX); memcpy(&m_, &b_, 4); m_; }),
        (unsigned long long)k[K_VF_FAIL], (unsigned long long)k[K_VF_LOST]);
}
void etr_vkn_light1_test_reset(int mode) {
    memset(g_c, 0, sizeof g_c);
    for (int x = 0; x < K_N; x++) atomic_store(&c_k[x], 0);
    for (int x = 0; x < R_N; x++) { atomic_store(&c_r[x], 0); atomic_store(&c_rkey[x], 0); }
    for (int x = 0; x < ETR_L1_W_N; x++) atomic_store(&c_w[x], 0);
    for (int x = 0; x < E_N; x++) atomic_store(&c_end[x], 0);
    g_nl = keys_of("DM_VK_NATIVE_LIGHT1_L", k_lkeys, 1, g_lk); g_nf = keys_of("DM_VK_NATIVE_LIGHT1_F", k_fkeys, 1, g_fk);
    g_mode = mode;
}
uint64_t etr_vkn_light1_stat(const char *n) {
    for (int x = 0; x < K_N; x++) if (!strcmp(n, k_kn[x])) return atomic_load(&c_k[x]);
    if (!strncmp(n, "r", 1)) { const int x = atoi(n + 1); if (x >= 0 && x < R_N) return atomic_load(&c_r[x]); }
    if (!strncmp(n, "w", 1)) { const int x = atoi(n + 1); if (x >= 0 && x < ETR_L1_W_N) return atomic_load(&c_w[x]); }
    if (!strncmp(n, "e", 1)) { const int x = atoi(n + 1); if (x >= 0 && x < E_N) return atomic_load(&c_end[x]); }   // [5.3в]
    return 0;
}
#endif
