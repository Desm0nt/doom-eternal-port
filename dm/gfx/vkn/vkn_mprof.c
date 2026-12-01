// [ETERNAL route B 2.8 / 2.10] vkn_mprof (vkn_mprof.h): what the frame of the multi-context recording costs, by context, pass and draw part.
// No game addresses. The levels, the line formats and the thread rules are in the header.
// Query pool: one for every context x ring slot region (QPR stamps: [0] top, [1] bottom, [2] / [3] the canary, [4] / [5] the end of part A /
// the start of the tail of a P3-split recording (level >= 1, vkn_mprof_rec_switch), [6 + 2i] / [7 + 2i] segment i
// of a detailed recording). A region is reset at the top of the recording that writes it and read at the next begin of the same context and
// ring slot (vkn_mtf_begin waited for that buffer's last submission: the stamps are final, read without a wait). A recording that was
// begun but never submitted leaves its region unavailable (VK_NOT_READY: counted "unready", nothing merged).
// Segments: a render pass (vkn_rpass begin .. end) or a compute group (the first dispatch after a pass / the top .. the next pass begin /
// the bottom); what lies between them (barriers, copies, image clears, waits for the previous context) is "outside".
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_mprof.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL: modules / compute pipelines under the creation lock (hle_etr_vkn_drv.c; weak)
#include "vkn.h"
#include "vkn_mt.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { RIMG = 64, TSET = 1024 };   // [0.6] images noted a draw / distinct images tracked a pass
enum { RING = VKN_MT_RING, MAXSEG = 160, QPR = 6 + 2 * MAXSEG, FR = 8, KMAX = 768, TOP = 20, CUM = 1024, DPERIOD = 64, THR = 16 };
enum { SEG_PASS = 1, SEG_COMP = 2 };

static const uint32_t k_canary_spv[] = {
#include "vkn_canary.inc"
};

int vkn_mprof_on;
vkn_mprof_hot vkn_mprof_h[VKN_MP_CTX] __attribute__((aligned(64)));

typedef struct seg { uint8_t kind, ncolor, samples, pad; uint32_t fmt0, dfmt, w, h, d0, draws, disp; uint64_t key; float load_mb, store_mb;
                     float ib_mb, vb_mb, tex_mb; uint32_t ntex, nind, nrd; } seg;   // [0.6 27.11] what its draws read (level 3: vkn_mprof_read_note)
typedef struct slotrec { int pending, detail, canary, split; uint64_t frame, epoch; uint32_t nseg, over, tag; seg s[MAXSEG]; } slotrec;   // [fps 29.11] split: [4] / [5] stamped   // [3.5 26.11] tag: vkn_mprof_rec_tag
typedef struct ctxst {
    VkCommandBuffer cb; uint32_t slot; int rec, ts, detail, pass_open, in_group, canary, a_end;   // [fps 29.11] a_end: part A's end stamped
    uint64_t frame, epoch, last_epoch, t0;
    uint32_t passes, disp, draws0;
    slotrec sl[RING];
    uint64_t q[2 * MAXSEG];
    // draw parts (level 3): sampled-draw accumulators, read by the census (relaxed atomics: one writer)
    _Atomic uint64_t dacc[VKN_MP_DPARTS], dcnt[VKN_MP_DPARTS], dsamples, dunended, dcalls;
    // [0.6 27.11] the noted draw reads waiting for their pass, and the images the open pass sampled so far (a set: distinct a pass)
    uint64_t p_ib, p_vb; uint32_t p_ind, p_n, p_nimg, tn; vkn_img *p_img[RIMG]; vkn_img *tset[TSET];
} ctxst;
typedef struct kind { uint8_t kind, ncolor, samples, ctx; uint32_t fmt0, dfmt, w, h; uint64_t key; uint32_t n, draws, disp; double ms, load_mb, store_mb; uint32_t epochs;
                      double ib_mb, vb_mb, tex_mb; uint32_t ntex, nind, nrd; } kind;   // [0.6 27.11]
static int kind_eq(const kind *k, uint32_t ctx, const seg *s) {
    return k->ctx == ctx && k->kind == s->kind && k->key == s->key && k->fmt0 == s->fmt0 && k->dfmt == s->dfmt && k->ncolor == s->ncolor && k->w == s->w && k->h == s->h;
}
typedef struct epoch {
    uint64_t id, frame, start_ns; uint32_t nrep, ctxmask, nseg, ngroups, npasses, over, nk, printed; uint64_t top, bot;
    double ctx_ms[VKN_MP_CTX], seg_ms, load_mb, store_mb; uint32_t ctx_seg[VKN_MP_CTX];
    double ib_mb, vb_mb, tex_mb; uint32_t ntex, nrd;   // [0.6 27.11]
    kind k[KMAX];
} epoch;
// [fps 29.11] the frame's recordings [top, bottom] (wrap-safe ticks): their union is the frame's GPU busy time (last_gpu_ms: the on-screen
// counter, ADPF, the [drs] mode); `busy` sums them (a recording the GPU overlaps with another counts twice there)
enum { FIV = 32 };
typedef struct fiv { uint64_t a, b; } fiv;
typedef struct fent { uint64_t tag, top, bot, busy, canary; uint32_t n, cls, niv; fiv iv[FIV]; } fent;   // [3.5 26.11] cls: the classes (vkn_mprof_rec_tag) of its recordings, a bit each

static struct {
    int level, stamps0; uint32_t nctx; char names[VKN_MP_CTX][32]; uint64_t (*pass_key)(uint32_t); uint8_t parent[VKN_MP_CTX];   // [fps 29.11] parent
    int ts_tried, ts_ok; VkDevice dev; VkQueryPool qp; double period_ns; uint64_t mask;
    uint64_t detail_ns; _Atomic uint64_t next_detail_ns, epoch;
    pthread_mutex_t mu;
    // canary (made on first need under mu)
    _Atomic int canary_want; int canary_state; uint32_t steps; double ref_us;
    VkShaderModule cmod; VkDescriptorSetLayout cdsl; VkPipelineLayout cpl; VkPipeline cpipe; VkDescriptorPool cdp; VkDescriptorSet cset; vkn_block cblk;
    double canary_last_us, canary_best_us, w_canary_us; uint64_t canary_n, w_canary_n;
    // frames, windows (under mu)
    fent fr[FR];
    uint64_t w_frames, w_span, w_busy, w_uni, w_ctx_ticks[VKN_MP_CTX], w_ctx_n[VKN_MP_CTX];   // [fps 29.11] w_uni: union of the recordings
    // [3.5 26.11] by class (vkn_mprof_rec_tag): recordings of each context, frames whose recordings were all of one class, mixed frames
    uint64_t w_tag_ticks[VKN_MP_TAGS][VKN_MP_CTX], w_tag_n[VKN_MP_TAGS][VKN_MP_CTX], w_tag_fr[VKN_MP_TAGS], w_tag_busy[VKN_MP_TAGS], w_tag_mixed;
    char tag_names[VKN_MP_TAGS][24];
    double last_gpu_ms;
    epoch *ep;
    kind *cum; uint32_t ncum; uint64_t cum_epochs;
    double timer_ns; uint64_t init_ns;
} g = {.mu = PTHREAD_MUTEX_INITIALIZER};
static ctxst *g_c;   // [VKN_MP_CTX]
// always-on counters (any thread)
static _Atomic uint64_t c_recs[VKN_MP_CTX], c_rec_ns[VKN_MP_CTX], c_passes, c_draws, c_disp, c_frames, c_ts_recs, c_unready, c_bad, c_lost, c_detail, c_segs, c_over,
                        c_canary, c_canary_fail, c_frames_gpu, c_switches;   // [fps 29.11] c_switches: vkn_mprof_rec_switch
// draw parts per thread (level 3)
static _Atomic uint64_t t_acc[THR][VKN_MP_DPARTS], t_samples[THR]; static _Atomic int t_tid[THR]; static _Atomic uint32_t t_n;
static __thread int t_slot = -1;

static uint64_t now(void) { return vkn_now_ns(); }

// ---- pure helpers ----
uint32_t vkn_mprof_fmt_bytes(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_S8_UINT: return 1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_SINT: return 2;
    case VK_FORMAT_D16_UNORM_S8_UINT: return 3;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM:
    case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return 4;
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return 5;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: return 16;
    default: return 0;
    }
}
const char *vkn_mprof_fmt_name(VkFormat f, char b[16]) {
    static const struct { VkFormat f; const char *n; } t[] = {
        {VK_FORMAT_R8G8B8A8_UNORM, "RGBA8"}, {VK_FORMAT_R8G8B8A8_SRGB, "RGBA8s"}, {VK_FORMAT_B8G8R8A8_UNORM, "BGRA8"}, {VK_FORMAT_B8G8R8A8_SRGB, "BGRA8s"},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, "RGB10A2"}, {VK_FORMAT_B10G11R11_UFLOAT_PACK32, "R11G11B10F"}, {VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F"},
        {VK_FORMAT_R16G16_SFLOAT, "RG16F"}, {VK_FORMAT_R16_SFLOAT, "R16F"}, {VK_FORMAT_R32_SFLOAT, "R32F"}, {VK_FORMAT_R32G32B32A32_SFLOAT, "RGBA32F"},
        {VK_FORMAT_R8_UNORM, "R8"}, {VK_FORMAT_R8G8_UNORM, "RG8"}, {VK_FORMAT_R32_UINT, "R32U"}, {VK_FORMAT_R16G16_UNORM, "RG16"}, {VK_FORMAT_D16_UNORM, "D16"},
        {VK_FORMAT_D32_SFLOAT, "D32F"}, {VK_FORMAT_D24_UNORM_S8_UINT, "D24S8"}, {VK_FORMAT_D32_SFLOAT_S8_UINT, "D32FS8"}, {VK_FORMAT_X8_D24_UNORM_PACK32, "X8D24"},
        {VK_FORMAT_S8_UINT, "S8"}, {VK_FORMAT_UNDEFINED, "-"}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (t[i].f == f) return t[i].n;
    snprintf(b, 16, "f%d", (int)f); return b;
}
void vkn_mprof_pass_mb(const vkn_mprof_pass *p, double *load_mb, double *store_mb) {
    double ld = 0, st = 0;
    const double px = (p->aw && p->ah ? (double)p->aw * p->ah : (double)p->w * p->h) * (p->samples ? p->samples : 1) / 1048576.0;   // [4.1 29.11] by the render area
    for (uint32_t i = 0; i <= p->ncolor && i <= VKN_MP_COLORS; i++) {
        const int dep = i == p->ncolor; const VkFormat f = dep ? p->depth : p->color[i]; const int bit = dep ? 8 : (int)i;
        if (dep && f == VK_FORMAT_UNDEFINED) break;
        if (!dep && (f == VK_FORMAT_UNDEFINED || !p->img[i])) continue;
        const double mb = px * vkn_mprof_fmt_bytes(f);
        if (!(p->nostore_mask >> bit & 1)) st += mb;   // [5.3а] STORE_OP_NONE: not written back
        if (p->load_mask >> bit & 1) ld += mb;
        else if (dep && (p->load_mask >> 9 & 1) && !(p->clear_mask >> 8 & 1)) ld += px;   // the stencil plane alone (1 byte)
    }
    *load_mb = ld; *store_mb = st;
}

// [fps 29.11] vkn_mprof.h: the union of n intervals, sorted by start (insertion sort on the stack: n is ~13 a frame), overlaps merged
uint64_t vkn_mprof_union_ticks(const uint64_t *iv, uint32_t n, uint64_t base, uint64_t mask) {
    uint64_t a[64], b[64]; uint32_t k = 0;
    for (uint32_t i = 0; i < n && k < 64; i++) {
        uint64_t x = (iv[2 * i] - base) & mask, y = (iv[2 * i + 1] - base) & mask;
        if (x > (mask >> 1)) x = 0;                 // (before base: never, base is the frame's first top)
        if (y < x || y > (mask >> 1)) continue;     // a bottom before its top / garbage: left out
        uint32_t j = k++;
        while (j && a[j - 1] > x) { a[j] = a[j - 1]; b[j] = b[j - 1]; j--; }
        a[j] = x; b[j] = y;
    }
    uint64_t sum = 0, cs = 0, ce = 0;
    for (uint32_t i = 0; i < k; i++) {
        if (i && a[i] <= ce) { if (b[i] > ce) ce = b[i]; continue; }
        if (i) sum += ce - cs;
        cs = a[i]; ce = b[i];
    }
    return k ? sum + (ce - cs) : 0;
}

// ---- init ----
int vkn_mprof_init(const vkn_mprof_cfg *cfg) {
    if (!cfg || !cfg->nctx || cfg->nctx > VKN_MP_CTX) { vkn_logf(RED "mprof: %u contexts: not 1..%d, no measurement", cfg ? cfg->nctx : 0, VKN_MP_CTX); return -1; }
    if (!g_c) { g_c = calloc(VKN_MP_CTX, sizeof *g_c); if (!g_c) { vkn_logf(RED "mprof: out of memory"); return -1; } }
    g.level = cfg->level < 0 ? 0 : cfg->level > 3 ? 3 : cfg->level; g.nctx = cfg->nctx; g.pass_key = cfg->pass_key; g.stamps0 = cfg->stamps0 != 0;
    for (uint32_t i = 0; i < g.nctx; i++) snprintf(g.names[i], sizeof g.names[i], "%s", cfg->ctx_names && cfg->ctx_names[i] ? cfg->ctx_names[i] : "ctx");
    if (!cfg->ctx_names) for (uint32_t i = 0; i < g.nctx; i++) snprintf(g.names[i], sizeof g.names[i], "ctx%u", i);
    for (uint32_t i = 0; i < VKN_MP_CTX; i++) g.parent[i] = (uint8_t)(cfg->ctx_parent && i < g.nctx && cfg->ctx_parent[i] < g.nctx ? cfg->ctx_parent[i] : i);   // [fps 29.11]
    g.steps = cfg->canary_steps ? cfg->canary_steps : 4096;
    g.ref_us = (cfg->canary_ref_us > 0 ? cfg->canary_ref_us : 238.0) * (double)g.steps / 4096.0;   // (a chain: time ~ steps)
    g.detail_ns = (uint64_t)(cfg->detail_s ? cfg->detail_s : g.level >= 2 ? 2 : 10) * 1000000000ull;
    g.init_ns = now(); atomic_store(&g.next_detail_ns, g.init_ns + 2000000000ull);   // the first detailed frame 2 s in
    for (uint32_t i = 0; i < VKN_MP_CTX; i++) { vkn_mprof_h[i].dleft = g.level >= 3 ? DPERIOD : 0xffffffffu; vkn_mprof_h[i].don = 0; }
    { const uint64_t a = now(); for (int i = 0; i < 64; i++) (void)now(); g.timer_ns = (double)(now() - a) / 65.0; }
    if (g.level >= 1 && !g.ep) g.ep = calloc(1, sizeof *g.ep);
    if (g.level >= 3 && !g.cum) g.cum = calloc(CUM, sizeof *g.cum);
    vkn_mprof_on = 1;
    if (g.level)
        vkn_logf("mprof: DM_VK_NATIVE_PROF=%d: GPU time of every recording (top / bottom stamps), a detailed frame (every pass and compute group) every %llu s, "
                 "the old path's canary (%u steps, ref %.0f us = its top clock) every 10 s%s; up to %d segments a recording",
                 g.level, (unsigned long long)(g.detail_ns / 1000000000ull), g.steps, g.ref_us,
                 g.level >= 3 ? "; draw parts on 1 of 64 draws (the timer read subtracted), top 20 by ms since start" : "", MAXSEG);
    else if (g.stamps0) vkn_logf("mprof: DM_VK_NATIVE_PROF=0: frame counters (the 10 s PERF line) + [3.14] the top / bottom stamps of every recording (the frame's GPU time: "
                                 "gpu_ms, ADPF); no canary, no detailed frame");
    else vkn_logf("mprof: DM_VK_NATIVE_PROF=0: frame counters only (the 10 s PERF line); no timestamps");
    if (g.level >= 3) vkn_logf("mprof: timer read %.0f ns", g.timer_ns);
    return 0;
}
int vkn_mprof_level(void) { return g.level; }

// ---- timestamps ----
static int ts_ready(void) {   // under no lock: first recordings race into it; the mutex makes it once
    if (__atomic_load_n(&g.ts_ok, __ATOMIC_ACQUIRE)) return 1;
    if (__atomic_load_n(&g.ts_tried, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&g.mu);
    if (!g.ts_tried) {
        const vkn_dev *d = vkn_device();
        if (d) {
            uint32_t n = 0; VkQueueFamilyProperties qf[16];
            vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &n, NULL); if (n > 16) n = 16;
            vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &n, qf);
            const uint32_t bits = d->family < n ? qf[d->family].timestampValidBits : 0;
            if (!bits || !(d->props.limits.timestampPeriod > 0)) vkn_logf("mprof: queue family %u has timestampValidBits %u (period %g ns): no GPU times on this device", d->family, bits, (double)d->props.limits.timestampPeriod);
            else {
                const VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = VKN_MP_CTX * RING * QPR};
                const VkResult r = vkCreateQueryPool(d->dev, &qi, NULL, &g.qp);
                if (r != VK_SUCCESS) { g.qp = VK_NULL_HANDLE; vkn_logf(RED "mprof: vkCreateQueryPool of %u timestamps failed (VkResult %d): no GPU times", qi.queryCount, (int)r); }
                else {
                    g.dev = d->dev; g.period_ns = d->props.limits.timestampPeriod; g.mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
                    vkn_logf("mprof: GPU timestamps: %u valid bits, %.3f ns a tick, pool of %u (%d contexts x %d slots x %d)", bits, g.period_ns, qi.queryCount, VKN_MP_CTX, RING, QPR);
                    __atomic_store_n(&g.ts_ok, 1, __ATOMIC_RELEASE);
                }
            }
            __atomic_store_n(&g.ts_tried, 1, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g.mu);
    return __atomic_load_n(&g.ts_ok, __ATOMIC_ACQUIRE);
}
static double tick_ms(uint64_t a, uint64_t b) { return (double)((b - a) & g.mask) * g.period_ns / 1e6; }
static uint32_t qbase(uint32_t ctx, uint32_t slot) { return (ctx * RING + slot) * QPR; }
static void stamp(ctxst *c, VkCommandBuffer cb, uint32_t ctx, uint32_t q) { vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g.qp, qbase(ctx, c->slot) + q); }

// ---- the canary (the old path's program; made once, under mu) ----
static int canary_make_locked(void) {
    if (g.canary_state) return g.canary_state > 0;
    const vkn_dev *d = vkn_device(); g.canary_state = -1;
    if (!d) return 0;
    const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof k_canary_spv, .pCode = k_canary_spv};
    const VkDescriptorSetLayoutBinding lb = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &lb};
    const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    const char *w = NULL;
    if (vkn_drvw_csm(d->dev, &mi, NULL, &g.cmod) != VK_SUCCESS) { g.cmod = VK_NULL_HANDLE; w = "module"; }
    else if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &g.cdsl) != VK_SUCCESS) { g.cdsl = VK_NULL_HANDLE; w = "set layout"; }
    else {
        const VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g.cdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(d->dev, &pi, NULL, &g.cpl) != VK_SUCCESS) { g.cpl = VK_NULL_HANDLE; w = "pipeline layout"; }
    }
    if (!w) {
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g.cpl};
        ci.stage = (VkPipelineShaderStageCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = g.cmod, .pName = "main"};
        if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g.cpipe) != VK_SUCCESS || !g.cpipe) { g.cpipe = VK_NULL_HANDLE; w = "pipeline"; }
    }
    if (!w) {
        const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
        const VkDescriptorPoolCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
        const VkDescriptorSetAllocateInfo sa = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g.cdsl};
        if (vkCreateDescriptorPool(d->dev, &dci, NULL, &g.cdp) != VK_SUCCESS) { g.cdp = VK_NULL_HANDLE; w = "descriptor pool"; }
        else { VkDescriptorSetAllocateInfo s2 = sa; s2.descriptorPool = g.cdp; if (vkAllocateDescriptorSets(d->dev, &s2, &g.cset) != VK_SUCCESS) w = "descriptor set"; }
    }
    if (!w && vkn_block_alloc(VKN_ARENA_STATIC, 256, 256, &g.cblk)) w = "output buffer";
    if (!w) {
        const VkDescriptorBufferInfo bi = {g.cblk.buf, g.cblk.off, 256};
        const VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g.cset, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        vkUpdateDescriptorSets(d->dev, 1, &wr, 0, NULL);
        g.canary_state = 1;
        vkn_logf("mprof: canary ready (the old path's xbg_gpubench_canary SPIR-V, %u words, %u steps)", (unsigned)(sizeof k_canary_spv / 4), g.steps);
        return 1;
    }
    vkn_logf(RED "mprof: canary: %s refused: no clock normalisation (gpu_ms_norm absent)", w);
    return 0;
}
static void full_barrier(VkCommandBuffer cb) {
    const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}

// ---- harvest: the stamps of the previous recording of (ctx, slot) -> the tables ----
static void ep_print_locked(epoch *e, const char *why);
static void cum_add_locked(const epoch *e);
static void frame_add_locked(fent *e) {
    if (!e->n) return;
    const uint64_t span = (e->bot - e->top) & g.mask;
    g.w_frames++; g.w_span += span > e->canary ? span - e->canary : span; g.w_busy += e->busy;
    if (e->cls > 1) {   // [3.5 26.11] (bit 0 = class 0 = untagged: a frame of untagged recordings only is no class)
        const uint32_t m = e->cls & ~1u;
        if (m & (m - 1)) g.w_tag_mixed++;
        else { const int k = __builtin_ctz(m); if (k < VKN_MP_TAGS) { g.w_tag_fr[k]++; g.w_tag_busy[k] += e->busy; } }
    }
    const uint64_t uni = vkn_mprof_union_ticks(&e->iv[0].a, e->niv, e->top, g.mask);   // [fps 29.11]
    g.w_uni += uni;
    g.last_gpu_ms = (double)uni * g.period_ns / 1e6;
    atomic_fetch_add_explicit(&c_frames_gpu, 1, RLX);
}
static void harvest(uint32_t ctx, uint32_t slot) {
    ctxst *c = &g_c[ctx]; slotrec *sl = &c->sl[slot];
    if (!sl->pending) return;
    sl->pending = 0;
    const uint32_t base = qbase(ctx, slot);
    uint64_t t[2], cn[2] = {0, 0}, ab[2] = {0, 0};
    if (vkGetQueryPoolResults(g.dev, g.qp, base, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) { atomic_fetch_add_explicit(&c_unready, 1, RLX); return; }
    // [fps 29.11] a split recording at level >= 1: [t0, end of A] + [start of the tail, t1] (its chunks are stamped on their own)
    const int split = sl->split && vkGetQueryPoolResults(g.dev, g.qp, base + 4, 2, sizeof ab, ab, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
                      ((ab[0] - t[0]) & g.mask) <= ((t[1] - t[0]) & g.mask) && ((ab[1] - ab[0]) & g.mask) <= ((t[1] - ab[0]) & g.mask);
    const uint64_t ticks = split ? ((ab[0] - t[0]) & g.mask) + ((t[1] - ab[1]) & g.mask) : (t[1] - t[0]) & g.mask;
    const uint32_t pc = g.parent[ctx];
    const double rec_ms = tick_ms(t[0], t[1]);
    if (!(rec_ms >= 0 && rec_ms < 2000.0)) { atomic_fetch_add_explicit(&c_bad, 1, RLX); return; }
    int canary_ok = 0;
    if (sl->canary) canary_ok = vkGetQueryPoolResults(g.dev, g.qp, base + 2, 2, sizeof cn, cn, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ((cn[1] - cn[0]) & g.mask) > 0;
    int det_ok = 0;
    if (sl->detail && sl->nseg) det_ok = vkGetQueryPoolResults(g.dev, g.qp, base + 6, 2 * sl->nseg, sizeof(uint64_t) * 2 * sl->nseg, c->q, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    atomic_fetch_add_explicit(&c_ts_recs, 1, RLX);
    pthread_mutex_lock(&g.mu);
    g.w_ctx_ticks[pc] += ticks; g.w_ctx_n[pc] += pc == ctx;   // [fps 29.11] a chunk's time to its parent (a recording each: the parent's)
    if (sl->tag && sl->tag < VKN_MP_TAGS) { g.w_tag_ticks[sl->tag][pc] += ticks; g.w_tag_n[sl->tag][pc] += pc == ctx; }   // [3.5 26.11]
    fent *f = &g.fr[sl->frame % FR];
    if (f->tag != sl->frame || !f->n) { frame_add_locked(f); memset(f, 0, sizeof *f); f->tag = sl->frame; f->top = t[0]; f->bot = t[1]; }
    if (((t[0] - f->top) & g.mask) > (g.mask >> 1)) f->top = t[0];   // earlier (wrap-safe compare)
    if (((f->bot - t[1]) & g.mask) > (g.mask >> 1)) f->bot = t[1];
    f->busy += ticks; f->n++; f->cls |= 1u << (sl->tag < VKN_MP_TAGS ? sl->tag : 0);
    if (split && f->niv + 1 < FIV) { f->iv[f->niv].a = t[0]; f->iv[f->niv].b = ab[0]; f->niv++; f->iv[f->niv].a = ab[1]; f->iv[f->niv].b = t[1]; f->niv++; }
    else if (f->niv < FIV) { f->iv[f->niv].a = t[0]; f->iv[f->niv].b = t[1]; f->niv++; }   // [fps 29.11] (more than FIV recordings a frame: never
    else { fiv *l = &f->iv[FIV - 1]; if (((t[1] - l->b) & g.mask) < (g.mask >> 1)) l->b = t[1]; }    // with 13 contexts; the rest extends the last)
    if (sl->canary) {
        if (canary_ok) {
            const double us = (double)((cn[1] - cn[0]) & g.mask) * g.period_ns / 1000.0;
            f->canary += (cn[1] - cn[0]) & g.mask;
            g.canary_last_us = us; if (g.canary_best_us <= 0 || us < g.canary_best_us) g.canary_best_us = us;
            g.w_canary_us += us; g.w_canary_n++; g.canary_n++; atomic_fetch_add_explicit(&c_canary, 1, RLX);
        } else atomic_fetch_add_explicit(&c_canary_fail, 1, RLX);
    }
    if (sl->detail && g.ep) {
        epoch *e = g.ep;
        if (sl->epoch > e->id) {   // a new detailed frame: the previous one goes out first (if it was not printed yet)
            if (e->id && e->nrep && !e->printed) ep_print_locked(e, "next detailed frame");
            memset(e, 0, sizeof *e); e->id = sl->epoch; e->frame = sl->frame; e->start_ns = now(); e->top = t[0]; e->bot = t[1];
        }
        if (sl->epoch == e->id) {
            e->nrep++; if (pc < 32) e->ctxmask |= 1u << pc;
            if (((t[0] - e->top) & g.mask) > (g.mask >> 1)) e->top = t[0];
            if (((e->bot - t[1]) & g.mask) > (g.mask >> 1)) e->bot = t[1];
            e->ctx_ms[pc] += split ? (double)ticks * g.period_ns / 1e6 : rec_ms; e->over += sl->over;
            if (det_ok) for (uint32_t i = 0; i < sl->nseg; i++) {
                const seg *s = &sl->s[i];
                const double ms = tick_ms(c->q[2 * i], c->q[2 * i + 1]);
                if (!(ms >= 0 && ms < 2000.0)) continue;
                e->seg_ms += ms; e->nseg++; e->ctx_seg[pc]++; e->load_mb += s->load_mb; e->store_mb += s->store_mb;
                if (s->kind == SEG_PASS) e->npasses++; else e->ngroups++;
                uint32_t k = 0; for (; k < e->nk; k++) if (kind_eq(&e->k[k], pc, s)) break;   // [fps 29.11] a chunk's passes: the parent's kinds
                if (k == e->nk) {
                    if (e->nk >= KMAX) continue;
                    kind *n = &e->k[e->nk++]; memset(n, 0, sizeof *n);
                    n->kind = s->kind; n->ncolor = s->ncolor; n->samples = s->samples; n->ctx = (uint8_t)pc; n->fmt0 = s->fmt0; n->dfmt = s->dfmt; n->w = s->w; n->h = s->h; n->key = s->key;
                }
                kind *n = &e->k[k]; n->n++; n->draws += s->draws; n->disp += s->disp; n->ms += ms; n->load_mb += s->load_mb; n->store_mb += s->store_mb;
                n->ib_mb += s->ib_mb; n->vb_mb += s->vb_mb; n->tex_mb += s->tex_mb; n->ntex += s->ntex; n->nind += s->nind; n->nrd += s->nrd;   // [0.6]
                e->ib_mb += s->ib_mb; e->vb_mb += s->vb_mb; e->tex_mb += s->tex_mb; e->ntex += s->ntex; e->nrd += s->nrd;
            }
            else if (sl->nseg) atomic_fetch_add_explicit(&c_unready, 1, RLX);
        }
    }
    pthread_mutex_unlock(&g.mu);
}

// ---- the recorder ----
static void group_close(ctxst *c, VkCommandBuffer cb, uint32_t ctx);
static void seg_close(ctxst *c, VkCommandBuffer cb, uint32_t ctx);
void vkn_mprof_rec_begin_(uint32_t ctx, uint32_t slot, VkCommandBuffer cb, uint64_t frame) {
    if (ctx >= g.nctx || slot >= RING || !cb) return;
    ctxst *c = &g_c[ctx];
    if (c->rec) atomic_fetch_add_explicit(&c_lost, 1, RLX);   // the previous recording never closed
    c->rec = 1; c->cb = cb; c->slot = slot; c->frame = frame; c->t0 = now();
    c->passes = c->disp = 0; c->pass_open = c->in_group = c->canary = 0; c->detail = 0; c->ts = 0; c->a_end = 0;
    c->draws0 = vkn_mprof_h[ctx].draws;
    vkn_mprof_h[ctx].rd = vkn_mprof_h[ctx].rpend = 0; c->p_ib = c->p_vb = 0; c->p_ind = c->p_n = c->p_nimg = 0;   // [0.6]
    if ((g.level < 1 && !g.stamps0) || !ts_ready()) return;
    harvest(ctx, slot);
    if (g.level < 1) {   // [3.14] level 0 with stamps: the two of the recording, nothing else
        slotrec *s0 = &c->sl[slot];
        s0->nseg = s0->over = 0; s0->detail = 0; s0->canary = 0; s0->split = 0; s0->frame = frame; s0->epoch = 0; s0->tag = 0;
        vkCmdResetQueryPool(cb, g.qp, qbase(ctx, slot), 4);
        stamp(c, cb, ctx, 0);
        c->ts = 1;
        return;
    }
    // a detailed frame: the first context to begin after the interval starts a new epoch; every context's first recording after it is detailed
    uint64_t nd = atomic_load_explicit(&g.next_detail_ns, RLX); const uint64_t t = c->t0;
    if (t >= nd && atomic_compare_exchange_strong(&g.next_detail_ns, &nd, t + g.detail_ns)) { atomic_fetch_add(&g.epoch, 1); atomic_store_explicit(&g.canary_want, 1, RLX); atomic_fetch_add_explicit(&c_detail, 1, RLX); }
    const uint64_t ep = atomic_load(&g.epoch);
    if (ep && ep != c->last_epoch) { c->detail = 1; c->last_epoch = ep; c->epoch = ep; }
    slotrec *sl = &c->sl[slot];
    sl->nseg = sl->over = 0; sl->detail = c->detail; sl->canary = 0; sl->split = 0; sl->frame = frame; sl->epoch = c->epoch; sl->tag = 0;
    vkCmdResetQueryPool(cb, g.qp, qbase(ctx, slot), c->detail ? QPR : 6);   // [fps 29.11] (6: the split stamps)
    stamp(c, cb, ctx, 0);
    c->ts = 1;
    vkn_mprof_h[ctx].rd = g.level >= 3 && c->detail;   // [0.6] the draws of this recording note what they read
}
// [5.20 V0 1.12] vkn_mprof.h: the open recording of ctx is a detailed one (its passes are stamped)
int vkn_mprof_rec_detailed(uint32_t ctx) { return vkn_mprof_on && g_c && ctx < g.nctx && g_c[ctx].rec && g_c[ctx].detail; }
// [fps 29.11] vkn_mprof.h: the recording of ctx goes on in another buffer (P3 split). A compute group / pass still timed closes in the old
// buffer (part A); the bottom stamp, later segments and the canary go into the new one.
void vkn_mprof_rec_part_end_(uint32_t ctx) {   // before part A's vkEndCommandBuffer (vkn_mtf_split)
    if (ctx >= g.nctx) return;
    ctxst *c = &g_c[ctx];
    if (!c->rec || !c->ts) return;
    if (c->detail) { group_close(c, c->cb, ctx); if (c->pass_open) { seg_close(c, c->cb, ctx); c->pass_open = 0; } }
    if (g.level >= 1 && !c->sl[c->slot].split) { stamp(c, c->cb, ctx, 4); c->a_end = 1; }   // part A ends (the tail's start: vkn_mprof_rec_switch)
}
void vkn_mprof_rec_switch_(uint32_t ctx, VkCommandBuffer cb) {
    if (ctx >= g.nctx || !cb) return;
    ctxst *c = &g_c[ctx];
    if (!c->rec || cb == c->cb) return;
    if (c->ts && c->detail) { group_close(c, c->cb, ctx); if (c->pass_open) { seg_close(c, c->cb, ctx); c->pass_open = 0; } }   // (part_end did it: nothing open)
    if (c->a_end) { stamp(c, cb, ctx, 5); c->sl[c->slot].split = 1; c->a_end = 0; }   // the tail starts
    c->cb = cb;
    atomic_fetch_add_explicit(&c_switches, 1, RLX);
}
// [3.5 26.11] the class of the open recording of ctx (vkn_mprof.h); a recording without timestamps keeps nothing
void vkn_mprof_rec_tag_(uint32_t ctx, uint32_t tag) {
    if (ctx >= g.nctx || tag >= VKN_MP_TAGS) return;
    ctxst *c = &g_c[ctx];
    if (!c->rec || !c->ts) return;
    c->sl[c->slot].tag = tag;
}
void vkn_mprof_tag_names(const char *const names[VKN_MP_TAGS]) {
    pthread_mutex_lock(&g.mu);
    for (int k = 0; k < VKN_MP_TAGS; k++) snprintf(g.tag_names[k], sizeof g.tag_names[k], "%s", names && names[k] ? names[k] : "");
    pthread_mutex_unlock(&g.mu);
}
static seg *seg_open(ctxst *c, VkCommandBuffer cb, uint32_t ctx, int kind) {
    slotrec *sl = &c->sl[c->slot];
    if (sl->nseg >= MAXSEG) { sl->over++; atomic_fetch_add_explicit(&c_over, 1, RLX); return NULL; }
    seg *s = &sl->s[sl->nseg]; memset(s, 0, sizeof *s); s->kind = (uint8_t)kind;
    if (kind == SEG_PASS && c->tn) { memset(c->tset, 0, sizeof c->tset); c->tn = 0; }   // [0.6] distinct images a pass
    stamp(c, cb, ctx, 6 + 2 * sl->nseg);
    return s;
}
// [0.6 27.11] the noted reads -> the open pass segment s (NULL: dropped - no timed pass is open)
static void read_book(ctxst *c, uint32_t ctx, seg *s) {
    vkn_mprof_h[ctx].rpend = 0;
    if (s) {
        s->ib_mb += (float)(c->p_ib / 1048576.0); s->vb_mb += (float)(c->p_vb / 1048576.0); s->nind += c->p_ind; s->nrd += c->p_n;
        for (uint32_t i = 0; i < c->p_nimg; i++) {
            vkn_img *im = c->p_img[i]; if (!im) continue;
            uint32_t h = (uint32_t)(((uintptr_t)im >> 4) * 0x9e3779b1u) & (TSET - 1), k = 0;
            for (; k < TSET && c->tset[h] && c->tset[h] != im; k++) h = (h + 1) & (TSET - 1);
            if (k == TSET || c->tset[h] == im || c->tn >= TSET * 3 / 4) continue;   // (seen in this pass already / the set is full)
            c->tset[h] = im; c->tn++; s->ntex++; s->tex_mb += (float)(im->need / 1048576.0);
        }
    }
    c->p_ib = c->p_vb = 0; c->p_ind = c->p_n = c->p_nimg = 0;
}
void vkn_mprof_read_note(uint32_t ctx, uint64_t ib, uint64_t vb, int indirect, vkn_img *const *imgs, uint32_t nimg) {
    if (ctx >= g.nctx || !g_c) return;
    ctxst *c = &g_c[ctx];
    if (!c->rec || !c->detail) return;
    // (every draw that reaches its pass books its note there at once - vkn_mprof_draw in vkn_rp_inside; a note still open now belongs to a
    // draw that was dropped after noting: not counted. Booking at a pass END would be wrong: a draw's lazy begin ends the previous pass first)
    if (vkn_mprof_h[ctx].rpend) { c->p_ib = c->p_vb = 0; c->p_ind = c->p_n = c->p_nimg = 0; }
    c->p_ib += ib; c->p_vb += vb; c->p_ind += indirect != 0; c->p_n++;
    for (uint32_t i = 0; i < nimg && c->p_nimg < RIMG; i++) c->p_img[c->p_nimg++] = imgs[i];
    vkn_mprof_h[ctx].rpend = 1;
}
void vkn_mprof_read_commit_(uint32_t ctx) {
    if (ctx >= g.nctx || !g_c) { if (ctx < VKN_MP_CTX) vkn_mprof_h[ctx].rpend = 0; return; }
    ctxst *c = &g_c[ctx]; slotrec *sl = &c->sl[c->slot];
    read_book(c, ctx, c->rec && c->detail && c->pass_open ? &sl->s[sl->nseg] : NULL);
}
static void seg_close(ctxst *c, VkCommandBuffer cb, uint32_t ctx) {
    slotrec *sl = &c->sl[c->slot];
    seg *s = &sl->s[sl->nseg];
    stamp(c, cb, ctx, 7 + 2 * sl->nseg);
    if (s->kind == SEG_PASS) s->draws = vkn_mprof_h[ctx].draws - s->d0;
    sl->nseg++; atomic_fetch_add_explicit(&c_segs, 1, RLX);
}
static void group_close(ctxst *c, VkCommandBuffer cb, uint32_t ctx) { if (c->in_group) { if (c->in_group > 0) seg_close(c, cb, ctx); c->in_group = 0; } }
void vkn_mprof_dump_note_(uint32_t ctx, const vkn_mprof_pass *p);   // vkn_mprof_dump.c
extern int vkn_mprof_dump_collect;
void vkn_mprof_pass_begin_(uint32_t ctx, VkCommandBuffer cb, const vkn_mprof_pass *p) {
    if (ctx >= g.nctx || !p) return;
    ctxst *c = &g_c[ctx];
    c->passes++;
    if (__atomic_load_n(&vkn_mprof_dump_collect, __ATOMIC_RELAXED)) vkn_mprof_dump_note_(ctx, p);
    if (!c->rec || !c->detail || cb != c->cb) return;
    group_close(c, cb, ctx);
    if (c->pass_open) seg_close(c, cb, ctx);   // (vkn_rpass always ends a pass first: not expected)
    seg *s = seg_open(c, cb, ctx, SEG_PASS);
    c->pass_open = s ? 1 : 0;
    if (!s) return;
    s->ncolor = (uint8_t)p->ncolor; s->samples = (uint8_t)(p->samples ? p->samples : 1); s->w = p->w; s->h = p->h; s->dfmt = (uint32_t)p->depth;
    for (uint32_t i = 0; i < p->ncolor && i < VKN_MP_COLORS; i++) if (p->img[i]) { s->fmt0 = (uint32_t)p->color[i]; break; }
    double ld, st; vkn_mprof_pass_mb(p, &ld, &st); s->load_mb = (float)ld; s->store_mb = (float)st;
    s->key = g.pass_key ? g.pass_key(ctx) : 0;
    s->d0 = vkn_mprof_h[ctx].draws;
}
void vkn_mprof_pass_end_(uint32_t ctx, VkCommandBuffer cb) {
    if (ctx >= g.nctx) return;
    ctxst *c = &g_c[ctx];
    if (!c->pass_open || cb != c->cb) return;
    seg_close(c, cb, ctx); c->pass_open = 0;
}
void vkn_mprof_dispatch_(uint32_t ctx, VkCommandBuffer cb, uint64_t key) {
    if (ctx >= g.nctx) return;
    ctxst *c = &g_c[ctx];
    c->disp++;
    if (!c->rec || !c->detail || cb != c->cb) return;
    if (c->pass_open) { seg_close(c, cb, ctx); c->pass_open = 0; }   // (the callers end the pass first)
    if (!c->in_group) { seg *s = seg_open(c, cb, ctx, SEG_COMP); c->in_group = s ? 1 : -1; if (s) s->key = key; }
    if (c->in_group > 0) c->sl[c->slot].s[c->sl[c->slot].nseg].disp++;
}
void vkn_mprof_rec_close_(uint32_t ctx, VkCommandBuffer cb) {
    if (ctx >= g.nctx) return;
    ctxst *c = &g_c[ctx];
    if (!c->rec || cb != c->cb) return;
    const uint32_t draws = vkn_mprof_h[ctx].draws - c->draws0;
    atomic_fetch_add_explicit(&c_recs[ctx], 1, RLX); atomic_fetch_add_explicit(&c_rec_ns[ctx], now() - c->t0, RLX);
    atomic_fetch_add_explicit(&c_passes, c->passes, RLX); atomic_fetch_add_explicit(&c_draws, draws, RLX); atomic_fetch_add_explicit(&c_disp, c->disp, RLX);
    if (c->ts) {
        group_close(c, cb, ctx);
        if (c->pass_open) { seg_close(c, cb, ctx); c->pass_open = 0; }
        stamp(c, cb, ctx, 1);
        slotrec *sl = &c->sl[c->slot];
        int want = 1;
        if (atomic_load_explicit(&g.canary_want, RLX) && atomic_compare_exchange_strong(&g.canary_want, &want, 0)) {
            pthread_mutex_lock(&g.mu); const int ok = canary_make_locked(); pthread_mutex_unlock(&g.mu);
            if (ok) {
                full_barrier(cb);
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.cpipe);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g.cpl, 0, 1, &g.cset, 0, NULL);
                vkCmdPushConstants(cb, g.cpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &g.steps);
                stamp(c, cb, ctx, 2); vkCmdDispatch(cb, 1, 1, 1); stamp(c, cb, ctx, 3);
                full_barrier(cb);
                sl->canary = 1;
            }
        }
        sl->pending = 1;
    }
    c->rec = 0; c->ts = 0; c->detail = 0;
    vkn_mprof_h[ctx].rd = vkn_mprof_h[ctx].rpend = 0; c->p_nimg = c->p_n = 0;   // [0.6]
}

// ---- draw parts ----
static int thread_slot(void) {
    if (t_slot >= 0) return t_slot;
    const uint32_t i = atomic_fetch_add(&t_n, 1);
    t_slot = i < THR ? (int)i : THR - 1;
    if (i < THR) atomic_store(&t_tid[i], (int)syscall(SYS_gettid));
    return t_slot;
}
void vkn_mprof_draw_slow(uint32_t ctx) {
    vkn_mprof_hot *h = &vkn_mprof_h[ctx];
    if (h->don) { h->don = 0; atomic_fetch_add_explicit(&g_c[ctx].dunended, 1, RLX); }
    if (h->dleft) return;
    if (g.level < 3) { h->dleft = 0xffffffffu; return; }
    h->dleft = DPERIOD; h->don = 1; h->dlast = now();
    atomic_fetch_add_explicit(&g_c[ctx].dsamples, 1, RLX);
    const int ts = thread_slot(); atomic_fetch_add_explicit(&t_samples[ts], 1, RLX);
}
void vkn_mprof_mark_slow(uint32_t ctx, int part) {
    vkn_mprof_hot *h = &vkn_mprof_h[ctx];
    const uint64_t t = now();
    if ((unsigned)part >= VKN_MP_DPARTS) part = VKN_MP_D_TAIL;
    const uint64_t d = t - h->dlast; h->dlast = t;
    atomic_fetch_add_explicit(&g_c[ctx].dacc[part], d, RLX); atomic_fetch_add_explicit(&g_c[ctx].dcnt[part], 1, RLX);
    atomic_fetch_add_explicit(&t_acc[thread_slot()][part], d, RLX);
}
void vkn_mprof_end_slow(uint32_t ctx) { vkn_mprof_mark_slow(ctx, VKN_MP_D_TAIL); vkn_mprof_h[ctx].don = 0; }
uint64_t vkn_mprof_pre_slow(uint32_t ctx) { (void)ctx; return g.level >= 3 ? now() : 0; }   // [хвосты 26.11]
void vkn_mprof_pre_end_slow(uint32_t ctx, int part, uint64_t t0) {
    if (ctx >= VKN_MP_CTX) return;
    if ((unsigned)part >= VKN_MP_DPARTS) part = VKN_MP_D_TAIL;
    const uint64_t d = now() - t0;
    atomic_fetch_add_explicit(&g_c[ctx].dacc[part], d, RLX); atomic_fetch_add_explicit(&g_c[ctx].dcnt[part], 1, RLX);
    atomic_fetch_add_explicit(&t_acc[thread_slot()][part], d, RLX);
}

// ---- lines ----
static const char *const k_dpart[VKN_MP_DPARTS] = {"state+pipeline", "set0", "heap set", "ubo16", "vb/ib", "visibility", "pass", "vkCmdDraw", "tail"};
static void kind_name(const kind *k, char *b, size_t n) {
    char f0[16], fd[16];
    if (k->kind == SEG_COMP) { snprintf(b, n, "%s compute cs=%016llx", g.names[k->ctx], (unsigned long long)k->key); return; }
    const char *a = vkn_mprof_fmt_name((VkFormat)k->fmt0, f0), *dd = vkn_mprof_fmt_name((VkFormat)k->dfmt, fd);
    char fs[24]; if (k->key == VKN_MP_KEY_NOFS) snprintf(fs, sizeof fs, "none"); else if (k->key) snprintf(fs, sizeof fs, "%016llx", (unsigned long long)k->key); else snprintf(fs, sizeof fs, "?");
    if (k->ncolor > 1) snprintf(b, n, "%s pass fs=%s %s(+%u)%s%s %ux%u%s", g.names[k->ctx], fs, a, k->ncolor - 1, k->dfmt ? " +" : "", k->dfmt ? dd : "", k->w, k->h, k->samples > 1 ? " msaa" : "");
    else if (k->ncolor == 1 && k->fmt0) snprintf(b, n, "%s pass fs=%s %s%s%s %ux%u%s", g.names[k->ctx], fs, a, k->dfmt ? " +" : "", k->dfmt ? dd : "", k->w, k->h, k->samples > 1 ? " msaa" : "");
    else snprintf(b, n, "%s pass fs=%s depth-only %s %ux%u%s", g.names[k->ctx], fs, dd, k->w, k->h, k->samples > 1 ? " msaa" : "");
}
static int kind_cmp(const void *a, const void *b) { const double x = ((const kind *)a)->ms, y = ((const kind *)b)->ms; return x < y ? 1 : x > y ? -1 : 0; }
static void ep_print_locked(epoch *e, const char *why) {
    e->printed = 1;
    const double frame_ms = tick_ms(e->top, e->bot);
    double busy = 0; for (uint32_t i = 0; i < g.nctx; i++) busy += e->ctx_ms[i];
    qsort(e->k, e->nk, sizeof *e->k, kind_cmp);
    char note[128]; note[0] = 0;
    if (e->over) snprintf(note, sizeof note, "; %u segments over %d a recording untimed (in outside)", e->over, MAXSEG);
    vkn_logf("gpu by pass (frame %llu, detailed #%llu, %s): frame %.2f ms (first top .. last bottom), contexts busy %.2f ms (%u reported); passes %u + compute groups %u = %.2f ms "
             "in %u kinds; outside them %.2f ms (barriers, copies, image clears, gaps); MB a frame: load %.1f, store %.1f%s",
             (unsigned long long)e->frame, (unsigned long long)e->id, why, frame_ms, busy, e->nrep, e->npasses, e->ngroups, e->seg_ms, e->nk, busy - e->seg_ms, e->load_mb, e->store_mb, note);
    const uint32_t top = g.level >= 2 ? e->nk : e->nk < TOP ? e->nk : TOP;
    for (uint32_t i = 0; i < top; i++) {
        const kind *k = &e->k[i]; char nm[160]; kind_name(k, nm, sizeof nm);
        vkn_logf("gpu by pass: %2u. %6.3f ms %5.1f %%  %s  x%u, draws %u, dispatches %u, MB load %.2f store %.2f", i + 1, k->ms, busy > 0 ? 100.0 * k->ms / busy : 0.0, nm, k->n, k->draws, k->disp, k->load_mb, k->store_mb);
    }
    if (top < e->nk) {
        double ms = 0; uint32_t n = 0; for (uint32_t i = top; i < e->nk; i++) { ms += e->k[i].ms; n += e->k[i].n; }
        vkn_logf("gpu by pass: the rest: %6.3f ms %5.1f %% in %u more kinds (%u segments)", ms, busy > 0 ? 100.0 * ms / busy : 0.0, e->nk - top, n);
    }
    if (g.level >= 3 && e->nrd) {   // [0.6 27.11] what the passes read (the same kinds, the same order; tools/rprof_fit.py)
        vkn_logf("read by pass (frame %llu, detailed #%llu): draws measured %u: index %.2f MB, vertex %.2f MB (index range x stride), textures %u (distinct a pass, summed) = %.1f MB of images",
                 (unsigned long long)e->frame, (unsigned long long)e->id, e->nrd, e->ib_mb, e->vb_mb, e->ntex, e->tex_mb);
        for (uint32_t i = 0; i < top; i++) {
            const kind *k = &e->k[i]; if (k->kind != SEG_PASS) continue;
            char nm[160]; kind_name(k, nm, sizeof nm);
            vkn_logf("read by pass: %2u. %6.3f ms  %s  x%u, draws %u (measured %u, indirect %u): index MB %.3f, vertex MB %.3f, textures %u MB %.2f",
                     i + 1, k->ms, nm, k->n, k->draws, k->nrd, k->nind, k->ib_mb, k->vb_mb, k->ntex, k->tex_mb);
        }
    }
    char b[900]; int o = 0; b[0] = 0;
    for (uint32_t i = 0; i < g.nctx && o < (int)sizeof b - 48; i++) if (e->ctx_ms[i] > 0) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.2f (%u)", o ? ", " : "", g.names[i], e->ctx_ms[i], e->ctx_seg[i]);
    vkn_logf("gpu by pass: by context (ms, segments): %s", o ? b : "none");
    if (g.cum) cum_add_locked(e);
}
static void cum_add_locked(const epoch *e) {
    g.cum_epochs++;
    for (uint32_t i = 0; i < e->nk; i++) {
        const kind *k = &e->k[i]; uint32_t j = 0;
        for (; j < g.ncum; j++) { const kind *x = &g.cum[j]; if (x->ctx == k->ctx && x->kind == k->kind && x->key == k->key && x->fmt0 == k->fmt0 && x->dfmt == k->dfmt && x->ncolor == k->ncolor && x->w == k->w && x->h == k->h) break; }
        if (j == g.ncum) { if (g.ncum >= CUM) continue; g.cum[g.ncum] = *k; g.cum[g.ncum].epochs = 1; g.ncum++; continue; }
        kind *x = &g.cum[j]; x->n += k->n; x->draws += k->draws; x->disp += k->disp; x->ms += k->ms; x->load_mb += k->load_mb; x->store_mb += k->store_mb; x->epochs++;
    }
}
static void cum_print_locked(void) {
    if (!g.cum || !g.ncum || !g.cum_epochs) return;
    kind *t = malloc(sizeof *t * g.ncum); if (!t) return;
    memcpy(t, g.cum, sizeof *t * g.ncum);
    for (uint32_t i = 0; i < g.ncum; i++) t[i].ms /= (double)g.cum_epochs;   // ms a detailed frame
    qsort(t, g.ncum, sizeof *t, kind_cmp);
    double all = 0; for (uint32_t i = 0; i < g.ncum; i++) all += t[i].ms;
    const double ref = g.canary_best_us > 0 ? g.ref_us / g.canary_best_us : 0;
    vkn_logf("top 20 by ms (plan 7a step 3; %llu detailed frames since start, ms = average a detailed frame; norm = x %.0f / best canary %.1f us): %u kinds, %.2f ms",
             (unsigned long long)g.cum_epochs, g.ref_us, g.canary_best_us, g.ncum, all);
    for (uint32_t i = 0; i < g.ncum && i < TOP; i++) {
        char nm[160]; kind_name(&t[i], nm, sizeof nm);
        const double ep = (double)g.cum_epochs;
        vkn_logf("top 20 by ms: %2u. %6.3f ms (norm %6.3f) %5.1f %%  %s  in %u of %llu frames, x%.1f, draws %.0f, dispatches %.0f, MB load %.2f store %.2f", i + 1, t[i].ms, ref > 0 ? t[i].ms * ref : -1.0,
                 all > 0 ? 100.0 * t[i].ms / all : 0.0, nm, t[i].epochs, (unsigned long long)g.cum_epochs, t[i].n / ep, t[i].draws / ep, t[i].disp / ep, t[i].load_mb / ep, t[i].store_mb / ep);
    }
    free(t);
}

void vkn_mprof_frame_end(uint64_t frame) {
    (void)frame;
    if (!vkn_mprof_on) return;
    atomic_fetch_add_explicit(&c_frames, 1, RLX);
}
void vkn_mprof_census(void) {
    if (!vkn_mprof_on) return;
    static uint64_t p_frames, p_recs[VKN_MP_CTX], p_rec_ns[VKN_MP_CTX], p_passes, p_draws, p_disp, p_t, p_unready, p_dacc[VKN_MP_CTX][VKN_MP_DPARTS], p_dcnt[VKN_MP_CTX][VKN_MP_DPARTS],
        p_dsamp[VKN_MP_CTX], p_tacc[THR][VKN_MP_DPARTS], p_tsamp[THR];
    const uint64_t t = now(), frames = atomic_load(&c_frames), df = frames - p_frames;
    const double secs = (double)(t - (p_t ? p_t : g.init_ns)) / 1e9, fr = df ? (double)df : 1.0;
    if (!df) { p_t = t; return; }
    uint64_t rec_ns = 0, recs = 0, mx = 0; uint32_t mxc = 0, active = 0; double cpu_ms[VKN_MP_CTX];
    for (uint32_t i = 0; i < g.nctx; i++) {
        const uint64_t n = atomic_load(&c_rec_ns[i]) - p_rec_ns[i], r = atomic_load(&c_recs[i]) - p_recs[i]; rec_ns += n; recs += r; cpu_ms[i] = (double)n / fr / 1e6; active += r > 0;
        if (g.parent[i] != i && g.parent[i] < i) cpu_ms[g.parent[i]] += cpu_ms[i];   // [fps 29.11] a chunk's recording CPU to its parent (the parents come first)
        if (n > mx) { mx = n; mxc = i; }
    }
    const double passes = (double)(atomic_load(&c_passes) - p_passes) / fr, draws = (double)(atomic_load(&c_draws) - p_draws) / fr, disp = (double)(atomic_load(&c_disp) - p_disp) / fr;
    pthread_mutex_lock(&g.mu);
    for (uint32_t i = 0; i < FR; i++) if (g.fr[i].n && g.fr[i].tag + 4 < frames) { frame_add_locked(&g.fr[i]); memset(&g.fr[i], 0, sizeof g.fr[i]); }   // frames done: into the window
    const uint64_t wf = g.w_frames;
    const double gpu_ms = wf ? (double)g.w_busy * g.period_ns / 1e6 / (double)wf : -1.0, span_ms = wf ? (double)g.w_span * g.period_ns / 1e6 / (double)wf : -1.0;
    const double uni_ms = wf ? (double)g.w_uni * g.period_ns / 1e6 / (double)wf : -1.0;   // [fps 29.11]
    const double can = g.w_canary_n ? g.w_canary_us / (double)g.w_canary_n : g.canary_last_us;
    const double rel = can > 0 && g.canary_best_us > 0 ? g.canary_best_us / can : 0.0, norm = gpu_ms > 0 && can > 0 ? gpu_ms * g.ref_us / can : -1.0;
    double ctx_ms[VKN_MP_CTX];
    for (uint32_t i = 0; i < g.nctx; i++) ctx_ms[i] = g.w_ctx_n[i] ? (double)g.w_ctx_ticks[i] * g.period_ns / 1e6 / (double)g.w_ctx_n[i] : -1.0;
    char cls_line[1400]; cls_line[0] = 0;   // [3.5 26.11] the window by class
    if (g.level >= 1) {
        int o = 0, any = 0;
        for (int k = 1; k < VKN_MP_TAGS; k++) {
            uint64_t n = 0; for (uint32_t i = 0; i < g.nctx; i++) n += g.w_tag_n[k][i];
            if (!n) continue;
            any = 1;
            const double fms = g.w_tag_fr[k] ? (double)g.w_tag_busy[k] * g.period_ns / 1e6 / (double)g.w_tag_fr[k] : -1.0;
            o += snprintf(cls_line + o, sizeof cls_line - (size_t)o, "%s%u \"%s\": frames %llu, frame gpu %.2f ms;", o ? " | " : "", k, g.tag_names[k][0] ? g.tag_names[k] : "?",
                          (unsigned long long)g.w_tag_fr[k], fms);
            for (uint32_t i = 0; i < g.nctx && o < (int)sizeof cls_line - 48; i++) {
                if (!g.w_tag_n[k][i]) continue;
                const double ms = (double)g.w_tag_ticks[k][i] * g.period_ns / 1e6 / (double)g.w_tag_n[k][i];
                if (ms >= 0.2) o += snprintf(cls_line + o, sizeof cls_line - (size_t)o, " %s %.2f", g.names[i], ms);
            }
        }
        if (any) snprintf(cls_line + o, sizeof cls_line - (size_t)o, " | mixed frames %llu", (unsigned long long)g.w_tag_mixed);
        else cls_line[0] = 0;
    }
    memset(g.w_tag_ticks, 0, sizeof g.w_tag_ticks); memset(g.w_tag_n, 0, sizeof g.w_tag_n); memset(g.w_tag_fr, 0, sizeof g.w_tag_fr); memset(g.w_tag_busy, 0, sizeof g.w_tag_busy); g.w_tag_mixed = 0;
    g.w_frames = g.w_span = g.w_busy = g.w_uni = 0; memset(g.w_ctx_ticks, 0, sizeof g.w_ctx_ticks); memset(g.w_ctx_n, 0, sizeof g.w_ctx_n); g.w_canary_us = 0; g.w_canary_n = 0;
    // a detailed frame that completed (every context that recorded in this window reported, or half a second passed)
    if (g.ep && g.ep->id && g.ep->nrep && !g.ep->printed && (g.ep->nrep >= active || t - g.ep->start_ns > 500000000ull)) ep_print_locked(g.ep, "window");
    if (g.level >= 3) cum_print_locked();
    pthread_mutex_unlock(&g.mu);
    const uint64_t unready = atomic_load(&c_unready);
    // the line comparable with the old path's "NVN PERF v=1" (fps=, gpu_ms= = the GPU busy time of the frame's buffers, passes= draws= dispatches=)
    vkn_logf("PERF v=1 path=native level=%d frames=%llu wall_ms=%.1f fps=%.2f gpu_ms=%.2f gpu_span_ms=%.2f gpu_samples=%llu canary_us=%.2f rel=%.2f gpu_ms_norm=%.2f "
             "passes=%.1f draws=%.1f dispatches=%.1f recs=%.1f rec_cpu_ms=%.2f rec_cpu_max=%s:%.2f unready=%llu gpu_union_ms=%.2f",
             g.level, (unsigned long long)df, secs * 1000.0, secs > 0 ? (double)df / secs : 0.0, gpu_ms, span_ms, (unsigned long long)wf, can > 0 ? can : -1.0, rel, norm,
             passes, draws, disp, (double)recs / fr, (double)rec_ns / fr / 1e6, g.names[mxc], cpu_ms[mxc], (unsigned long long)(unready - p_unready), uni_ms);
    if (g.level >= 1) {
        char b[1000]; int o = 0; b[0] = 0;
        for (uint32_t i = 0; i < g.nctx && o < (int)sizeof b - 56; i++) if (g.parent[i] == i) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s gpu %.2f cpu %.2f", i ? ", " : "", g.names[i], ctx_ms[i], cpu_ms[i]);   // [fps 29.11] (chunks inside their parents)
        vkn_logf("by context/10s (ms a frame; gpu = top .. bottom of its buffer, cpu = its recording on the engine thread): %s", b);
        if (cls_line[0]) vkn_logf("gpu by class/10s (frames alternated by the port, vkn_mprof_rec_tag; frame gpu = busy of frames all of one class, then ms a recording of each context >= 0.2): %s", cls_line);
    }
    if (g.level >= 3) {   // draw parts
        uint64_t samp = 0; double part[VKN_MP_DPARTS] = {0};
        for (uint32_t i = 0; i < g.nctx; i++) {
            ctxst *c = &g_c[i]; const uint64_t s = atomic_load(&c->dsamples); samp += s - p_dsamp[i];
            for (int k = 0; k < VKN_MP_DPARTS; k++) {
                const uint64_t a = atomic_load(&c->dacc[k]), n = atomic_load(&c->dcnt[k]);
                part[k] += (double)(a - p_dacc[i][k]) - (double)(n - p_dcnt[i][k]) * g.timer_ns; p_dacc[i][k] = a; p_dcnt[i][k] = n;
            }
            p_dsamp[i] = s;
        }
        if (!samp) vkn_logf("draw by part: no sampled draws (the draw path of package 2.3 calls vkn_mprof_draw_begin / _mark / _end)");
        else {
            char pl[400]; int o = 0; double per = 0; pl[0] = 0;
            for (int k = 0; k < VKN_MP_DPARTS; k++) { const double us = part[k] > 0 ? part[k] / (double)samp / 1000.0 : 0; per += us; o += snprintf(pl + o, sizeof pl - (size_t)o, "%s%s %.2f", k ? ", " : "", k_dpart[k], us); }
            char tl[400]; int to = 0; tl[0] = 0;
            const uint32_t nt = atomic_load(&t_n) < THR ? atomic_load(&t_n) : THR;
            for (uint32_t i = 0; i < nt && to < (int)sizeof tl - 40; i++) {
                double a = 0; for (int k = 0; k < VKN_MP_DPARTS; k++) { const uint64_t v = atomic_load(&t_acc[i][k]); a += (double)(v - p_tacc[i][k]); p_tacc[i][k] = v; }
                const uint64_t s = atomic_load(&t_samples[i]); const uint64_t ds = s - p_tsamp[i]; p_tsamp[i] = s;
                if (ds) to += snprintf(tl + to, sizeof tl - (size_t)to, "%stid %d %.2f ms", to ? ", " : "", atomic_load(&t_tid[i]), a * DPERIOD / fr / 1e6);
            }
            vkn_logf("draw by part (1 of %d draws, %llu sampled): per draw %.2f us = %s us; per frame %.2f ms (%.0f draws); by thread (extrapolated ms a frame): %s",
                     DPERIOD, (unsigned long long)samp, per, pl, per * draws / 1000.0, draws, to ? tl : "-");
        }
    }
    p_frames = frames; p_t = t; p_passes = atomic_load(&c_passes); p_draws = atomic_load(&c_draws); p_disp = atomic_load(&c_disp); p_unready = unready;
    for (uint32_t i = 0; i < g.nctx; i++) { p_recs[i] = atomic_load(&c_recs[i]); p_rec_ns[i] = atomic_load(&c_rec_ns[i]); }
    if (g.level >= 1) atomic_store_explicit(&g.canary_want, 1, RLX);   // one canary a window
}
uint64_t vkn_mprof_gpu_last(double *ms) {   // [pace 26.11]
    const uint64_t n = atomic_load(&c_frames_gpu); *ms = -1.0;
    if (!vkn_mprof_on || !n) return 0;
    pthread_mutex_lock(&g.mu); *ms = g.last_gpu_ms; pthread_mutex_unlock(&g.mu);
    return n;
}
void vkn_mprof_stats_get(vkn_mprof_stats *s) {
    memset(s, 0, sizeof *s);
    for (uint32_t i = 0; i < VKN_MP_CTX; i++) s->recs += atomic_load(&c_recs[i]);
    s->passes = atomic_load(&c_passes); s->draws = atomic_load(&c_draws); s->dispatches = atomic_load(&c_disp); s->ts_recs = atomic_load(&c_ts_recs);
    s->ts_unready = atomic_load(&c_unready); s->ts_bad = atomic_load(&c_bad); s->ts_lost = atomic_load(&c_lost); s->detail_frames = atomic_load(&c_detail);
    s->detail_segs = atomic_load(&c_segs); s->detail_over = atomic_load(&c_over); s->canaries = atomic_load(&c_canary); s->canary_fail = atomic_load(&c_canary_fail);
    s->frames_gpu = atomic_load(&c_frames_gpu); s->switches = atomic_load(&c_switches);
    for (uint32_t i = 0; g_c && i < VKN_MP_CTX; i++) { s->dsamples += atomic_load(&g_c[i].dsamples); for (int k = 0; k < VKN_MP_DPARTS; k++) s->dpart_n[k] += atomic_load(&g_c[i].dcnt[k]); }   // [хвосты 26.11]
    pthread_mutex_lock(&g.mu); s->last_canary_us = g.canary_last_us; s->best_canary_us = g.canary_best_us; s->last_gpu_ms = g.last_gpu_ms; pthread_mutex_unlock(&g.mu);
}
#endif
