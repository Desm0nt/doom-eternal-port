// [ETERNAL route B] vkn_rpass (vkn_rpass.h): render passes, clears, resting layouts of the multi-context recording (package 2.4).
// No game addresses, no NVN. The rule is in the header. DOS2's vkn_pass.c (one recording thread, one layout truth per texture, its
// vkn_tex / vkn_state / vkn_fx / shader-library pieces) does not fit 13 contexts recorded at once and is not lifted; kept from it: the
// lazy begin, the clear folding and the "remembered clear runs as an image clear when no pass takes it" rule.
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_rpass.h"
#include "vkn.h"
#include "vkn_mtf.h"
#include "vkn_mt.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_CLEAR_REBIND after vkCmdClearAttachments (route B: hle_etr_vkn_drv.c; weak)
#include "vkn_mprof.h"   // [2.8] pass timestamps / MB / draws of the profiler
#include <pthread.h>
#include <sched.h>   // [2.12] sched_yield
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX __ATOMIC_RELAXED
enum { NA = VKN_RP_COLORS + 1, DI = VKN_RP_COLORS, RP_MAX = 512, LOG_MAX = 256 };

static vkn_rp_stats g_st;
#define ST(f, v) __atomic_add_fetch(&g_st.f, (v), RLX)
static void (*g_ev_hook)(const vkn_rp_ev *e);   // [ghost 27.11] vkn_rp_set_ev_hook (below)
static int g_plan;   // [4.2 27.11] DM_VK_NATIVE_PLAN as the game side set it (vkn_rp_plan_set); 0 = package 2.4
void vkn_rp_plan_set(int mode) { g_plan = mode < 0 || mode > VKN_RP_PLAN_VERIFY ? VKN_RP_PLAN_OFF : mode; }
int vkn_rp_plan(void) { return g_plan; }
// [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores (vkn_rpass.h): the mode as the game side set it, whether the device takes STORE_OP_NONE
static int g_ws, g_ws_have;
void vkn_rp_wstore_set(int mode, int have_none) { g_ws = mode < 0 || mode > VKN_RP_WS_COUNT ? VKN_RP_WS_OFF : mode; g_ws_have = have_none != 0; }
int vkn_rp_wstore(void) { return g_ws; }
int vkn_rp_wstore_acts(void) { return g_ws == VKN_RP_WS_ON && g_ws_have; }
enum { WS_DS = 1u << 8 };   // the write / NONE masks: bit i colour slot i, bit 8 depth / stencil (both aspects: a packed format stores them together)
static int g_sarea; static uint64_t g_sarea_min = 1ull << 20;   // [4.1 29.11] DM_VK_NATIVE_SHADOWAREA as the game side set it; 0 = 4.2 as it was
void vkn_rp_shadowarea_set(int mode, uint64_t min_texels) { g_sarea = mode < 0 || mode > VKN_RP_SA_VERIFY ? VKN_RP_SA_OFF : mode; if (min_texels) g_sarea_min = min_texels; }
int vkn_rp_shadowarea(void) { return g_sarea; }
static pthread_mutex_t g_sa_mu = PTHREAD_MUTEX_INITIALIZER; static char g_sa_last[640]; static int g_sa_last_n;   // [4.1] the last atlas instance (text)
const char *const vkn_rp_why_name[VKN_RP_WHY_N] = {"set change", "end of recording", "barrier", "dispatch", "copy / fill", "query / condition",
                                                   "wait", "other outside call", "area grow", "clear-only", "store rule"};

// ---- formats, layouts ----
VkImageAspectFlags vkn_rp_aspects(VkFormat f) {
    const int z = vkn_fmt_is_depth(f);
    return !z ? VK_IMAGE_ASPECT_COLOR_BIT : z == 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : z == 2 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
}
static _Atomic int g_depth_general = -1;
void vkn_rp_depth_general_set(int on) { atomic_store_explicit(&g_depth_general, on ? 1 : 0, memory_order_release); }
int vkn_rp_depth_general(void) {
    int v = atomic_load_explicit(&g_depth_general, memory_order_relaxed);   // (vkn_rp_rest: every sampled binding)
    if (v < 0) {
        const char *e = getenv("DM_VK_NATIVE_DEPTH_GENERAL");
        v = e && *e ? atoi(e) != 0 : 1;
        atomic_store_explicit(&g_depth_general, v, memory_order_release);
    }
    return v;
}
VkImageLayout vkn_rp_rest(const vkn_img *im) {
    if (!im) return VK_IMAGE_LAYOUT_UNDEFINED;
    const VkImageUsageFlags u = im->d.usage;
    if (u & VK_IMAGE_USAGE_STORAGE_BIT) return VK_IMAGE_LAYOUT_GENERAL;
    if (vkn_rp_depth_general() && (vkn_fmt_is_depth(im->d.format) || (u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) return VK_IMAGE_LAYOUT_GENERAL;
    if (u & VK_IMAGE_USAGE_SAMPLED_BIT) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;   // the heap's descriptors say this (vkn_heap_put_view)
    if (u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    return VK_IMAGE_LAYOUT_GENERAL;
}
static void barrier_x(VkCommandBuffer cb, VkImage img, VkImageAspectFlags a, uint32_t lv, uint32_t ly, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
                    VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                    .subresourceRange = {a, 0, lv, 0, ly}};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}
#define barrier(cb, im, a, f, t, sa, da, ss, ds) barrier_x(cb, (im)->img, a, (im)->d.levels, (im)->d.layers, f, t, sa, da, ss, ds)
enum { ANY_READ = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
       ANY_WRITE = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };

// ---- images entering their resting layout (the prologue) ----
typedef struct { vkn_img *im; VkImageLayout rest; int zero; } init_arg;
static void init_rec(VkCommandBuffer cb, void *p) {
    const init_arg *a = p; vkn_img *im = a->im;
    const VkImageAspectFlags as = vkn_rp_aspects(im->d.format);
    if (a->zero) {
        barrier(cb, im, as, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkImageSubresourceRange r = {as, 0, im->d.levels, 0, im->d.layers};
        if (as & VK_IMAGE_ASPECT_COLOR_BIT) { const VkClearColorValue z = {{0, 0, 0, 0}}; vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &r); }
        else { const VkClearDepthStencilValue z = {0, 0}; vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &r); }
        barrier(cb, im, as, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, a->rest, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    } else barrier(cb, im, as, VK_IMAGE_LAYOUT_UNDEFINED, a->rest, 0, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
}
int vkn_rp_use(vkn_img *im) {
    if (!im || !im->bound) { ST(no_memory, 1); return -1; }
    if (__atomic_load_n(&im->rp_state, __ATOMIC_ACQUIRE) == 2) return 0;
    uint32_t z = 0;
    if (!__atomic_compare_exchange_n(&im->rp_state, &z, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        // [2.12 26.11] another thread is putting it into the prologue: wait until its init IS recorded (state 2), else what this caller
        // records next (a texture fill's rest -> TRANSFER_DST, on a loader thread, vs a draw's first use on a render thread) could land in the
        // prologue BEFORE the UNDEFINED -> rest init, which may then discard it. The window is one prologue record (microseconds).
        for (int i = 0; i < 100000 && __atomic_load_n(&im->rp_state, __ATOMIC_ACQUIRE) == 1; i++) sched_yield();
        return __atomic_load_n(&im->rp_state, __ATOMIC_ACQUIRE) == 2 ? 0 : -1;
    }
    const VkImageUsageFlags u = im->d.usage;
    init_arg a = {im, vkn_rp_rest(im), (u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && (u & VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
                                       !vkn_fmt_is_compressed(im->d.format)};
    // [3.1 29.11] an image in shared memory (vkn_heap.h vkn_grp): the zero fill only while its bytes are fresh - once another image over them
    // is in use, they hold that image's writes (as a texture over another's storage on the Switch); the first use then only enters the layout
    if (a.zero && im->grp && vkn_img_grp_inited_other(im)) a.zero = 0;
    if (vkn_mtf_prologue(init_rec, &a)) { __atomic_store_n(&im->rp_state, 0, __ATOMIC_RELEASE); ST(no_memory, 1); return -1; }
    __atomic_store_n(&im->rp_state, 2, __ATOMIC_RELEASE);   // [2.12] recorded
    ST(inits, 1); if (a.zero) ST(zero_fills, 1);
    return 0;
}

// ---- render passes (cached for good) ----
typedef struct { uint8_t ncolor, has_depth, samples, sload, dgen; uint8_t load[NA]; uint32_t fmt[NA], rest[NA]; uint16_t snone, pad_; } rp_key;   // [5.3а] snone: STORE_OP_NONE (bit j)
static struct { rp_key k; VkRenderPass rp; } g_rp[RP_MAX];
static uint32_t g_nrp; static pthread_mutex_t g_rp_mu = PTHREAD_MUTEX_INITIALIZER;
static VkRenderPass rp_get(const rp_key *k) {
    pthread_mutex_lock(&g_rp_mu);
    for (uint32_t i = 0; i < g_nrp; i++) if (!memcmp(&g_rp[i].k, k, sizeof *k)) { const VkRenderPass r = g_rp[i].rp; pthread_mutex_unlock(&g_rp_mu); return r; }
    const vkn_dev *d = vkn_device();
    VkRenderPass rp = VK_NULL_HANDLE;
    if (d && g_nrp < RP_MAX) {
        VkAttachmentDescription att[NA]; VkAttachmentReference cref[VKN_RP_COLORS], dref; uint32_t na = 0;
        memset(att, 0, sizeof att);
        for (uint32_t i = 0; i < k->ncolor; i++) {
            if (!k->fmt[i]) { cref[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED}; continue; }
            att[na] = (VkAttachmentDescription){0, (VkFormat)k->fmt[i], (VkSampleCountFlagBits)k->samples, k->load[i] ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                                k->snone >> i & 1 ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                                (VkImageLayout)k->rest[i], (VkImageLayout)k->rest[i]};   // [5.3а] NONE: nothing of the pass writes it
            cref[i] = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        const int dgen = k->has_depth && k->dgen;
        if (k->has_depth) {
            const int st = vkn_fmt_is_depth((VkFormat)k->fmt[DI]) & 2;
            const VkImageLayout dlay = dgen ? VK_IMAGE_LAYOUT_GENERAL : (VkImageLayout)k->rest[DI];
            const VkAttachmentStoreOp dso = k->snone >> DI & 1 ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;   // [5.3а]
            att[na] = (VkAttachmentDescription){0, (VkFormat)k->fmt[DI], (VkSampleCountFlagBits)k->samples, k->load[DI] ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                                dso, st ? (k->sload ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD) : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                                st ? dso : VK_ATTACHMENT_STORE_OP_DONT_CARE, dlay, dlay};
            dref = (VkAttachmentReference){na++, dgen ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        }
        const VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = k->ncolor, .pColorAttachments = k->ncolor ? cref : NULL,
                                         .pDepthStencilAttachment = k->has_depth ? &dref : NULL};
        enum { ATT_ST = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
               ATT_W = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               ATT_RW = ATT_W | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT };
        const VkPipelineStageFlags d0_dst_st = ATT_ST | (dgen ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0);
        const VkAccessFlags d0_dst_ac = ATT_RW | (dgen ? VK_ACCESS_SHADER_READ_BIT : 0);
        const VkSubpassDependency dep[2] = {
            // before: earlier writes of the attachments (passes, clears, copies, shaders) and earlier reads of them (sampling, copies)
            {VK_SUBPASS_EXTERNAL, 0, ATT_ST | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
             d0_dst_st, ATT_W | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, d0_dst_ac, 0},
            // after: the attachment writes visible to every later use (sampling, copies, the next pass, the present)
            {0, VK_SUBPASS_EXTERNAL, ATT_ST, ATT_ST | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
             ATT_W, ATT_RW | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, 0}};
        const VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = att, .subpassCount = 1, .pSubpasses = &sp,
                                           .dependencyCount = 2, .pDependencies = dep};
        if (vkCreateRenderPass(d->dev, &ci, NULL, &rp) == VK_SUCCESS) { g_rp[g_nrp].k = *k; g_rp[g_nrp].rp = rp; g_nrp++; ST(rp_made, 1); }
        else { rp = VK_NULL_HANDLE; ST(rp_fail, 1); }
    } else ST(rp_fail, 1);
    pthread_mutex_unlock(&g_rp_mu);
    return rp;
}

// ---- the pass log ----
static vkn_rp_log g_log[LOG_MAX]; static _Atomic uint32_t g_log_n, g_log_arm;
void vkn_rp_log_arm(uint32_t n) { atomic_store(&g_log_n, 0); atomic_store(&g_log_arm, n > LOG_MAX ? LOG_MAX : n); }
uint32_t vkn_rp_log_take(vkn_rp_log *out, uint32_t cap) {
    atomic_store(&g_log_arm, 0);
    uint32_t n = atomic_load(&g_log_n); if (n > LOG_MAX) n = LOG_MAX;
    if (out) memcpy(out, g_log, sizeof *out * (n < cap ? n : cap));
    return n;
}

// ---- the recorder ----
struct vkn_rp_rec {
    uint32_t ctx, slot; VkCommandBuffer cb;
    uint32_t n; vkn_rp_att c[VKN_RP_COLORS], d; int has_d; uint64_t set;       // the current set
    uint8_t pw_col, pw_dep;   // [ghost2 27.11] the open pass instance wrote its colour targets / its depth-stencil (draws, clears, CLEAR load ops)
    uint8_t pdr, fbd_rd;      // [ghost5 28.11] the open pass instance holds a draw that is not a reader of its depth; the coming draw reads it (vkn_rp_feedback)
    uint8_t fb_end, last_fb;  // [5.3в 30.11] the feedback read ending the pass now / the last pass (vkn_rp_last_end)
    uint8_t ds_next, pdu, rdip;   // [5.17 30.11] what the coming draw said (0 nothing, 1 writes neither depth nor stencil, 2 writes); the open pass
                                  // instance holds a non-reader that did not say; it holds a draw that sampled its depth in place (vkn_rp_draw_ds)
    // [5.8 2.12] DM_VK_NATIVE_FXPASS: the aspects (bit 0 depth, bit 1 stencil) the open pass instance wrote; sampled in place in the open
    // subpass; the coming draw samples (vkn_rp_feedback_asp); the coming draw writes (vkn_rp_draw_dsa; 3 = said "writes" without the aspects);
    // the category of the last end by a read / a writer (VKN_RP_FX_* + 1, 0 = another end)
    uint8_t pw_z, pw_s, rd_asp, fbd_asp, ds_wb, last_fx;
    // [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores: written in this pass instance (all its pieces), begun NONE in the open piece, forced STORE for the
    // rest of the instance (written after a NONE begin), what the coming draw writes (q_wmask: the begin it opens), the colour mask it said
    // (cw_said), =2: the open piece's NONE prediction not applied; the instance split by the rule (the back-off's history)
    uint32_t wmask, wnone, wforce, q_wmask, cw_next, wpred; uint8_t cw_said, wsplit_inst;
    uint8_t pend[NA], pend_s; VkClearValue pv[NA]; uint32_t pstencil; VkRect2D prect[NA], psrect; uint8_t pfull[NA], psfull;   // remembered clears
    int has_sc; int32_t sc[4];
    int open; vkn_rp_info info; uint64_t open_set, closed_set; VkRect2D area; int32_t log_i;
    // [5.5f.9 2.12] FBCACHE=0 (and a cache that cannot grow): the framebuffers of a slot's recording, destroyed at its next begin (grows);
    // FBCACHE=1: the context's cache (vkn_rpass.h), the recordings begun (its clock)
    VkFramebuffer *fb[VKN_MT_RING]; uint32_t nfb[VKN_MT_RING], capfb[VKN_MT_RING];
    struct fbent *fc; uint32_t nfc, capfc, fclock;
    uint64_t first_set, last_set;
    // [4.2 27.11] the plan: the history of every pass of this context (one writer: the context's thread), the open pass's entry, what
    // its draws / clears touched, the narrowed area (or, =2, the predicted one), why the last pass ended
    struct plan_ent { uint64_t key; uint32_t used; uint16_t nh, hi, backoff, grew; uint32_t grow_bits; VkRect2D h[4];
                      uint32_t wm[4], wmiss_bits; uint16_t wback, wpad; } pe[64];   // [5.3а] what each of the last 4 instances wrote; store-rule splits; back-off
    int32_t pe_i; uint32_t clock; VkRect2D drawn; int drawn_any, narrowed, would_ok, clear_only; VkRect2D would; uint32_t last_why;
    struct { uint64_t set; uint32_t n; } ord[64]; uint32_t nord;
    const VkRect2D *q_rect;   // the first draw's rectangle while vkn_rp_inside_rect begins the pass
    uint64_t would_bytes;     // =2: the model bytes the predicted area would have saved (taken back at a would-grow)
    void (*hold_fn)(VkCommandBuffer, void *); void *hold_u;   // [4.4 29.11] a dependency held until the pass ends (vkn_rp_hold)
    uint64_t work; uint32_t pdraws;                            // [4.4] vkn_rp_work, vkn_rp_pass_draws
    // [4.1 29.11] the atlas pass instance (SHADOWAREA >= 1): on, its splits, the hint, bytes a texel of its set (LOAD + STORE, x samples),
    // the other rule run alongside (=1: 4.2's area and whether it went whole; =2: this rule's current piece), what 4.2's begin predicted;
    // the sample for the census (areas of its begins, rectangles of its draws)
    int sa_on, hint_on, alt_whole; uint32_t splits; VkRect2D hint, alt, a42; uint64_t bpx;
    uint32_t nsa, nsd; VkRect2D sa_a[6], sa_d[12];
};
// [5.5f.9 2.12] the framebuffer cache (vkn_rpass.h)
typedef struct fbent { VkFramebuffer fb; VkRenderPass rp; uint64_t key; uint32_t w, h, na, inflight, last; VkImageView v[NA]; uint64_t uid[NA]; } fbent;
static int g_fbc = 1;
void vkn_rp_fbcache_set(int on) { __atomic_store_n(&g_fbc, on ? 1 : 0, RLX); }
int vkn_rp_fbcache(void) { return __atomic_load_n(&g_fbc, RLX); }
static void fb_destroy(const vkn_dev *d, VkFramebuffer fb) {
    if (!d || !fb) return;
    const uint64_t t0 = vkn_now_ns(); vkDestroyFramebuffer(d->dev, fb, NULL); ST(fb_ns, vkn_now_ns() - t0); __atomic_sub_fetch(&g_st.fb_live, 1, RLX);
}
static int fb_slot_push(vkn_rp_rec *r, uint32_t sl, VkFramebuffer fb) {   // 0 = kept for the slot's next begin
    if (r->nfb[sl] == r->capfb[sl]) {
        const uint32_t c = r->capfb[sl] ? r->capfb[sl] * 2 : 64; VkFramebuffer *n = realloc(r->fb[sl], sizeof *n * c);
        if (!n) return -1;
        r->fb[sl] = n; r->capfb[sl] = c;
    }
    r->fb[sl][r->nfb[sl]++] = fb; return 0;
}
// the framebuffer of (rp, views, size) for this begin; VK_NULL_HANDLE = refused (counted)
static VkFramebuffer fb_get(vkn_rp_rec *r, uint32_t sl, VkRenderPass rp, const VkImageView *views, const uint64_t *uids, uint32_t na, uint32_t w, uint32_t h) {
    const vkn_dev *d = vkn_device();
    const int fc = vkn_rp_fbcache();
    uint64_t key = 0;
    if (fc) {
        key = 0xcbf29ce484222325ull ^ (uint64_t)(uintptr_t)rp; key *= 0x100000001b3ull;
        key ^= (uint64_t)w << 32 | h; key *= 0x100000001b3ull; key ^= na; key *= 0x100000001b3ull;
        for (uint32_t i = 0; i < na; i++) { key ^= (uint64_t)(uintptr_t)views[i]; key *= 0x100000001b3ull; key ^= uids[i]; key *= 0x100000001b3ull; }
        for (uint32_t i = 0; i < r->nfc; i++) {
            fbent *e = &r->fc[i];
            if (e->key != key || e->rp != rp || e->w != w || e->h != h || e->na != na) continue;
            int same = 1; for (uint32_t j = 0; j < na && same; j++) same = e->v[j] == views[j] && e->uid[j] == uids[j];
            if (!same) continue;
            e->inflight |= 1u << sl; e->last = r->fclock; ST(fb_hits, 1);
            return e->fb;
        }
    }
    const VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = na, .pAttachments = views, .width = w, .height = h, .layers = 1};
    VkFramebuffer fb = VK_NULL_HANDLE;
    const uint64_t t0 = vkn_now_ns();
    if (!d || vkCreateFramebuffer(d->dev, &fi, NULL, &fb) != VK_SUCCESS) { ST(fb_fail, 1); return VK_NULL_HANDLE; }
    ST(fb_ns, vkn_now_ns() - t0); ST(fb_made, 1); ST(fb_live, 1);
    if (fc) {
        if (r->nfc == r->capfc) { const uint32_t c = r->capfc ? r->capfc * 2 : 16; fbent *n = realloc(r->fc, sizeof *n * c); if (n) { r->fc = n; r->capfc = c; } }
        if (r->nfc < r->capfc) {
            fbent *e = &r->fc[r->nfc++]; memset(e, 0, sizeof *e);
            e->fb = fb; e->rp = rp; e->key = key; e->w = w; e->h = h; e->na = na; e->inflight = 1u << sl; e->last = r->fclock;
            memcpy(e->v, views, sizeof *views * na); memcpy(e->uid, uids, sizeof *uids * na);
            return fb;
        }
    }
    if (fb_slot_push(r, sl, fb)) { fb_destroy(d, fb); ST(fb_fail, 1); return VK_NULL_HANDLE; }   // (no memory for either list)
    return fb;
}
// the slot's previous recording is finished on the GPU: its own framebuffers go, the cache's entries let go of the slot; idle old ones go
static void fb_slot_done(vkn_rp_rec *r, uint32_t sl) {
    const vkn_dev *d = vkn_device();
    for (uint32_t i = 0; i < r->nfb[sl]; i++) fb_destroy(d, r->fb[sl][i]);
    r->nfb[sl] = 0;
    r->fclock++;
    uint32_t k = 0, idle = 0;
    for (uint32_t i = 0; i < r->nfc; i++) {
        fbent *e = &r->fc[i];
        e->inflight &= ~(1u << sl);
        if (!e->inflight && r->fclock - e->last > VKN_RP_FB_AGE) { fb_destroy(d, e->fb); ST(fb_evicted, 1); continue; }
        idle += !e->inflight;
        if (k != i) r->fc[k] = *e;
        k++;
    }
    r->nfc = k;
    while (r->nfc > VKN_RP_FB_SOFT && idle) {   // the oldest idle one
        uint32_t o = UINT32_MAX;
        for (uint32_t i = 0; i < r->nfc; i++) if (!r->fc[i].inflight && (o == UINT32_MAX || r->fclock - r->fc[i].last > r->fclock - r->fc[o].last)) o = i;
        if (o == UINT32_MAX) break;
        fb_destroy(d, r->fc[o].fb); ST(fb_evicted, 1); r->fc[o] = r->fc[--r->nfc]; idle--;
    }
}
static void ev_att(vkn_rp_ev *e, const vkn_rp_rec *r) {   // [ghost 27.11] the set: colours, then the depth
    e->ctx = r->ctx; e->natt = 0;
    for (uint32_t i = 0; i < r->n && i < VKN_RP_COLORS; i++) e->img[e->natt++] = r->c[i].img;
    e->img[VKN_RP_COLORS] = r->has_d ? r->d.img : NULL;
}
static void ev_clear(const vkn_rp_rec *r, int kind, uint32_t att, const VkRect2D *rect, const VkClearValue *v, const VkRect2D *old, int fixed) {
    if (!g_ev_hook) return;
    vkn_rp_ev e; memset(&e, 0, sizeof e); ev_att(&e, r);
    e.kind = kind; e.att = att; if (rect) e.rect = *rect; if (v) e.v = *v; if (old) e.rect_old = *old; e.fixed = fixed; e.sc_on = r->has_sc;
    g_ev_hook(&e);
}
vkn_rp_rec *vkn_rp_rec_new(uint32_t ctx) { vkn_rp_rec *r = calloc(1, sizeof *r); if (r) { r->ctx = ctx; r->log_i = -1; r->pe_i = -1; } return r; }
uint64_t vkn_rp_first_set(const vkn_rp_rec *r) { return r ? r->first_set : 0; }
uint64_t vkn_rp_last_set(const vkn_rp_rec *r) { return r ? r->last_set : 0; }
vkn_img *vkn_rp_target0(const vkn_rp_rec *r) {   // [fast31]
    if (!r) return NULL;
    for (uint32_t i = 0; i < r->n; i++) if (r->c[i].img) return r->c[i].img;
    return r->has_d ? r->d.img : NULL;
}
int vkn_rp_is_target(const vkn_rp_rec *r, const vkn_img *im) {   // [3.14]
    if (!r || !im) return 0;
    for (uint32_t i = 0; i < r->n; i++) if (r->c[i].img == im) return 1;
    return r->has_d && r->d.img == im ? 2 : 0;
}
int vkn_rp_is_open(const vkn_rp_rec *r) { return r && r->open; }
uint32_t vkn_rp_set_imgs(const vkn_rp_rec *r, vkn_img **out, uint32_t cap) {   // [ghost 27.11] the current set's images (colours, then depth)
    uint32_t n = 0; if (!r) return 0;
    for (uint32_t i = 0; i < r->n && n < cap; i++) if (r->c[i].img) out[n++] = r->c[i].img;
    if (r->has_d && r->d.img && n < cap) out[n++] = r->d.img;
    return n;
}
const vkn_rp_info *vkn_rp_open_info(const vkn_rp_rec *r) { return r && r->open ? &r->info : NULL; }

static uint32_t mipd(uint32_t s, uint32_t l) { s >>= l; return s ? s : 1; }
static int att_dims(const vkn_rp_att *a, uint32_t *w, uint32_t *h) { if (!a->img) return 0; *w = mipd(a->img->d.w, a->level); *h = mipd(a->img->d.h, a->level); return 1; }
// the target size (min over the attachments)
static int set_dims(const vkn_rp_rec *r, uint32_t *w, uint32_t *h) {
    uint32_t W = UINT32_MAX, H = UINT32_MAX, x, y; int any = 0;
    for (uint32_t i = 0; i < r->n; i++) if (att_dims(&r->c[i], &x, &y)) { if (x < W) W = x; if (y < H) H = y; any = 1; }
    if (r->has_d && att_dims(&r->d, &x, &y)) { if (x < W) W = x; if (y < H) H = y; any = 1; }
    if (!any) return 0;
    *w = W; *h = H; return 1;
}
static VkRect2D clear_rect(const vkn_rp_rec *r, int *full) {
    uint32_t w = 0, h = 0; set_dims(r, &w, &h);
    VkRect2D a = {{0, 0}, {w, h}};
    if (r->has_sc) {
        int32_t x0 = r->sc[0] < 0 ? 0 : r->sc[0], y0 = r->sc[1] < 0 ? 0 : r->sc[1];
        int64_t x1 = (int64_t)r->sc[0] + r->sc[2], y1 = (int64_t)r->sc[1] + r->sc[3];
        if (x1 > (int64_t)w) { x1 = w; }
        if (y1 > (int64_t)h) { y1 = h; }
        if (x1 < x0) { x1 = x0; }
        if (y1 < y0) { y1 = y0; }
        a.offset.x = x0; a.offset.y = y0; a.extent.width = (uint32_t)(x1 - x0); a.extent.height = (uint32_t)(y1 - y0);
    }
    *full = a.offset.x == 0 && a.offset.y == 0 && a.extent.width == w && a.extent.height == h;
    return a;
}
static void (*g_end_hook)(uint32_t ctx);   // [2.6] vkn_rp_set_end_hook
void vkn_rp_set_end_hook(void (*fn)(uint32_t ctx)) { g_end_hook = fn; }
static void (*g_flush_hook)(uint32_t ctx);   // [3.8 26.11] vkn_rp_set_flush_hook
void vkn_rp_set_flush_hook(void (*fn)(uint32_t ctx)) { g_flush_hook = fn; }
static void (*g_written_hook)(VkCommandBuffer, uint32_t, vkn_img *const *, uint32_t);   // [С4/1 fast30] vkn_rp_set_written_hook
void vkn_rp_set_written_hook(void (*fn)(VkCommandBuffer cb, uint32_t ctx, vkn_img *const *imgs, uint32_t n)) { g_written_hook = fn; }
// [ghost 27.11] DM_VK_NATIVE_GHOST (vkn_rp_ghost_set; 1 default): a clear remembered for a target whose pass has not begun is no longer
// REPLACED by a later clear of the same target that does not cover it (the first one's texels stayed as they were: the ghost); the
// remembered clears run first (an image clear / a clear-only pass), as the old path runs every clear at once. 0 = replaced (as fast35).
static int g_ghost = 1;
void vkn_rp_ghost_set(int on) { g_ghost = on ? 1 : 0; }
int vkn_rp_ghost(void) { return g_ghost; }
// (g_ev_hook: declared at the top)
void vkn_rp_set_ev_hook(void (*fn)(const vkn_rp_ev *e)) { g_ev_hook = fn; }
// ---- [4.2 27.11] rectangles and the plan's history ----
static int rc_empty(const VkRect2D *a) { return !a->extent.width || !a->extent.height; }
static int rc_inside(const VkRect2D *in, const VkRect2D *out) {   // in lies inside out (an empty in: anywhere)
    return rc_empty(in) || (in->offset.x >= out->offset.x && in->offset.y >= out->offset.y &&
                            (int64_t)in->offset.x + in->extent.width <= (int64_t)out->offset.x + out->extent.width &&
                            (int64_t)in->offset.y + in->extent.height <= (int64_t)out->offset.y + out->extent.height);
}
static void rc_union(VkRect2D *acc, int *any, const VkRect2D *a) {
    if (rc_empty(a)) return;
    if (!*any) { *acc = *a; *any = 1; return; }
    const int64_t x0 = acc->offset.x < a->offset.x ? acc->offset.x : a->offset.x, y0 = acc->offset.y < a->offset.y ? acc->offset.y : a->offset.y;
    const int64_t ax1 = (int64_t)acc->offset.x + acc->extent.width, bx1 = (int64_t)a->offset.x + a->extent.width;
    const int64_t ay1 = (int64_t)acc->offset.y + acc->extent.height, by1 = (int64_t)a->offset.y + a->extent.height;
    acc->offset.x = (int32_t)x0; acc->offset.y = (int32_t)y0;
    acc->extent.width = (uint32_t)((ax1 > bx1 ? ax1 : bx1) - x0); acc->extent.height = (uint32_t)((ay1 > by1 ? ay1 : by1) - y0);
}
// clamped into [0, w) x [0, h), the edges out to the 32-texel grid (tile GPUs bin in 16 / 32 texel tiles)
static VkRect2D rc_fit(const VkRect2D *a, uint32_t w, uint32_t h, int align) {
    int64_t x0 = a->offset.x, y0 = a->offset.y, x1 = x0 + a->extent.width, y1 = y0 + a->extent.height;
    if (align) { x0 &= ~31ll; y0 &= ~31ll; x1 = (x1 + 31) & ~31ll; y1 = (y1 + 31) & ~31ll; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)w) x1 = w;
    if (y1 > (int64_t)h) y1 = h;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    const VkRect2D o = {{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return o;
}
// ---- [4.1 29.11] atlas passes (vkn_rpass.h "the area of an ATLAS pass") ----
static uint64_t rc_px(const VkRect2D *a) { return (uint64_t)a->extent.width * a->extent.height; }
static int atlas_set(const vkn_rp_rec *r, uint32_t w, uint32_t h) {
    if (!r->has_d || !r->d.img) return 0;
    for (uint32_t i = 0; i < r->n; i++) if (r->c[i].img) return 0;
    return (uint64_t)w * h >= g_sarea_min;
}
// The area of a begin that knows it touches u (any: it knows something): the 32-grid fit, or the whole target when that is not <= 3/4 of it.
static VkRect2D sa_fit(const VkRect2D *u, int any, uint32_t w, uint32_t h, int *narrow) {
    const VkRect2D whole = {{0, 0}, {w, h}};
    *narrow = 0;
    if (!any || rc_empty(u)) return whole;
    const VkRect2D f = rc_fit(u, w, h, 1);
    if (rc_empty(&f) || rc_px(&f) * 4 > (uint64_t)w * h * 3) return whole;
    *narrow = 1; return f;
}
// The piece after a draw / clear touching c missed the open one: c + the hint; past the cap also 4.2's area and what was touched.
static VkRect2D sa_next(const vkn_rp_rec *r, const VkRect2D *c, uint32_t nsplit, uint32_t w, uint32_t h, int *narrow) {
    VkRect2D u = *c; int any = !rc_empty(c);
    if (r->hint_on) rc_union(&u, &any, &r->hint);
    if (nsplit > VKN_RP_SA_SPLITS) { rc_union(&u, &any, &r->a42); if (r->drawn_any) rc_union(&u, &any, &r->drawn); }
    return sa_fit(&u, any, w, h, narrow);
}
static void sa_note_area(vkn_rp_rec *r, const VkRect2D *a) { if (r->nsa < 6) r->sa_a[r->nsa] = *a; r->nsa++; }
static void sa_done(vkn_rp_rec *r) {   // the atlas instance ended for good: the census sample
    if (!r->sa_on) return;
    r->sa_on = 0;
    char b[sizeof g_sa_last]; int k = snprintf(b, sizeof b, "ctx %u: %u begin(s)", r->ctx, r->nsa);
    for (uint32_t i = 0; i < r->nsa && i < 6 && k < (int)sizeof b - 40; i++)
        k += snprintf(b + k, sizeof b - (size_t)k, "%s%d,%d %ux%u", i ? " " : " [", r->sa_a[i].offset.x, r->sa_a[i].offset.y, r->sa_a[i].extent.width, r->sa_a[i].extent.height);
    if (k < (int)sizeof b - 40) k += snprintf(b + k, sizeof b - (size_t)k, "]; %u draw / clear rectangle(s)", r->nsd);
    for (uint32_t i = 0; i < r->nsd && i < 12 && k < (int)sizeof b - 40; i++)
        k += snprintf(b + k, sizeof b - (size_t)k, "%s%d,%d %ux%u", i ? " " : " [", r->sa_d[i].offset.x, r->sa_d[i].offset.y, r->sa_d[i].extent.width, r->sa_d[i].extent.height);
    if (r->nsd && k < (int)sizeof b - 2) k += snprintf(b + k, sizeof b - (size_t)k, "]");
    if (k >= (int)sizeof b) k = (int)sizeof b - 1;
    pthread_mutex_lock(&g_sa_mu); memcpy(g_sa_last, b, (size_t)k + 1); g_sa_last_n = k; pthread_mutex_unlock(&g_sa_mu);
}
int vkn_rp_sa_last(char *buf, int cap) {
    if (!buf || cap <= 0) return 0;
    pthread_mutex_lock(&g_sa_mu); int n = g_sa_last_n < cap - 1 ? g_sa_last_n : cap - 1; memcpy(buf, g_sa_last, (size_t)n); buf[n] = 0; pthread_mutex_unlock(&g_sa_mu);
    return n;
}
void vkn_rp_area_hint(vkn_rp_rec *r, const VkRect2D *u) { if (!r) return; r->hint_on = u && !rc_empty(u); if (r->hint_on) r->hint = *u; }
int vkn_rp_atlas_open(const vkn_rp_rec *r) { return r && r->open && r->sa_on; }
void vkn_rp_note_vp(vkn_rp_rec *r, int tighter) { if (r && r->open && r->sa_on && tighter) ST(sa_draw_vp, 1); }
// The entry of the pass the recording begins now: the set + which time this recording begins it (0, 1, ...).
static int32_t pe_find(vkn_rp_rec *r, uint64_t set) {
    uint32_t n = 0, k;
    for (k = 0; k < r->nord && r->ord[k].set != set; k++) {}
    if (k < r->nord) n = ++r->ord[k].n;
    else if (r->nord < 64) { r->ord[r->nord].set = set; r->ord[r->nord].n = 0; r->nord++; }
    else return -1;
    const uint64_t key = (set ^ ((uint64_t)n + 1) * 0x9e3779b97f4a7c15ull) | 1;
    int32_t old = 0;
    for (int32_t i = 0; i < 64; i++) {
        if (r->pe[i].key == key) { r->pe[i].used = ++r->clock; return i; }
        if (r->pe[i].used < r->pe[old].used) old = i;
    }
    struct plan_ent *e = &r->pe[old]; memset(e, 0, sizeof *e); e->key = key; e->used = ++r->clock;   // a new pass: the oldest goes
    return old;
}
// What the entry predicts: the union of its last 4 instances. 0 = nothing to predict (new, backing off, or something touched all).
static int pe_predict(struct plan_ent *e, VkRect2D *out) {
    if (e->backoff) { e->backoff--; ST(plan_backoff, 1); return 0; }
    if (!e->nh) return 0;
    int any = 0; VkRect2D u = {{0, 0}, {0, 0}};
    for (uint32_t i = 0; i < e->nh; i++) rc_union(&u, &any, &e->h[i]);
    *out = u; return any;
}
static void pe_done(vkn_rp_rec *r) {   // the pass instance ended for good: what it touched into the history
    if (r->pe_i < 0) return;
    struct plan_ent *e = &r->pe[r->pe_i];
    e->wm[e->hi] = r->wmask;   // [5.3а] (before the ring moves: the same slot as the area)
    e->wmiss_bits = e->wmiss_bits << 1 | r->wsplit_inst; r->wsplit_inst = 0;
    if (__builtin_popcount(e->wmiss_bits & 0xffff) >= 2) { e->wback = 64; e->wmiss_bits = 0; }
    e->h[e->hi] = r->drawn_any ? r->drawn : (VkRect2D){{0, 0}, {0, 0}}; e->hi = (uint16_t)((e->hi + 1) & 3); if (e->nh < 4) e->nh++;
    e->grow_bits = e->grow_bits << 1 | e->grew; e->grew = 0;
    if (__builtin_popcount(e->grow_bits & 0xffff) >= 2) { e->backoff = 64; e->grow_bits = 0; }
    r->pe_i = -1;
}
// [5.3а 30.11] the tile model bytes of the attachments of mask in the open piece (texel bytes x its area x samples): what a NONE store saves
static uint64_t ws_bytes(const vkn_rp_rec *r, uint32_t mask) {
    uint64_t b = 0;
    for (uint32_t i = 0; i < r->info.ncolor && i < VKN_RP_COLORS; i++) if ((mask >> i & 1) && r->info.color[i]) b += vkn_mprof_fmt_bytes(r->info.color[i]);
    if ((mask & WS_DS) && r->info.depth) b += vkn_mprof_fmt_bytes(r->info.depth);
    return b * r->area.extent.width * r->area.extent.height * (r->info.samples ? (uint64_t)r->info.samples : 1);
}
static void (*g_after_hook)(VkCommandBuffer, uint32_t);   // [3.15б 27.11] vkn_rp_set_after_hook
void vkn_rp_set_after_hook(void (*fn)(VkCommandBuffer cb, uint32_t ctx)) { g_after_hook = fn; }
static void end_pass(vkn_rp_rec *r, int why) {
    if (!r->open) return;
    if (g_flush_hook) g_flush_hook(r->ctx);   // [3.8 26.11] deferred draws first (before the end hook ends queries / conditional blocks)
    if (g_end_hook) g_end_hook(r->ctx);
    vkCmdEndRenderPass(r->cb);
    vkn_mprof_pass_end(r->ctx, r->cb);   // [2.8]
    if (r->log_i >= 0 && (uint32_t)r->log_i < LOG_MAX) g_log[r->log_i].why = (uint32_t)why;   // [4.2]
    r->open = 0; r->closed_set = r->open_set; r->log_i = -1;
    ST(ends, 1); ST(ends_why[why], 1); r->last_why = (uint32_t)why;
    ST(fx_why[why][r->ctx & (VKN_RP_FX_CTX - 1)], 1);   // [5.8] by context
    r->last_fb = r->fb_end; r->fb_end = 0;   // [5.3в]
    if (r->wpred) { ST(ws_would_bytes, ws_bytes(r, r->wpred)); r->wpred = 0; }   // [5.3а] =2: what the piece would not have stored
    r->wnone = 0;
    if (why != VKN_RP_WHY_GROW && why != VKN_RP_WHY_STORE) { pe_done(r); sa_done(r); r->wmask = r->wforce = 0; }   // [4.2] (a grow continues the same instance); [4.1] a split too; [5.3а] a store split too
    if (g_ev_hook) { vkn_rp_ev e; memset(&e, 0, sizeof e); ev_att(&e, r); e.kind = VKN_RP_EV_END; e.why = why; e.area = r->area; g_ev_hook(&e); }   // [ghost 27.11]
    if (g_after_hook) g_after_hook(r->cb, r->ctx);   // [3.15б 27.11] the pre-pass packets' compute cull
    if (g_written_hook) {   // [С4/1 fast30] the targets of the pass that just ended (the set is still the pass's: vkn_rp_targets ends first)
        vkn_img *w[NA]; uint32_t nw = 0;
        for (uint32_t i = 0; i < r->n; i++) if (r->c[i].img) w[nw++] = r->c[i].img;
        if (r->has_d && r->d.img) w[nw++] = r->d.img;
        if (nw) g_written_hook(r->cb, r->ctx, w, nw);
    }
    r->pdraws = 0;
    if (r->hold_fn) {   // [4.4 29.11] the held dependency: right after the pass (and what its hooks recorded), before anything else
        void (*fn)(VkCommandBuffer, void *) = r->hold_fn; void *u = r->hold_u;
        r->hold_fn = NULL; r->hold_u = NULL; ST(holds_run, 1);
        fn(r->cb, u);
    }
}
static int any_pending(const vkn_rp_rec *r) { for (int i = 0; i < NA; i++) if (r->pend[i]) return 1; return r->pend_s; }
static void clear_pending(vkn_rp_rec *r) { memset(r->pend, 0, sizeof r->pend); r->pend_s = 0; }
static int begin_pass(vkn_rp_rec *r, int clear_only, int grow);
static int touch(vkn_rp_rec *r, const VkRect2D *rect);   // [4.2]
static int ws_write(vkn_rp_rec *r, uint32_t wm);   // [5.3а]
// Remembered clears that no pass took: image clears (a partial one: a clear-only pass).
static void flush_pending(vkn_rp_rec *r) {
    if (!any_pending(r) || !r->cb) { clear_pending(r); return; }
    int partial = 0;
    for (int i = 0; i < NA; i++) if (r->pend[i] && !r->pfull[i]) partial = 1;
    if (r->pend_s && !r->psfull) partial = 1;
    if (partial) { if (!begin_pass(r, 1, 0)) { end_pass(r, VKN_RP_WHY_CLEARONLY); ST(clear_only_passes, 1); } else { ST(clears_lost, 1); clear_pending(r); } return; }
    for (uint32_t i = 0; i < r->n; i++) {
        if (!r->pend[i]) continue;
        vkn_img *im = r->c[i].img;
        if (!im || vkn_rp_use(im) || vkn_fmt_is_compressed(im->d.format)) { ST(clears_lost, 1); continue; }
        const VkImageLayout rest = vkn_rp_rest(im);
        barrier(r->cb, im, VK_IMAGE_ASPECT_COLOR_BIT, rest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ANY_WRITE, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, r->c[i].level, 1, r->c[i].layer, 1};
        vkCmdClearColorImage(r->cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &r->pv[i].color, 1, &sr); vkn_img_stamp_by(im, (int)r->ctx, VKN_WK_CLEAR); r->work++;   // [pic29] [fast31] by whom; [4.4]
        ev_clear(r, VKN_RP_EV_CLEAR_IMG, i, &r->prect[i], &r->pv[i], NULL, 0);   // [ghost 27.11]
        barrier(r->cb, im, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, rest, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        ST(clears_img, 1);
        if (g_written_hook) g_written_hook(r->cb, r->ctx, &im, 1);   // [С4/1 fast30]
    }
    if ((r->pend[DI] || r->pend_s) && r->has_d && r->d.img && !vkn_rp_use(r->d.img)) {
        vkn_img *im = r->d.img; const VkImageAspectFlags all = vkn_rp_aspects(im->d.format), a = (r->pend[DI] ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (r->pend_s ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        const VkImageLayout rest = vkn_rp_rest(im);
        barrier(r->cb, im, all, rest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ANY_WRITE, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const VkClearDepthStencilValue v = {r->pv[DI].depthStencil.depth, r->pstencil};
        const VkImageSubresourceRange sr = {a & all, r->d.level, 1, r->d.layer, 1};
        if (sr.aspectMask) { vkCmdClearDepthStencilImage(r->cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &v, 1, &sr); vkn_img_stamp_by(im, (int)r->ctx, VKN_WK_CLEAR); ev_clear(r, VKN_RP_EV_CLEAR_IMG, DI, &r->prect[DI], &r->pv[DI], NULL, 0); }   // [pic29]
        barrier(r->cb, im, all, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, rest, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        ST(clears_img, 1);
        if (g_written_hook) g_written_hook(r->cb, r->ctx, &im, 1);   // [С4/1 fast30]
    } else if (r->pend[DI] || r->pend_s) ST(clears_lost, 1);
    clear_pending(r);
}
// [2.8] the pass for vkn_mprof: attachments, formats, which load (LOAD) / clear (CLEAR); every attachment is stored (STORE)
static void prof_pass(const vkn_rp_rec *r, const rp_key *k, uint32_t w, uint32_t h, const VkRect2D *area) {
    vkn_mprof_pass p; memset(&p, 0, sizeof p);
    p.ncolor = k->ncolor; p.w = w; p.h = h; p.samples = k->samples; p.aw = area->extent.width; p.ah = area->extent.height;   // [4.1 29.11] the MB by the render area
    p.nostore_mask = k->snone;   // [5.3а] STORE_OP_NONE attachments (bit 8 = depth / stencil)
    for (uint32_t i = 0; i < k->ncolor && i < VKN_MP_COLORS; i++) if (k->fmt[i]) { p.color[i] = (VkFormat)k->fmt[i]; p.img[i] = r->c[i].img; p.load_mask |= (uint32_t)!k->load[i] << i; p.clear_mask |= (uint32_t)k->load[i] << i; }
    if (k->has_depth) {
        p.depth = (VkFormat)k->fmt[DI]; p.img[VKN_MP_COLORS] = r->d.img; p.load_mask |= (uint32_t)!k->load[DI] << 8; p.clear_mask |= (uint32_t)k->load[DI] << 8;
        if (vkn_fmt_is_depth(p.depth) & 2) { p.load_mask |= (uint32_t)!k->sload << 9; p.clear_mask |= (uint32_t)k->sload << 9; }
    }
    vkn_mprof_pass_begin(r->ctx, r->cb, &p);
}
// Opens the pass of the current set (remembered clears folded). 0 = open.
static int begin_pass(vkn_rp_rec *r, int clear_only, int grow) {
    if (!r->cb) return -1;
    if (!r->n && !r->has_d) { ST(no_targets, 1); return -1; }
    uint32_t w, h;
    if (!set_dims(r, &w, &h)) { ST(no_targets, 1); return -1; }
    rp_key k; memset(&k, 0, sizeof k);
    VkImageView views[NA]; VkClearValue cv[NA]; uint32_t na = 0; uint64_t uids[NA];
    memset(cv, 0, sizeof cv);
    k.ncolor = (uint8_t)r->n; k.samples = VK_SAMPLE_COUNT_1_BIT;
    vkn_rp_info info; memset(&info, 0, sizeof info);
    int samples = -1;
    for (uint32_t i = 0; i <= r->n; i++) {
        const int dep = i == r->n;
        if (dep && !r->has_d) break;
        const vkn_rp_att *a = dep ? &r->d : &r->c[i];
        if (!a->img) continue;
        vkn_img *im = a->img;
        if (im->d.type == VK_IMAGE_TYPE_3D) { ST(no_view, 1); return -1; }   // [С4/1 fast28] a 2D view of a 3D image needs 2D_ARRAY_COMPATIBLE (ours have none): never an invalid view (the old path: fatal)
        if (vkn_rp_use(im)) return -1;
        if (!__atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED)) __atomic_store_n(&im->gpu_written, 1, __ATOMIC_RELAXED);   // [С4/1 fast28] a target: its storage no longer holds its texels
        vkn_img_stamp_by(im, (int)r->ctx, VKN_WK_PASS);   // [pic29] written by this pass (its draws / its load op); [fast31] by this context
        uint32_t x, y; att_dims(a, &x, &y);
        if (x != w || y != h) ST(size_mismatch, 1);
        if (samples < 0) samples = im->d.samples; else if (samples != (int)im->d.samples) { ST(size_mismatch, 1); return -1; }
        const VkFormat af = a->fmt ? a->fmt : im->d.format;   // [С4/1 fast30] an alias's own format (a MUTABLE_FORMAT image of its size class)
        const vkn_view_desc vd = {.type = VK_IMAGE_VIEW_TYPE_2D, .format = af, .base_level = a->level, .levels = 1, .base_layer = a->layer, .layers = 1, .att = 1};
        const VkImageView v = vkn_img_view(im, &vd);
        if (!v) { ST(no_view, 1); return -1; }
        const int j = dep ? DI : (int)i;
        k.fmt[j] = (uint32_t)af; k.rest[j] = (uint32_t)vkn_rp_rest(im);
        if (r->pend[j] && r->pfull[j]) { k.load[j] = 1; cv[na] = r->pv[j]; }
        if (dep) {
            k.has_depth = 1; k.dgen = (uint8_t)vkn_rp_depth_general();
            if (r->pend_s && r->psfull) { k.sload = 1; cv[na].depthStencil.stencil = r->pstencil; }
            info.depth = af;
        } else info.color[i] = af;
        uids[na] = im->uid; views[na++] = v;   // [5.5f.9]
    }
    if (!na) { ST(no_targets, 1); return -1; }
    k.samples = (uint8_t)(samples > 0 ? samples : 1);
    // [4.2] the plan's entry of a new instance (here, before the pass object: [5.3а] the store rule reads its history); a grow / store split
    // continues the instance
    if (!grow) { r->drawn_any = 0; r->pe_i = -1; r->sa_on = 0; r->wmask = r->wforce = 0; r->wsplit_inst = 0; if (g_plan && !clear_only) r->pe_i = pe_find(r, r->set); }
    {   // [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores: what this piece writes for sure (CLEAR loads, folded partial clears, the first draw), what the
        // instance wrote already, what its last instances wrote; the rest of the bound attachments begins STORE_OP_NONE (=1) / is counted (=2)
        uint32_t bound = 0, sure = r->q_wmask;
        for (uint32_t j = 0; j < r->n && j < VKN_RP_COLORS; j++) if (k.fmt[j]) { bound |= 1u << j; if (k.load[j] || (r->pend[j] && !r->pfull[j])) sure |= 1u << j; }
        if (k.has_depth) { bound |= WS_DS; if (k.load[DI] || k.sload || (r->pend[DI] && !r->pfull[DI]) || (r->pend_s && !r->psfull)) sure |= WS_DS; }
        uint32_t none = 0;
        if (g_ws && bound) {
            if (clear_only) none = bound & ~sure;   // (a clear-only piece writes its clears and nothing else)
            else if (r->pe_i >= 0) {
                struct plan_ent *e = &r->pe[r->pe_i];
                if (e->wback) { if (!grow) { e->wback--; ST(ws_backoff, 1); } }
                else if (e->nh >= 2) { uint32_t past = 0; for (uint32_t q = 0; q < e->nh && q < 4; q++) past |= e->wm[q]; none = bound & ~(sure | past | r->wmask | r->wforce); }
            }
        }
        if (vkn_rp_wstore_acts()) { k.snone = (uint16_t)none; r->wpred = 0; } else { k.snone = 0; r->wpred = none; if (none) ST(ws_would_pieces, 1); }
        r->wnone = k.snone;
        if (k.snone) { ST(ws_pieces, 1); ST(ws_none_col, (uint64_t)__builtin_popcount(k.snone & 0xff)); ST(ws_none_ds, k.snone >> 8 & 1); }
    }
    const VkRenderPass rp = rp_get(&k);
    if (!rp) return -1;
    const uint32_t sl = r->slot % VKN_MT_RING;
    const VkFramebuffer fb = fb_get(r, sl, rp, views, uids, na, w, h);   // [5.5f.9] (the cache / one a begin; no limit a recording)
    if (!fb) return -1;
    // [4.2 27.11] the render area: the whole target, or (the plan) what the passes of this key touched lately + what this begin
    // already knows it touches (the first draw, the partial clears it runs now); never narrowed under a folded full clear
    VkRect2D area = {{0, 0}, {w, h}};
    const int split = grow == 2; if (split) grow = 1;   // [5.3а] a store split: the piece before's area, the instance goes on (as a grow, but not the whole target)
    const int was_narrowed = r->narrowed;
    r->narrowed = 0; r->would_ok = 0; r->clear_only = clear_only;
    if (split) { area = r->area; r->narrowed = was_narrowed; }
    else if (g_plan) {
        int anyclear = k.sload;
        for (int j = 0; j < NA; j++) if (k.fmt[j] && k.load[j]) anyclear = 1;
        VkRect2D pred = {{0, 0}, {0, 0}}; int ok = 0;
        if (!grow && !clear_only && r->pe_i >= 0) ok = pe_predict(&r->pe[r->pe_i], &pred);   // ([5.3а] the entry: found above)
        if (clear_only) ok = 1;   // exactly its clears (below)
        if (ok && !grow) {
            if (r->q_rect) rc_union(&pred, &ok, r->q_rect); else if (!clear_only) ok = 0;   // (the first draw touches the whole target)
            for (uint32_t i = 0; i < r->n; i++) if (r->pend[i] && !r->pfull[i] && r->c[i].img) rc_union(&pred, &ok, &r->prect[i]);
            if (r->has_d && r->d.img && r->pend[DI] && !r->pfull[DI]) rc_union(&pred, &ok, &r->prect[DI]);
            if (r->has_d && r->d.img && r->pend_s && !r->psfull) rc_union(&pred, &ok, &r->psrect);
        }
        VkRect2D a42 = area; int n42 = 0;   // what 4.2 gives this begin (a grow: the whole target)
        if (ok && !anyclear && !rc_empty(&pred)) {
            const VkRect2D fit = rc_fit(&pred, w, h, 1);
            if (!rc_empty(&fit) && (uint64_t)fit.extent.width * fit.extent.height * 4 <= (uint64_t)w * h * 3) { a42 = fit; n42 = 1; }
        }
        // [4.1 29.11] an atlas pass (SHADOWAREA >= 1, PLAN=1): the area of what this begin knows it touches - no history
        const int atl = g_sarea && g_plan == VKN_RP_PLAN_ON && !clear_only && atlas_set(r, w, h);
        VkRect2D ap = area; int np = 0;
        if (atl) {
            if (!grow) { r->sa_on = 1; r->splits = 0; r->nsa = r->nsd = 0; r->a42 = a42; r->alt_whole = !n42; ST(sa_inst, 1); }
            if (!anyclear && r->q_rect) {
                if (grow) ap = sa_next(r, r->q_rect, r->splits, w, h, &np);
                else {
                    VkRect2D u = *r->q_rect; int any = !rc_empty(&u);
                    if (r->hint_on) rc_union(&u, &any, &r->hint);
                    for (uint32_t i = 0; i < r->n; i++) if (r->pend[i] && !r->pfull[i] && r->c[i].img) rc_union(&u, &any, &r->prect[i]);
                    if (r->has_d && r->d.img && r->pend[DI] && !r->pfull[DI]) rc_union(&u, &any, &r->prect[DI]);
                    if (r->has_d && r->d.img && r->pend_s && !r->psfull) rc_union(&u, &any, &r->psrect);
                    ap = sa_fit(&u, any, w, h, &np);
                }
            }
            if (r->hint_on) ST(sa_hint, 1);
            if (!grow) {
                if (g_sarea == VKN_RP_SA_VERIFY) r->alt = ap;   // =2: this rule's first piece, run alongside 4.2's real area
                else r->alt = a42;                              // =1: 4.2's area, run alongside
            }
        }
        if (g_plan == VKN_RP_PLAN_VERIFY) { if (n42) { r->would = a42; r->would_ok = 1; ST(plan_would, 1); } }
        else if (atl && g_sarea == VKN_RP_SA_ON) { if (np) { area = ap; r->narrowed = 1; ST(plan_narrowed, 1); } }
        else if (n42) { area = a42; r->narrowed = 1; ST(plan_narrowed, 1); if (clear_only) ST(plan_clear_only_narrowed, 1); }
    }
    {   // the tile-traffic model (as vkn_mprof_pass_mb: every attachment stored, LOAD ones loaded; the stencil plane of a LOAD stencil alone 1 byte)
        uint64_t ld = 0, sto = 0, px = (uint64_t)area.extent.width * area.extent.height * k.samples, fpx = (uint64_t)w * h * k.samples;
        for (int j = 0; j < NA; j++) {
            if (!k.fmt[j]) continue;
            const uint64_t b = vkn_mprof_fmt_bytes((VkFormat)k.fmt[j]);
            if (k.snone >> j & 1) ST(ws_saved_bytes, b * px); else sto += b;   // [5.3а] a NONE attachment is not written back
            if (!k.load[j]) ld += b; else if (j == DI && !k.sload && (vkn_fmt_is_depth((VkFormat)k.fmt[j]) & 2)) ld += 1;
        }
        ST(model_load, ld * px); ST(model_store, sto * px); ST(model_full_load, ld * fpx); ST(model_full_store, sto * fpx);
        r->would_bytes = r->would_ok ? (ld + sto) * (fpx - (uint64_t)r->would.extent.width * r->would.extent.height * k.samples) : 0;
        if (r->would_bytes) ST(model_would_saved, r->would_bytes);
    }
    if (r->sa_on) {   // [4.1 29.11] the atlas census: what ran, the other rule (at the instance's begin; its later growth in touch), the whole atlas
        uint64_t b = 0;
        for (int j = 0; j < NA; j++) if (k.fmt[j]) { const uint64_t t = vkn_mprof_fmt_bytes((VkFormat)k.fmt[j]); b += t; if (!k.load[j]) b += t; }
        r->bpx = b * k.samples;
        ST(sa_begins, 1); ST(sa_bytes, r->bpx * rc_px(&area)); if (rc_px(&area) == (uint64_t)w * h) ST(sa_whole, 1);
        if (!grow) { ST(sa_full_bytes, r->bpx * (uint64_t)w * h); ST(sa_alt_bytes, r->bpx * rc_px(&r->alt)); }
        sa_note_area(r, &area);
    }
    const VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = area, .clearValueCount = na, .pClearValues = cv};
    if (vkn_mprof_on) prof_pass(r, &k, w, h, &area);   // [2.8] right before the begin: its timestamp, targets, MB, the dump's list
    vkCmdBeginRenderPass(r->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    r->open = 1; r->area = bi.renderArea;
    r->pw_col = 0; r->pw_dep = (uint8_t)(k.has_depth && (k.load[DI] || k.sload));   // [ghost2] (everything before is stored: the pass began with LOAD / CLEAR)
    r->pdr = 0;   // [ghost5]
    r->pdu = 0; r->rdip = 0;   // [5.17] (a new subpass: nothing sampled in it, nothing unknown drawn in it)
    r->pw_z = (uint8_t)(k.has_depth && k.load[DI]); r->pw_s = (uint8_t)(k.has_depth && k.sload); r->rd_asp = 0;   // [5.8] (CLEAR loads by aspect)
    for (uint32_t j = 0; j < r->n && j < VKN_RP_COLORS; j++) if (k.fmt[j] && k.load[j]) r->pw_col = 1;
    uint32_t folded = 0, loads = 0, clears = 0;
    for (int j = 0; j < NA; j++) if (k.fmt[j]) { if (k.load[j]) { clears |= 1u << j; folded++; } else loads |= 1u << j; }
    if (k.sload) folded++;
    // partial remembered clears: inside the pass now
    VkClearAttachment ca[NA + 1]; VkClearRect cr[NA + 1]; uint32_t nca = 0;
    for (uint32_t i = 0; i < r->n; i++) if (r->pend[i] && !r->pfull[i] && r->c[i].img) {
        ca[nca] = (VkClearAttachment){VK_IMAGE_ASPECT_COLOR_BIT, i, r->pv[i]}; cr[nca] = (VkClearRect){r->prect[i], 0, 1}; nca++; }
    if (r->has_d && r->d.img) {
        const VkImageAspectFlags all = vkn_rp_aspects(r->d.img->d.format);
        if (r->pend[DI] && !r->pfull[DI] && (all & VK_IMAGE_ASPECT_DEPTH_BIT)) { VkClearValue v = r->pv[DI]; ca[nca] = (VkClearAttachment){VK_IMAGE_ASPECT_DEPTH_BIT, 0, v}; cr[nca] = (VkClearRect){r->prect[DI], 0, 1}; nca++; }
        if (r->pend_s && !r->psfull && (all & VK_IMAGE_ASPECT_STENCIL_BIT)) { VkClearValue v; v.depthStencil.depth = 0; v.depthStencil.stencil = r->pstencil; ca[nca] = (VkClearAttachment){VK_IMAGE_ASPECT_STENCIL_BIT, 0, v}; cr[nca] = (VkClearRect){r->psrect, 0, 1}; nca++; }
    }
    int cleared = 0;
    if (g_ev_hook) {   // [ghost 27.11] the begin: load ops (CLEAR = a folded full clear), the render area
        vkn_rp_ev e; memset(&e, 0, sizeof e); ev_att(&e, r); e.kind = VKN_RP_EV_BEGIN; e.area = area; e.w = w; e.h = h; e.clear_only = clear_only; e.grow = grow; e.narrowed = r->narrowed;
        for (uint32_t i = 0; i < r->n && i < VKN_RP_COLORS; i++) { e.load[i] = k.load[i]; if (k.load[i]) e.lv[i] = r->pv[i]; }
        e.load[VKN_RP_COLORS] = (uint8_t)(k.load[DI] | k.sload << 1); e.lv[VKN_RP_COLORS] = r->pv[DI];
        g_ev_hook(&e);
    }
    for (uint32_t i = 0; i < nca; i++) if (cr[i].rect.extent.width && cr[i].rect.extent.height) { vkCmdClearAttachments(r->cb, 1, &ca[i], 1, &cr[i]); ST(clears_att, 1); cleared = 1;
        ev_clear(r, VKN_RP_EV_CLEAR_ATT, ca[i].aspectMask == VK_IMAGE_ASPECT_COLOR_BIT ? ca[i].colorAttachment : DI, &cr[i].rect, &ca[i].clearValue, NULL, 1); }   // [ghost 27.11] (fixed 1: folded at the begin)
    if (cleared) vkn_drvw_cleared((int)r->ctx);   // [4.3 27.11]
    for (uint32_t q = 0; q < nca; q++) { if (ca[q].aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) r->pw_col = 1; else { r->pw_dep = 1;   // [ghost2] folded partial clears
        r->pw_z |= (uint8_t)((ca[q].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0); r->pw_s |= (uint8_t)((ca[q].aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0); } }   // [5.8]
    ST(clears_folded, folded);
    clear_pending(r);
    info.rp = rp; info.ncolor = r->n; info.samples = (VkSampleCountFlagBits)k.samples; info.w = w; info.h = h;
    r->info = info; r->open_set = r->set;
    if (!r->first_set) r->first_set = r->set;
    r->last_set = r->set;
    if (r->closed_set == r->set && !grow) { ST(reopen_same, 1); ST(reopen_why[r->last_why < VKN_RP_WHY_N ? r->last_why : VKN_RP_WHY_OTHER], 1); }   // [4.2] by why
    ST(begins, 1); ST(begins_ctx[r->ctx & 31], 1);
    r->work++; r->pdraws = 0;   // [4.4]
    const uint32_t arm = atomic_load_explicit(&g_log_arm, memory_order_relaxed);
    r->log_i = -1;
    if (arm) {
        const uint32_t li = atomic_fetch_add(&g_log_n, 1);
        if (li < arm && li < LOG_MAX) {
            g_log[li] = (vkn_rp_log){r->ctx, r->n, w, h, loads, clears, 0, info.color[0], info.depth, r->set, area, clear_only ? VKN_RP_WHY_CLEARONLY : VKN_RP_WHY_N, (uint32_t)grow};
            if (clear_only) g_log[li].draws = UINT32_MAX; else r->log_i = (int32_t)li;
        }
    }
    return 0;
}

void vkn_rp_rec_begin(vkn_rp_rec *r, VkCommandBuffer cb, uint32_t slot) {
    if (!r) return;
    fb_slot_done(r, slot % VKN_MT_RING);   // the GPU finished this slot's last recording ([5.5f.9] its framebuffers / the cache's hold on the slot)
    r->cb = cb; r->slot = slot; r->open = 0; r->fbd_rd = 0; r->pdr = 0; r->ds_next = r->pdu = r->rdip = 0; r->pw_z = r->pw_s = r->rd_asp = r->fbd_asp = r->ds_wb = r->last_fx = 0; r->fb_end = r->last_fb = 0; r->n = 0; r->has_d = 0; r->set = 0; r->closed_set = 0; r->first_set = r->last_set = 0;
    clear_pending(r); r->has_sc = 0; r->log_i = -1;
    r->hold_fn = NULL; r->hold_u = NULL; r->pdraws = 0;   // [4.4] (the last recording's close ran any held one)
    r->nord = 0; r->pe_i = -1; r->narrowed = r->would_ok = 0; r->drawn_any = 0; r->last_why = VKN_RP_WHY_SET;   // [4.2] (the history stays)
    r->sa_on = 0; r->hint_on = 0;   // [4.1 29.11]
    r->wmask = r->wnone = r->wforce = r->q_wmask = r->wpred = 0; r->cw_said = 0; r->wsplit_inst = 0;   // [5.3а]
    static _Atomic int caps; if (!atomic_exchange(&caps, 1)) vkn_rp_caps();
}
// [P3] the recording goes on in another buffer of the same ring slot (vkn_mtf_split): the pass ends here (its clears run in the old
// buffer); the targets, the scissor and the slot's framebuffers stay; the next draw begins a pass again (load / store)
void vkn_rp_rec_switch(vkn_rp_rec *r, VkCommandBuffer cb) {   // (cb NULL: only the end of the pass and the pending clears, before the old buffer ends)
    if (!r || !r->cb) return;
    end_pass(r, VKN_RP_WHY_CLOSE);
    flush_pending(r);
    if (cb) { r->cb = cb; r->open = 0; }
}
void vkn_rp_rec_close(vkn_rp_rec *r) {
    if (!r || !r->cb) return;
    end_pass(r, VKN_RP_WHY_CLOSE);
    flush_pending(r);
    r->cb = VK_NULL_HANDLE;
}
static uint64_t set_hash(uint32_t n, const vkn_rp_att *c, const vkn_rp_att *d) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < n; i++) { h = (h ^ (uint64_t)(uintptr_t)c[i].img) * 1099511628211ull; h = (h ^ (c[i].level | (uint64_t)c[i].layer << 16 | (uint64_t)c[i].fmt << 32)) * 1099511628211ull; }
    if (d && d->img) { h = (h ^ (uint64_t)(uintptr_t)d->img ^ 0xd) * 1099511628211ull; h = (h ^ (d->level | (uint64_t)d->layer << 16)) * 1099511628211ull; }
    h ^= n; return h ? h : 1;
}
void vkn_rp_targets(vkn_rp_rec *r, uint32_t n, const vkn_rp_att *color, const vkn_rp_att *depth) {
    if (!r) return;
    if (n > VKN_RP_COLORS) n = VKN_RP_COLORS;
    const uint64_t h = set_hash(n, color, depth);
    if (h == r->set) return;
    end_pass(r, VKN_RP_WHY_SET);
    flush_pending(r);
    r->n = n; memset(r->c, 0, sizeof r->c);
    if (n) memcpy(r->c, color, sizeof *color * n);
    r->has_d = depth && depth->img; r->d = r->has_d ? *depth : (vkn_rp_att){0};
    r->set = h; r->closed_set = 0;
    ST(sets, 1);
}
// [P3 fast36] a chunk recorder starts on its parent's targets and scissor: the engine's SetRenderTargets wrapper (0x3288d9c) skips the NVN
// call when the context's cache says these targets are set, and the chunk runs on a copy of the parent's context (fast36: no pass, the world dropped)
void vkn_rp_rec_inherit(vkn_rp_rec *r, const vkn_rp_rec *p) {
    if (!r || !p) return;
    vkn_rp_targets(r, p->n, p->c, p->has_d ? &p->d : NULL);
    r->has_sc = p->has_sc; memcpy(r->sc, p->sc, sizeof r->sc);
}
void vkn_rp_scissor(vkn_rp_rec *r, int32_t x, int32_t y, int32_t w, int32_t h) { if (r) { r->has_sc = 1; r->sc[0] = x; r->sc[1] = y; r->sc[2] = w; r->sc[3] = h; } }
void vkn_rp_scissor_reset(vkn_rp_rec *r) { if (r) r->has_sc = 0; }
// [ghost 27.11] A remembered clear of attachment j (DI: depth / stencil) would be replaced by one that does not cover it: counted, named,
// and with DM_VK_NATIVE_GHOST=1 every remembered clear runs now (flush_pending: an image clear, or a clear-only pass for partial ones).
static void pend_replace(vkn_rp_rec *r, uint32_t j, const VkRect2D *now) {
    ST(clears_replaced, 1);
    const VkRect2D old = j == DI && !r->pend[DI] ? r->psrect : r->prect[j];
    ev_clear(r, VKN_RP_EV_CLEAR_REPLACED, j == DI ? VKN_RP_COLORS : j, now, &r->pv[j], &old, g_ghost);
    static _Atomic int told;
    if (atomic_fetch_add(&told, 1) < 16)
        vkn_logf("pass [ghost 27.11]: ctx %u: a remembered clear of %s #%llx (%d,%d %ux%u) %s by a clear of (%d,%d %ux%u) before any pass began (DM_VK_NATIVE_GHOST=%d)",
                 r->ctx, j == DI ? "depth / stencil" : "colour", (unsigned long long)(j == DI ? (r->d.img ? r->d.img->tag : 0) : (r->c[j].img ? r->c[j].img->tag : 0)),
                 old.offset.x, old.offset.y, old.extent.width, old.extent.height, g_ghost ? "runs first instead of being replaced" : "LOST (replaced)",
                 now->offset.x, now->offset.y, now->extent.width, now->extent.height, g_ghost);
    if (g_ghost) { ST(clears_replaced_run, 1); flush_pending(r); }
}
void vkn_rp_clear_color(vkn_rp_rec *r, uint32_t idx, const VkClearColorValue *v, uint32_t mask) {
    if (!r || !v) return;
    if (idx >= r->n || !r->c[idx].img || !(mask & 0xf)) { ST(clears_lost, 1); return; }
    if ((mask & 0xf) != 0xf) ST(clears_mask, 1);   // (the engine always clears all four channels: ETR-MAP-3 7)
    int full; const VkRect2D rect = clear_rect(r, &full);
    if (r->open) {
        if (!rect.extent.width || !rect.extent.height) return;
        if (g_ws && ws_write(r, 1u << idx)) { ST(clears_lost, 1); return; }   // [5.3а] a write of a NONE attachment splits the pass first
        if (g_plan && touch(r, &rect)) { ST(clears_lost, 1); return; }   // [4.2] (a narrowed area grows first)
        const VkClearAttachment ca = {VK_IMAGE_ASPECT_COLOR_BIT, idx, {.color = *v}}; const VkClearRect cr = {rect, 0, 1};
        if (g_flush_hook) g_flush_hook(r->ctx);   // [3.8 26.11] (draws before the clear stay before it)
        vkCmdClearAttachments(r->cb, 1, &ca, 1, &cr); ST(clears_att, 1); r->pw_col = 1;   // [ghost2]
        vkn_drvw_cleared((int)r->ctx);   // [4.3 27.11] DM_GFX_CLEAR_REBIND
        ev_clear(r, VKN_RP_EV_CLEAR_ATT, idx, &rect, &ca.clearValue, NULL, 0);   // [ghost 27.11]
        return;
    }
    if (r->pend[idx] && !rc_inside(&r->prect[idx], &rect)) pend_replace(r, idx, &rect);   // [ghost 27.11] the remembered one is not covered by this one
    r->pend[idx] = 1; r->pv[idx].color = *v; r->prect[idx] = rect; r->pfull[idx] = (uint8_t)full;
    { VkClearValue cv; cv.color = *v; ev_clear(r, VKN_RP_EV_CLEAR_PEND, idx, &rect, &cv, NULL, 0); }
}
static void clear_ds_at(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *at);
void vkn_rp_clear_ds(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil) { clear_ds_at(r, depth_on, depth, stencil_on, stencil, NULL); }
// [Р10 2.12]
VkRect2D vkn_rp_clear_area(const vkn_rp_rec *r, int *full) {
    int f = 1; VkRect2D a = {{0, 0}, {0, 0}};
    if (r) a = clear_rect(r, &f);
    if (full) *full = f;
    return a;
}
void vkn_rp_clear_ds_rect(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *rect) {
    if (rect) clear_ds_at(r, depth_on, depth, stencil_on, stencil, rect);
}
static void clear_ds_at(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *at) {   // at: NULL = the scissor
    if (!r || (!depth_on && !stencil_on)) return;
    if (!r->has_d || !r->d.img) { ST(clears_lost, 1); return; }
    const VkImageAspectFlags all = vkn_rp_aspects(r->d.img->d.format);
    if (!(all & VK_IMAGE_ASPECT_STENCIL_BIT)) stencil_on = 0;
    if (!(all & VK_IMAGE_ASPECT_DEPTH_BIT)) depth_on = 0;
    if (!depth_on && !stencil_on) { ST(clears_lost, 1); return; }
    int full; VkRect2D rect = clear_rect(r, &full);
    if (at) {   // [Р10] the given rectangle (inside the set: clear_rect's rule)
        uint32_t w = 0, h = 0; set_dims(r, &w, &h);
        int64_t x0 = at->offset.x < 0 ? 0 : at->offset.x, y0 = at->offset.y < 0 ? 0 : at->offset.y;
        int64_t x1 = (int64_t)at->offset.x + at->extent.width, y1 = (int64_t)at->offset.y + at->extent.height;
        if (x1 > (int64_t)w) x1 = w;
        if (y1 > (int64_t)h) y1 = h;
        if (x1 < x0) x1 = x0;
        if (y1 < y0) y1 = y0;
        rect.offset.x = (int32_t)x0; rect.offset.y = (int32_t)y0; rect.extent.width = (uint32_t)(x1 - x0); rect.extent.height = (uint32_t)(y1 - y0);
        full = rect.offset.x == 0 && rect.offset.y == 0 && rect.extent.width == w && rect.extent.height == h;
    }
    if (r->open) {
        if (!rect.extent.width || !rect.extent.height) return;
        VkClearAttachment ca = {(depth_on ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil_on ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, {.depthStencil = {depth, stencil & 0xff}}};
        const VkClearRect cr = {rect, 0, 1};
        if (g_ws && ws_write(r, WS_DS)) { ST(clears_lost, 1); return; }   // [5.3а]
        if (g_plan && touch(r, &rect)) { ST(clears_lost, 1); return; }   // [4.2]
        if (g_flush_hook) g_flush_hook(r->ctx);   // [3.8 26.11]
        vkCmdClearAttachments(r->cb, 1, &ca, 1, &cr); ST(clears_att, 1); r->pw_dep = 1;   // [ghost2]
        r->pw_z |= (uint8_t)(depth_on != 0); r->pw_s |= (uint8_t)(stencil_on != 0);   // [5.8]
        vkn_drvw_cleared((int)r->ctx);   // [4.3 27.11] DM_GFX_CLEAR_REBIND
        ev_clear(r, VKN_RP_EV_CLEAR_ATT, DI, &rect, &ca.clearValue, NULL, 0);   // [ghost 27.11]
        return;
    }
    if ((depth_on && r->pend[DI] && !rc_inside(&r->prect[DI], &rect)) || (stencil_on && r->pend_s && !rc_inside(&r->psrect, &rect))) pend_replace(r, DI, &rect);   // [ghost 27.11]
    { VkClearValue cv; cv.depthStencil.depth = depth; cv.depthStencil.stencil = stencil & 0xff; ev_clear(r, VKN_RP_EV_CLEAR_PEND, DI, &rect, &cv, NULL, 0); }
    if (depth_on) { r->pend[DI] = 1; r->pv[DI].depthStencil.depth = depth; r->prect[DI] = rect; r->pfull[DI] = (uint8_t)full; }
    if (stencil_on) { r->pend_s = 1; r->pstencil = stencil & 0xff; r->psrect = rect; r->psfull = (uint8_t)full; }
}
// [4.2 27.11] The open pass is going to touch rect (NULL = the whole target): a narrowed area that does not hold it grows (the pass ends
// and reopens on the whole target, LOAD: what the first part stored is in memory, outside its area nothing was touched); what was
// touched goes into the history. 0 = open, -1 = the reopen failed.
static int touch(vkn_rp_rec *r, const VkRect2D *rect) {
    const VkRect2D full = {{0, 0}, {r->info.w, r->info.h}};
    const VkRect2D c = rect ? rc_fit(rect, r->info.w, r->info.h, 0) : full;
    const int split = r->sa_on && g_sarea == VKN_RP_SA_ON;   // [4.1 29.11] an atlas pass splits instead of growing to the whole atlas
    if (r->sa_on) {   // [4.1] the other rule run alongside, the census sample
        if (r->nsd < 12) r->sa_d[r->nsd] = c;
        r->nsd++;
        if (g_sarea == VKN_RP_SA_ON) {   // 4.2: a miss would have grown to the whole atlas (and counts towards its back-off, as it would have)
            if (!r->alt_whole && !rc_inside(&c, &r->alt)) { r->alt_whole = 1; ST(sa_alt_bytes, r->bpx * (uint64_t)r->info.w * r->info.h); if (r->pe_i >= 0) r->pe[r->pe_i].grew = 1; }
        } else if (!rc_inside(&c, &r->alt)) {   // =2: this rule would split here
            int np; r->splits++; r->alt = sa_next(r, &c, r->splits, r->info.w, r->info.h, &np); ST(sa_alt_bytes, r->bpx * rc_px(&r->alt));
        }
    }
    if (r->narrowed && !rc_inside(&c, &r->area)) {
        if (!split && r->pe_i >= 0) r->pe[r->pe_i].grew = 1;
        end_pass(r, VKN_RP_WHY_GROW);
        if (split) { r->splits++; ST(sa_splits, 1); if (r->splits > VKN_RP_SA_SPLITS) ST(sa_split_cap, 1); } else ST(plan_grows, 1);
        r->q_rect = &c; const int bad = begin_pass(r, 0, 1); r->q_rect = NULL;
        if (bad) return -1;
    }
    if (r->would_ok && !rc_inside(&c, &r->would)) { r->would_ok = 0; ST(plan_would_grow, 1); __atomic_sub_fetch(&g_st.model_would_saved, r->would_bytes, RLX); }
    rc_union(&r->drawn, &r->drawn_any, &c);
    return 0;
}
// [5.3а 30.11] DM_VK_NATIVE_ONCHIP stores: something of the open piece is about to write wm. =1: an attachment begun NONE among them -> the piece
// ends (nothing wrote it: NONE kept memory as it was) and the instance reopens at once (LOAD everything, STORE what is written from now on);
// =2: the prediction that would have split here is dropped (counted). Then wm counts as written. 0 = open, -1 = the reopen failed.
static int ws_write(vkn_rp_rec *r, uint32_t wm) {
    if (!wm || !r->open) { r->wmask |= wm; return 0; }
    if (r->wpred & wm) { ST(ws_would_splits, 1); r->wpred &= ~wm; }
    if (r->wnone & wm) {
        ST(ws_splits, 1); r->wsplit_inst = 1;
        r->wforce |= wm; r->wmask |= wm;
        const uint32_t q = r->q_wmask; r->q_wmask = wm;
        end_pass(r, VKN_RP_WHY_STORE);
        const int bad = begin_pass(r, 0, 2); r->q_wmask = q;
        if (bad) return -1;
    }
    r->wmask |= wm;
    return 0;
}
// what the coming draw writes (bit i colour slot i, WS_DS): what it said (vkn_rp_draw_cw / vkn_rp_draw_ds), everything bound where it did not
static uint32_t ws_draw_mask(const vkn_rp_rec *r, uint8_t ds_decl, int cw_said, uint32_t cw) {
    uint32_t bound = 0;
    for (uint32_t j = 0; j < r->n && j < VKN_RP_COLORS; j++) if (r->c[j].img) bound |= 1u << j;
    uint32_t m = cw_said ? cw & bound : bound;
    if (r->has_d && r->d.img && ds_decl != 1) m |= WS_DS;
    return m;
}
void vkn_rp_draw_cw(vkn_rp_rec *r, uint32_t mask) {
    if (!r) return;
    r->cw_said = 1; r->cw_next = mask;
    if (g_ws) ST(ws_cw_said, 1);
}
int vkn_rp_store_none_mask(const vkn_rp_rec *r) { return r && r->open ? (int)r->wnone : -1; }
// [5.17 30.11] DM_VK_NATIVE_RODEPTH (vkn_rpass.h): 1 default, 2 count only, 0 off (the game side sets it at install)
static int g_rodepth = 1;
void vkn_rp_rodepth_set(int mode) { g_rodepth = mode < 0 || mode > 2 ? 1 : mode; }
int vkn_rp_rodepth(void) { return g_rodepth; }
int vkn_rp_rodepth_acts(void) { return g_rodepth == 1 && vkn_rp_depth_general(); }
// The tile model bytes of one reopen of the open pass (LOAD + STORE of every attachment over its area): what an end at a read costs.
static uint64_t ro_reopen_bytes(const vkn_rp_rec *r) {
    uint64_t b = 0;
    for (uint32_t i = 0; i < r->info.ncolor && i < VKN_RP_COLORS; i++) if (r->info.color[i]) b += 2 * vkn_mprof_fmt_bytes(r->info.color[i]);
    if (r->info.depth) b += 2 * vkn_mprof_fmt_bytes(r->info.depth);
    return b * r->area.extent.width * r->area.extent.height * (r->info.samples ? (uint64_t)r->info.samples : 1);
}
// [5.8 2.12] DM_VK_NATIVE_FXPASS (vkn_rpass.h): 1 default, 2 count only, 0 off (the game side sets it at install)
static int g_fx = 1;
void vkn_rp_fxpass_set(int mode) { g_fx = mode < 0 || mode > 2 ? 1 : mode; }
int vkn_rp_fxpass(void) { return g_fx; }
int vkn_rp_fxpass_acts(void) { return g_fx == 1 && vkn_rp_depth_general(); }
static void fx_note(vkn_rp_rec *r, int cat) { ST(fx_end[cat][r->ctx & (VKN_RP_FX_CTX - 1)], 1); r->last_fx = (uint8_t)(cat + 1); }
int vkn_rp_last_fx(const vkn_rp_rec *r) { return r ? (int)r->last_fx - 1 : -1; }
// A draw that writes depth / stencil (wb: the aspects, 3 = not known apart) or did not say (wb 3) comes into the open pass after an in-place
// read of its depth: =1 ends the pass first (the subpass that sampled the depth holds no write of it), else counted as left in it. [5.8]
// FXPASS: a writer of no aspect sampled in place in this subpass (a stencil-only writer after depth reads) keeps the pass (=1) / is counted (=2).
// 1 = ended.
static int ro_writer(vkn_rp_rec *r, int loop, uint8_t wb) {
    if (!r->open || !r->rdip) return 0;
    if (g_fx && !(wb & (r->rd_asp ? r->rd_asp : 3))) {   // [5.8] other image subresources (VUID-vkCmdDraw-None-06538 / 06539 are per aspect)
        if (vkn_rp_fxpass_acts()) { ST(fx_kept_ro, 1); ST(fx_kept_bytes, ro_reopen_bytes(r)); return 0; }
        ST(fx_would_ro, 1); ST(fx_would_bytes, ro_reopen_bytes(r));
    }
    if (!vkn_rp_rodepth_acts()) { ST(ro_wr_left, 1); return 0; }
    ST(ro_wr_ends, 1); if (loop) ST(ro_loops, 1);
    fx_note(r, wb == 3 ? VKN_RP_FX_RO_U : (wb & 1) ? VKN_RP_FX_RO_Z : VKN_RP_FX_RO_S);   // [5.8]
    r->fb_end = VKN_RP_FB_RO_WRITE; end_pass(r, VKN_RP_WHY_BARRIER);
    return 1;
}
static int draw_ds(vkn_rp_rec *r, int writes, uint8_t wb) {
    r->last_fx = 0;
    r->ds_next = (uint8_t)(writes ? 2 : 1); r->ds_wb = writes ? wb : 0;
    if (writes && r->fbd_rd) ST(fx_rw[wb == 3 ? 2 : (wb & 1) ? 0 : 1], 1);   // [5.8] the draw samples its pass's depth and writes depth / stencil only / not known apart
    if (!g_rodepth) { if (writes && r->open && r->rdip) ST(ro_wr_left, 1); return 0; }
    ST(ro_decl_w, writes ? 1 : 0); ST(ro_decl_n, writes ? 0 : 1);
    return writes ? ro_writer(r, r->fbd_rd, wb) : 0;
}
int vkn_rp_draw_ds(vkn_rp_rec *r, int writes) { return r ? draw_ds(r, writes, 3) : 0; }
int vkn_rp_draw_dsa(vkn_rp_rec *r, int wz, int ws) { return r ? draw_ds(r, wz || ws, (uint8_t)((wz ? 1 : 0) | (ws ? 2 : 0))) : 0; }
int vkn_rp_inside_rect(vkn_rp_rec *r, vkn_rp_info *info, const VkRect2D *rect) {
    if (!r) return -1;
    const uint8_t decl = r->ds_next; r->ds_next = 0;   // [5.17] what this draw said (vkn_rp_draw_ds)
    const uint8_t wb = decl == 2 ? r->ds_wb : decl ? 0 : 3; r->ds_wb = 0;   // [5.8] the aspects it writes (did not say: any)
    if (!decl && g_rodepth) { ST(ro_undecl, 1); ro_writer(r, 0, 3); }   // [5.17] one that did not say may write the depth sampled in this pass
    const int cws = r->cw_said; r->cw_said = 0;   // [5.3а] what this draw writes (the store rule)
    const uint32_t wm = g_ws ? ws_draw_mask(r, decl, cws, r->cw_next) : 0;
    if (g_ws && !cws) ST(ws_cw_unsaid, 1);
    if (g_ws && ws_write(r, wm)) return -1;   // [5.3а] (a split: before the draw, in the open piece)
    r->q_wmask = wm;   // [5.3а] a begin / grow it opens knows this draw writes wm
    if (!r->open) { r->q_rect = rect; const int bad = begin_pass(r, 0, 0); r->q_rect = NULL; if (bad) { r->q_wmask = 0; return -1; } }
    if (g_plan && touch(r, rect)) { r->q_wmask = 0; return -1; }
    r->q_wmask = 0; r->wmask |= wm;
    if (r->sa_on) { ST(sa_draws, 1); if (!rect) ST(sa_draw_norect, 1); }   // [4.1 29.11]
    vkn_mprof_draw(r->ctx);   // [2.8]
    ST(draws_inside, 1); r->pdraws++;   // [4.4]
    r->pw_col = 1;   // [ghost2] this draw writes the colour targets (vkn_rp_note_depth_write: the depth)
    if (!r->fbd_rd) { r->pdr = 1; if (!decl) r->pdu = 1; }   // [ghost5] (a reader of the depth is not one that could have written it: a draw that samples and writes the same depth is a loop on the Switch too); [5.17] pdu: one that did not say
    else { r->rdip = 1; r->rd_asp |= r->fbd_asp ? r->fbd_asp : 3; }   // [5.17] this draw samples the depth of its pass (the pass had not written it, or the read ended the pass first: in place now); [5.8] which aspects
    if (decl == 2 && g_rodepth) { r->pw_dep = 1; r->pw_z |= wb & 1; r->pw_s |= (uint8_t)(wb >> 1 & 1); }   // [5.17] (the draw path also says so after the draw: vkn_rp_note_depth_write); [5.8]
    r->fbd_rd = 0; r->fbd_asp = 0;
    if (r->log_i >= 0 && (uint32_t)r->log_i < LOG_MAX) g_log[r->log_i].draws++;
    if (info) *info = r->info;
    return 0;
}
int vkn_rp_inside(vkn_rp_rec *r, vkn_rp_info *info) { return vkn_rp_inside_rect(r, info, NULL); }
// [ghost2 27.11] DM_VK_NATIVE_FBBREAK (vkn_rp_fbbreak_set; 1 default): a draw about to sample (or bind as a storage image) a target of the
// pass it draws into sees what the earlier draws / clears of that pass wrote, as on the Switch and the old path (xbg_game.cpp
// prepare_read: a sampled attachment of the open pass ends the pass + full barrier; a depth attachment the pass has neither cleared
// nor written is read in place - memory holds it as of the begin). Here: the pass ends (its writes stored, the end dependency orders
// them before the next pass's reads) only when it wrote that very target; a remembered clear of it runs first. The next draw reopens
// the same set with LOAD. 0 = nothing (fast36: the read saw the target as of the pass begin - on a tiler, the PREVIOUS frame's texels).
static int g_fbbreak = 1;
// [ghost5 28.11] DM_VK_NATIVE_FBDEPTH (vkn_rp_fbdepth_set; 1 default, only with FBBREAK=1): a draw that samples the DEPTH target of its own open
// pass that the pass has not written ("in place": the depth attachment is in an attachment layout while it is sampled - Vulkan calls the
// read undefined) ends the pass first when the pass holds a draw that does not read that depth (one whose depth write could have gone
// unnoticed); the draw reopens the same set with LOAD, so it reads what memory holds. A run of readers costs one end. 0 = read in place (fast38).
static int g_fbdepth = 1;
void vkn_rp_fbdepth_set(int on) { g_fbdepth = on ? 1 : 0; }
int vkn_rp_fbdepth(void) { return g_fbdepth; }
void vkn_rp_fbbreak_set(int on) { g_fbbreak = on ? 1 : 0; }
int vkn_rp_fbbreak(void) { return g_fbbreak; }
void vkn_rp_note_depth_write(vkn_rp_rec *r) { vkn_rp_note_ds_write(r, 1, 1); }
void vkn_rp_note_ds_write(vkn_rp_rec *r, int wz, int ws) {   // [5.8] by aspect (vkn_rp_note_depth_write: both)
    if (!r || !r->open || (!wz && !ws)) return;
    r->pw_dep = 1; r->pw_z |= (uint8_t)(wz != 0); r->pw_s |= (uint8_t)(ws != 0);
    if (r->wnone & WS_DS) ST(ws_late, 1);   // [5.3а] a write after the draw said "neither" (the draw path says both from one state word: never)
    r->wmask |= WS_DS;
}
int vkn_rp_feedback(vkn_rp_rec *r, const vkn_img *im) { return vkn_rp_feedback_asp(r, im, 0); }
int vkn_rp_feedback_asp(vkn_rp_rec *r, const vkn_img *im, int asp) {
    if (!r || !im || !r->cb) return 0;
    int t = 0, j = -1;
    for (uint32_t i = 0; i < r->n; i++) if (r->c[i].img == im) { t = 1; j = (int)i; }
    if (!t && r->has_d && r->d.img == im) { t = 2; j = DI; }
    if (!t) return 0;
    ST(fb_reads, 1); r->last_fx = 0;
    const uint8_t a = (uint8_t)(asp & 3 ? asp & 3 : 3);   // [5.8] the aspects the read samples (0: not known - both)
    if (t == 2) { r->fbd_rd = 1; r->fbd_asp |= a; }   // [ghost5] (the coming vkn_rp_inside* clears it)
    if (!r->open) {   // a remembered clear of it would be folded into the begin: the read would miss it
        const int pend = j == DI ? (r->pend[DI] || r->pend_s) : r->pend[j];
        if (!pend) return 0;
        if (!g_fbbreak) return 0;
        ST(fb_breaks, 1); flush_pending(r); return 1;
    }
    int written = t == 1 ? r->pw_col : r->pw_dep;
    if (t == 2 && written && g_fx && !(a & ((r->pw_z ? 1 : 0) | (r->pw_s ? 2 : 0)))) {   // [5.8] the pass wrote only the other aspect (a stencil write, a depth read)
        if (vkn_rp_fxpass_acts()) { ST(fx_kept_fb, 1); ST(fx_kept_bytes, ro_reopen_bytes(r)); written = 0; }   // (memory holds the sampled aspect as of the begin)
        else { ST(fx_would_fb, 1); ST(fx_would_bytes, ro_reopen_bytes(r)); }
    }
    if (!written) {   // (the pass did not write it: memory = the begin)
        if (t == 2 && g_fbbreak && g_fbdepth && r->pdr) {   // [ghost5] DM_VK_NATIVE_FBDEPTH
            // [5.17] DM_VK_NATIVE_RODEPTH: every non-reader of this pass said it writes neither depth nor stencil (pdu 0) - nothing wrote it
            if (!r->pdu && vkn_rp_rodepth_acts()) { ST(ro_kept, 1); ST(ro_saved_bytes, ro_reopen_bytes(r)); ST(fb_in_place, 1); r->pdr = 0; return 0; }   // (pdr 0: as after the reopen it saved - the next reader of the run is no end either)
            if (!r->pdu && g_rodepth == 2) { ST(ro_would, 1); ST(ro_would_bytes, ro_reopen_bytes(r)); }
            ST(fb_dep_breaks, 1); fx_note(r, VKN_RP_FX_INPLACE); r->fb_end = VKN_RP_FB_DEPTH_IN_PLACE; end_pass(r, VKN_RP_WHY_BARRIER); return 1;
        }
        ST(fb_in_place, 1); return 0;
    }
    if (!g_fbbreak) { ST(fb_stale, 1); return 0; }
    ST(fb_breaks, 1);
    fx_note(r, t == 1 ? VKN_RP_FX_COL : !(a & 1) ? VKN_RP_FX_S : r->pw_z ? VKN_RP_FX_Z_Z : VKN_RP_FX_Z_S);   // [5.8]
    r->fb_end = t == 1 ? VKN_RP_FB_COLOUR : VKN_RP_FB_DEPTH_WRITTEN;   // [5.3в]
    end_pass(r, VKN_RP_WHY_BARRIER);
    return 1;
}
void vkn_rp_outside_why(vkn_rp_rec *r, int why) {
    if (!r || !r->cb) return;
    r->work++;   // [4.4]
    r->fbd_rd = 0; r->fbd_asp = 0;   // [ghost5]; [5.8]
    r->ds_next = 0; r->ds_wb = 0;  // [5.17]; [5.8]
    if (why < 0 || why >= VKN_RP_WHY_N) why = VKN_RP_WHY_OTHER;
    if (r->open) { end_pass(r, why); ST(outside_ends, 1); }
    if (any_pending(r)) { ST(clears_flushed_outside, 1); flush_pending(r); }
}
void vkn_rp_outside(vkn_rp_rec *r) { vkn_rp_outside_why(r, VKN_RP_WHY_OTHER); }
// [4.4 29.11] a dependency held until the open pass ends (vkn_rpass.h)
int vkn_rp_hold(vkn_rp_rec *r, void (*fn)(VkCommandBuffer cb, void *u), void *u) {
    if (!r || !r->cb || !r->open || !fn || r->hold_fn) { ST(holds_refused, 1); return 0; }
    r->hold_fn = fn; r->hold_u = u; ST(holds, 1);
    return 1;
}
int vkn_rp_held(const vkn_rp_rec *r) { return r && r->hold_fn != NULL; }
uint64_t vkn_rp_work(const vkn_rp_rec *r) { return r ? r->work : 0; }
// [5.3в 30.11] (the header)
int vkn_rp_note_no_ds_write(vkn_rp_rec *r) {
    if (!r || !r->open || r->pdraws != 1 || r->pw_dep) return 0;
    const int was = r->pdr; r->pdr = 0; r->pdu = 0;   // [5.17] (proven: no unknown draw either)
    return was;
}
int vkn_rp_last_end(const vkn_rp_rec *r, int *fb) {
    if (fb) *fb = r ? r->last_fb : 0;
    return r ? (int)r->last_why : VKN_RP_WHY_N;
}
uint32_t vkn_rp_pass_draws(const vkn_rp_rec *r) { return r && r->open ? r->pdraws : 0; }
// [4.3 28.11] a compute dispatch in place of a one-draw full-target pass (the header)
int vkn_rp_cur(const vkn_rp_rec *r, uint32_t *ncolor, vkn_rp_att *color, vkn_rp_att *depth, int *has_depth) {
    if (!r) return -1;
    if (ncolor) *ncolor = r->n;
    if (color) memcpy(color, r->c, sizeof r->c);
    if (depth) *depth = r->d;
    if (has_depth) *has_depth = r->has_d && r->d.img != NULL;
    return 0;
}
int vkn_rp_replace_begin(vkn_rp_rec *r, uint32_t idx) {
    if (!r || !r->cb || idx >= r->n || idx >= VKN_RP_COLORS || !r->c[idx].img) return -1;
    if (r->open) { end_pass(r, VKN_RP_WHY_OTHER); ST(outside_ends, 1); }
    if (r->pend[idx] && r->pfull[idx]) { r->pend[idx] = 0; ST(clears_dropped_replace, 1); }
    if (any_pending(r)) { ST(clears_flushed_outside, 1); flush_pending(r); }
    return 0;
}
void vkn_rp_replace_end(vkn_rp_rec *r, uint32_t idx) {
    if (!r || !r->cb || idx >= r->n || idx >= VKN_RP_COLORS || !r->c[idx].img) return;
    vkn_img *im = r->c[idx].img;
    if (!__atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED)) __atomic_store_n(&im->gpu_written, 1, __ATOMIC_RELAXED);
    vkn_img_stamp_by(im, (int)r->ctx, VKN_WK_STORAGE_DISPATCH);
    if (g_written_hook) g_written_hook(r->cb, r->ctx, &im, 1);
}

void vkn_rp_caps(void) {
    const vkn_dev *d = vkn_device();
    vkn_logf("rpass: render pass objects + framebuffers (Vulkan 1.0 core) on every GPU; dynamic rendering not used (not enabled on the device, not in the "
             "trampoline list; stock Adreno 6xx / older Mali lack it)%s; resting layouts: storage GENERAL, depth %s (DM_VK_NATIVE_DEPTH_GENERAL=%d), sampled colour SHADER_READ_ONLY_OPTIMAL",
             d && d->props.apiVersion >= VK_MAKE_VERSION(1, 3, 0) ? " - this device reports Vulkan 1.3 (dynamic rendering in core)" : "",
             vkn_rp_depth_general() ? "GENERAL" : "SHADER_READ_ONLY_OPTIMAL", vkn_rp_depth_general());
}
void vkn_rp_stats_get(vkn_rp_stats *s) { memcpy(s, &g_st, sizeof *s); }

// ---- [3.3 26.11] the warm-up (dm/host/hle_etr_vkn_warm.c): what a pass of the cache is, and a pass of the same formats ----
int vkn_rp_desc(VkRenderPass rp, vkn_rp_info *o) {
    memset(o, 0, sizeof *o);
    if (!rp) return -1;
    int rc = -1;
    pthread_mutex_lock(&g_rp_mu);
    for (uint32_t i = 0; i < g_nrp && rc; i++) {
        if (g_rp[i].rp != rp) continue;
        const rp_key *k = &g_rp[i].k;
        o->rp = rp; o->ncolor = k->ncolor; o->samples = (VkSampleCountFlagBits)k->samples;
        for (uint32_t c = 0; c < k->ncolor && c < VKN_RP_COLORS; c++) o->color[c] = (VkFormat)k->fmt[c];
        o->depth = k->has_depth ? (VkFormat)k->fmt[DI] : VK_FORMAT_UNDEFINED;
        rc = 0;
    }
    pthread_mutex_unlock(&g_rp_mu);
    return rc;
}
// Pipelines need a compatible pass only (same formats / samples per slot; load ops and layouts do not count): an existing pass of the
// same formats, else one made by rp_get (LOAD, the attachment layouts) - the same dependencies as every pass of this file.
VkRenderPass vkn_rp_compatible(const vkn_rp_info *in) {
    if (!in || in->ncolor > VKN_RP_COLORS) return VK_NULL_HANDLE;
    rp_key k; memset(&k, 0, sizeof k);
    k.ncolor = (uint8_t)in->ncolor; k.samples = (uint8_t)(in->samples ? in->samples : VK_SAMPLE_COUNT_1_BIT);
    for (uint32_t c = 0; c < in->ncolor; c++) if (in->color[c]) { k.fmt[c] = (uint32_t)in->color[c]; k.rest[c] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; }
    if (in->depth) {
        const int dg = vkn_rp_depth_general();
        k.has_depth = 1; k.dgen = (uint8_t)dg; k.fmt[DI] = (uint32_t)in->depth;
        k.rest[DI] = dg ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    if (!k.ncolor && !k.has_depth) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_rp_mu);
    for (uint32_t i = 0; i < g_nrp; i++) {
        const rp_key *e = &g_rp[i].k;
        if (e->ncolor != k.ncolor || e->has_depth != k.has_depth || e->samples != k.samples || memcmp(e->fmt, k.fmt, sizeof k.fmt)) continue;
        const VkRenderPass r = g_rp[i].rp; pthread_mutex_unlock(&g_rp_mu); return r;
    }
    pthread_mutex_unlock(&g_rp_mu);
    return rp_get(&k);
}
#endif
