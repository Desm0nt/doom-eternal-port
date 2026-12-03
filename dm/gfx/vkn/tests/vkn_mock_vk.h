// [DOS2] VK-NATIVE stage 2 host test: the mock of everything dm/gfx/vkn/*.c reaches outside itself (included ONCE, by
// [ETERNAL] Copied from dos2-port wt-vk (branch dos2-vk, 65843fe3) dm/gfx/vulkan/engine/tests/vkn_mock_vk.h; changes: the include path of
// xbg_game.h and the shader-loader section behind VKN_MOCK_SHLIB (DOS2-only types). dm/gfx/vkn/tests/vkn_sync_dos2.sh shows the diff.
// vkn_stage2_test.c). See that file's header for the build line.
//   - the Vulkan entry points the five vkn files call: fake non-null handles from one registry (kind, live, the create info copied),
//     counters of creates / destroys per kind, double / foreign destroys counted as mock errors; vkMapMemory hands out calloc'ed
//     memory of host-visible types; memory requirements echo the buffer size; format properties configurable (BC sampled or not,
//     3-component formats, D24 attachments, 3-component vertex formats); command buffers record barriers, buffer -> image copies
//     (with a pointer to the staged bytes) and image copies into logs the test reads; vkQueueSubmit checks the queue lock;
//   - the front end's doors: dm_vk_handles (a device can be switched off), dm_present_queue_lock / unlock (depth counted);
//   - the shader loader mode 1 uses (vkn_shlib.h, the backend's shader library: vkn_shlib_on = 1, vkn_shlib_shader = synthetic bundles
//     registered by the test with an optional gate that holds the worker inside the call, the alpha / retype variant getters logged
//     with their thread) and the pure helpers (xbg_game_internal.h / xbg_vulkan.h): xbg_shader_program_key (the key is the first 16
//     characters of the control section; '!' = no key), xbg_support_defaults.
// Stage 3 additions (used by vkn_stage3_test.c; stage 2 does not turn them on):
//   - one ordered command log of every vkCmd* call, command buffer begin / end, submit and the presenter's doors (mk_ev: call + the key
//     arguments, the queue-lock depth at the call), with the command buffer of each entry;
//   - fences signal at the submit (default) or, with mk_fence_hold, stay pending until a wait (the GPU finishes, in queue order, when
//     somebody waits; mk_fence_stuck: a wait times out); a command buffer is "in flight" while its submission's fence is pending, and
//     destroying an object a pending submission uses, or resetting / re-beginning a pending buffer, is a mock error;
//   - descriptor pools / sets with their writes, query pools with timestamps, failure injection for begin / end / submit / set allocation;
//   - mk_validate_on: a validator replays each command buffer's log at its submit, in submission order (= GPU order): per-image layout
//     tracking (every image starts UNDEFINED), render pass begin / end pairing, commands legal inside / outside a pass, attachment and
//     descriptor layouts, feedback (an image sampled while it is an attachment of the pass), pipeline / pass compatibility, set /
//     pipeline layout match, dynamic offset count and range, bound vertex / index buffers, viewport / scissor inside the render area;
//   - [stage 5.1 A5] mk_depth_on: a depth CONTENT model of D16 images executed by that replay (clears, load ops, clear rectangles,
//     copies, image -> buffer copies, draws with a content-derived z and rectangle: see "the depth content model" below).
//   - [stage 5.5] mk_jr_on: a canonical journal of every submission (the recording thread's test, vkn_stage3_test.c test_rt): one hash
//     per submitted command buffer over its commands in order, with the vertex / index buffer binds replaced by the BYTES each draw
//     reads (hashed when the draw is recorded: where an arena block lies and how the draw-cost folds split offsets between bind and draw
//     may differ between the modes, what the GPU reads may not); timestamps left out; the log restarts after a submission when nothing
//     records (long runs).
// [ETERNAL pool] package 1.3 (vkn_pool_test.c): memory types configurable (mk_mem_n / mk_mem_fl, default the three of DOS2), host-visible
// memory page aligned (mmap: pools are mprotected by the dirty tracker), vkFlushMappedMemoryRanges / vkInvalidateMappedMemoryRanges
// counted, vkCmdFillBuffer logged, and with mk_exec_xfer the transfers of a submitted command buffer executed on the CPU copies of the
// buffers (buffer copies, fills) - mk_gpu_stale makes the "GPU" read zeros instead (a type the GPU does not see coherently).
#ifndef VKN_MOCK_VK_H
#define VKN_MOCK_VK_H
#include <sys/mman.h>
#include <sys/syscall.h>   // [3.4] memfd_create (mk_fd_ext)
#include <unistd.h>
#include <time.h>     // [ETERNAL pres] nanosleep (a wait behind a blocked queue)
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#ifdef VKN_MOCK_SHLIB   // [ETERNAL] the shader loader door of DOS2 mode 1 (its types are in DOS2's xbg_game.h); Eternal's tests leave it out
#include "../../vulkan/engine/xbg_game.h"
#endif

// ---------------------------------------------------------------- registry
enum { MK_BUFFER, MK_MEMORY, MK_IMAGE, MK_VIEW, MK_SAMPLER, MK_DSL, MK_PL, MK_RP, MK_FB, MK_PIPE, MK_PCACHE, MK_POOL, MK_CB, MK_FENCE,
       MK_DPOOL, MK_DSET, MK_QPOOL, MK_SMOD, MK_EVENT, MK_KINDS };   // [ETERNAL 2.13] MK_EVENT
static const char *const mk_kind_name[MK_KINDS] = {"buffer", "memory", "image", "view", "sampler", "set layout", "pipeline layout", "render pass",
                                                   "framebuffer", "pipeline", "pipeline cache", "command pool", "command buffer", "fence",
                                                   "descriptor pool", "descriptor set", "query pool", "shader module", "event"};
#define MK_U __attribute__((unused))
typedef struct mk_dw {   // one written descriptor (stage 3)
    uint32_t binding, elem; VkDescriptorType type;
    VkImageView view; VkSampler smp; VkImageLayout layout;
    VkBuffer buf; VkDeviceSize off, range;
    uint64_t bser;   // [ETERNAL 5.4д] the buffer object's serial at the write (its handle may name a newer object: mk_buf_reuse)
} mk_dw;
enum { MK_DW_MAX = 128 };
enum { MK_MAX_OBJ = 1 << 16 };
#define MK_BASE 0x7a0000000ull
#define MK_STEP 0x10ull

typedef struct mk_rp {   // a render pass create info, deep
    uint32_t natt; VkAttachmentDescription att[12];
    uint32_t ncolor; VkAttachmentReference color[8]; int has_depth; VkAttachmentReference depth;   // the subpass a validator looks at (subpass 0 of the object)
    // [P10] every subpass (a one-subpass pass: sub[0] = the fields above)
    uint32_t nsub; struct { uint32_t ncolor; VkAttachmentReference color[8]; int has_depth; VkAttachmentReference depth; uint32_t ninput; VkAttachmentReference input[16]; } sub[6];
    uint32_t ndep; VkSubpassDependency dep[4];
} mk_rp;
typedef struct mk_gp {   // a graphics pipeline create info, deep
    uint32_t nst; VkShaderStageFlagBits stage[2]; VkShaderModule module[2]; char entry[2][8];
    uint32_t nbind; VkVertexInputBindingDescription bind[8]; uint32_t nattr; VkVertexInputAttributeDescription attr[32];
    VkPrimitiveTopology topo; VkBool32 restart;
    uint32_t nvp, nsc;
    VkPipelineRasterizationStateCreateInfo rs; VkSampleCountFlagBits samples;
    int has_ds; VkPipelineDepthStencilStateCreateInfo ds;
    uint32_t natt; VkPipelineColorBlendAttachmentState att[8];
    uint32_t ndyn; VkDynamicState dyn[8];
    VkPipelineLayout layout; VkRenderPass pass; uint32_t subpass; VkPipelineCache cache;
    uint64_t pc_hash;   // [ETERNAL 3.3] the pipeline's content as a driver would see it (modules by code, pass formats; no handles)
} mk_gp;
typedef struct mk_obj {
    int kind, live;
    uint64_t kser;                             // [rt P6] the object's number among the objects of its kind (the journal names objects by it)
    uint64_t size; uint32_t mem_type, usage;   // buffer: size, usage; memory: size, type
    void *cpu;                                 // memory: host backing (host-visible types); buffer: the bound memory's backing
    uint64_t bound;                            // buffer / image: memory handle bound
    int mapped;
    VkImageCreateInfo ici; VkImageViewCreateInfo vci; VkSamplerCreateInfo sci; VkSamplerReductionMode sred;
    uint32_t nb; VkDescriptorSetLayoutBinding b[64];              // set layout
    uint32_t nset; VkDescriptorSetLayout set0, setl[4];           // pipeline layout ([ETERNAL 2.3] setl: sets 0..3)
    mk_rp rp;
    VkRenderPass fb_pass; uint32_t fb_n, fb_w, fb_h, fb_layers; VkImageView fb_view[12];
    int compute; mk_gp gp; VkShaderModule cs_module; VkPipelineLayout cs_layout; uint32_t cs_spec0, cs_spec1;   // [ETERNAL 4.3] cs_spec0: the first specialization word; [bcx 3.12] cs_spec1 the second
    int cb_state; uint32_t pool_family;                           // command buffer: 0 initial, 1 recording, 2 executable
    int signaled;                                                 // fence
    // stage 3
    VkImageLayout gpu_layout;                                     // image: layout as the GPU executes the submissions (validator)
    uint64_t ev_first; int began;                                 // command buffer: log sequence number of its last begin
    uint64_t inh_rp; uint32_t inh_sub, inh_flags; int inh;        // [P10 fix 3] command buffer: the begin's flags and inheritance (render pass, subpass)
    uint64_t pend_seq;                                            // command buffer / fence: submission sequence while in flight (0 = not)
    uint64_t wait_ev; int ev_defer;                               // [ETERNAL pres] command buffer: the event its vkCmdWaitEvents waits on; event: set when the queue moves on
    uint64_t *uses; uint32_t nuses, capuses;                      // command buffer: objects its last submitted recording uses
    uint32_t max_sets, nsets;                                     // descriptor pool
    VkDescriptorSetLayout set_layout; uint64_t dpool; mk_dw *dw; uint32_t ndw;   // descriptor set
    uint64_t *qv;                                                 // query pool: values ([2.8] calloc'ed, queryCount of them: route B's profiler pool holds thousands)
    uint64_t code_hash;                                           // [2.11] shader module: FNV-1a of its words (mk_cs_exec knows some modules by it)
    int pcvar; uint32_t npcr; VkPushConstantRange pcr[4];         // [ETERNAL 3.7] module: declares a PushConstant variable; pipeline layout: its ranges
    uint32_t nbind, bind_idx; uint64_t bind_off; int exportable;  // [2.11] memory: buffers bound so far, allocated exportable; buffer: its order among them, offset
    // [stage 4: queries] occlusion pools: samples and state per query (0 undefined, 1 reset, 2 active, 3 available)
    int qocclusion; uint32_t *qocc; uint8_t *qst;
    uint32_t qnstat; uint64_t *qsv;                               // [ETERNAL 5.20 V0] pipeline statistics pools: values (qnstat a query, bit order), states in qst
    uint16_t *dpx;                                                // [stage 5.1 A5] D16 image: the depth model's texels (mk_depth_on)
    uint64_t mmap_len;                                            // [ETERNAL pool] memory: cpu is an mmap of this length
    int placed;                                                   // [pool fix 2] memory: cpu was moved to a placed address (vkMapMemory2KHR)
    int xfd1;                                                     // [3.4] memory: exportable with mk_fd_ext: cpu maps this memfd (fd + 1; 0 = none)
    uint8_t *ipx; uint64_t ipx_n;                                 // [ETERNAL 2.12] image: its texels (mk_img_on), layer-major, levels inside, tight block rows
} mk_obj;

static pthread_mutex_t mk_mu = PTHREAD_MUTEX_INITIALIZER;
static mk_obj *mk_obj_tab[MK_MAX_OBJ]; static uint32_t mk_nobj;
static uint64_t mk_created[MK_KINDS], mk_destroyed[MK_KINDS];
// [ETERNAL 5.4д 2.12] mk_buf_reuse = 1: vkCreateBuffer hands out the handle of the buffer destroyed last (Turnip: a VkBuffer is the address of
// the driver's object, and a freed one's address comes back for the next). A descriptor written before names the OLD object: the validator
// says so at the use (mk_dw.bser) - fast63 lost the two-phase pre-pass's phase 2 that way (vkn_hiz.c set_of cached by the handle).
static int mk_buf_reuse MK_U; static uint64_t mk_dead_buf;
static int mk_errors;
static void mk_err(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("MOCK ERROR: "); vprintf(fmt, ap); printf("\n"); va_end(ap);
    __atomic_add_fetch(&mk_errors, 1, __ATOMIC_RELAXED);
}
static uint64_t mk_new(int kind, mk_obj **out) {   // under mk_mu
    if (mk_nobj >= MK_MAX_OBJ) { mk_err("registry full"); *out = NULL; return 0; }
    mk_obj *o = (mk_obj *)calloc(1, sizeof *o);
    o->kind = kind; o->live = 1; o->kser = mk_created[kind];
    mk_obj_tab[mk_nobj] = o; mk_created[kind]++;
    *out = o;
    return MK_BASE + MK_STEP * mk_nobj++;
}
static mk_obj *mk_find(uint64_t h, int kind) {   // under mk_mu; NULL for a handle that is not a live object of this kind
    if (h < MK_BASE || (h - MK_BASE) % MK_STEP) return NULL;
    const uint64_t i = (h - MK_BASE) / MK_STEP;
    if (i >= mk_nobj) return NULL;
    mk_obj *o = mk_obj_tab[i];
    return o->kind == kind && o->live ? o : NULL;
}
static mk_obj *mk_any(uint64_t h) {   // under mk_mu; dead ones too
    if (h < MK_BASE || (h - MK_BASE) % MK_STEP) return NULL;
    const uint64_t i = (h - MK_BASE) / MK_STEP;
    return i < mk_nobj ? mk_obj_tab[i] : NULL;
}
// ---------------------------------------------------------------- stage 3: the command log
enum { MK_E_BEGIN_CB = 1, MK_E_END_CB, MK_E_SUBMIT, MK_E_PRESENT, MK_E_PRESENT_WAIT, MK_E_BARRIER, MK_E_COPY_BUF_IMG, MK_E_COPY_IMG, MK_E_BLIT_IMG,
       MK_E_CLEAR_COLOR_IMG, MK_E_CLEAR_DS_IMG, MK_E_BEGIN_RP, MK_E_END_RP, MK_E_CLEAR_ATT, MK_E_BIND_PIPE, MK_E_BIND_SETS, MK_E_BIND_VB,
       MK_E_BIND_IB, MK_E_VIEWPORT, MK_E_SCISSOR, MK_E_DRAW, MK_E_DRAW_IDX, MK_E_DISPATCH, MK_E_RESET_QP, MK_E_TIMESTAMP, MK_E_WAIT,
       MK_E_BEGIN_Q, MK_E_END_Q, MK_E_COPY_Q, MK_E_BEGIN_COND, MK_E_END_COND,   // [stage 4: queries]
       MK_E_COPY_BUF, MK_E_PUSH,                                                 // [stage 4: GPU BC route] buffer copies, push constants
       MK_E_COPY_IMG_BUF,                                                        // [stage 5.1 A5] image -> buffer copies (logged with mk_depth_on only)
       MK_E_NEXT_SUBPASS, MK_E_EXECUTE,                                          // [P10] a[0] of EXECUTE: one secondary buffer (an entry each)
       MK_E_FILL_BUF,                                                            // [ETERNAL pool] a[0] buffer, off[0] offset, off[1] size, u[0] word
       MK_E_SET_EVENT,                                                           // [ETERNAL 2.13] a[0] event, u[0] stage mask
       MK_E_WAIT_EVENT,                                                          // [ETERNAL pres] a[0] event, u[0] src stages, u[1] dst stages, u[2] src access
       MK_E_N };
static const char *const mk_ev_name[MK_E_N] MK_U = {"?", "begin", "end", "submit", "present", "present-wait", "barrier", "copy-buf-img", "copy-img",
    "blit", "clear-color-img", "clear-ds-img", "begin-rp", "end-rp", "clear-att", "bind-pipe", "bind-sets", "bind-vb", "bind-ib", "viewport",
    "scissor", "draw", "draw-idx", "dispatch", "reset-qp", "timestamp", "fence-wait",
    "begin-query", "end-query", "copy-query", "begin-cond", "end-cond",   // [stage 4: queries]
    "copy-buf", "push",                                                  // [stage 4: GPU BC route]
    "copy-img-buf",                                                      // [stage 5.1 A5]
    "next-subpass", "execute",                                           // [P10]
    "fill-buf",                                                          // [ETERNAL pool]
    "set-event",                                                         // [ETERNAL 2.13]
    "wait-event"};                                                       // [ETERNAL pres]
typedef struct mk_ev {
    int op; VkCommandBuffer cb; uint64_t seq;
    uint64_t a[4];                 // handles (image / buffer / pipeline / set / pass / framebuffer / fence), by op
    uint32_t u[8];                 // small integers, by op
    int qlock;                     // queue-lock depth at the call
    VkImageLayout l0, l1;          // barrier old / new; copy / blit source / destination; clear-image layout
    VkImageSubresourceRange r;     // barrier / clear-image range
    VkRect2D rect; VkViewport vp;  // render area / scissor; viewport
    uint32_t n;                    // count of the arrays below in use
    VkClearValue cv[12];           // begin-rp clear values; clear-image value (cv[0])
    VkClearAttachment ca[4]; VkClearRect cr[2];
    uint32_t dyn[16];              // bind-sets dynamic offsets
    VkDeviceSize off[4];           // bind-vb offsets, bind-ib offset
    VkImageCopy ic[4]; VkImageBlit ib[4]; VkFilter filter;
    uint64_t jh;                   // [stage 5.5] draws with mk_jr_on: the hash of the bytes the draw reads (indices, vertex streams)
    VkBufferImageCopy bic[4];      // [ETERNAL 2.12] buffer <-> image copies: the first 4 regions (the image content model, mk_img_on)
    uint32_t pcx[16];              // [ETERNAL 2.12] push constants: the first 64 bytes (mk_cs_user)
} mk_ev;
static int mk_jr_on;   // [stage 5.5]
static int mk_jr_recording(void);
static uint64_t mk_jr_draw(VkCommandBuffer cb, const mk_ev *e, int indexed);
enum { MK_EVS = 1 << 15 };   // ([P10 merge] the main process never restarts its log: test_p10 + the frame / fsr / shadow blocks together passed 16384)
static mk_ev *mk_evs; static uint64_t mk_seq, mk_ev_base;   // entries [mk_ev_base, mk_seq) are in mk_evs[seq - mk_ev_base]
static int mk_validate_on, mk_val_errors, mk_fence_hold, mk_fence_stuck;
static uint64_t mk_sub_seq;                                    // submissions so far
static int mk_fail_begin, mk_fail_end, mk_fail_submit, mk_fail_dset, mk_fail_cpool;   // the next N calls fail
// [ETERNAL 5.5f 2.12] mk_fail_submit_r: the VkResult of a failing vkQueueSubmit (0 = VK_ERROR_DEVICE_LOST, as before); mk_fence_lost: a wait on a
// pending fence returns VK_ERROR_DEVICE_LOST (the GPU is reset: everything finishes); mk_park_wait 1: the next vkWaitForFences with a timeout on a
// pending fence parks inside the call (mk_park_wait = 2) until the test sets 0 (a waiter that stays in the driver); mk_qlock_mu: a real mutex
// behind dm_present_queue_lock (the presenter's render_mutex) - all read under mk_mu
static int mk_fail_submit_r MK_U, mk_fence_lost MK_U, mk_park_wait MK_U; static pthread_mutex_t *mk_qlock_mu MK_U;
static uint64_t mk_ts_clock;
static mk_ev *mk_log(VkCommandBuffer cb, int op) {   // under mk_mu; never NULL
    static mk_ev spare;
    if (!mk_evs) mk_evs = (mk_ev *)calloc(MK_EVS, sizeof *mk_evs);
    if (mk_seq - mk_ev_base >= MK_EVS) { mk_err("command log full (%llu entries)", (unsigned long long)(mk_seq - mk_ev_base)); memset(&spare, 0, sizeof spare); return &spare; }
    mk_ev *e = &mk_evs[mk_seq - mk_ev_base]; memset(e, 0, sizeof *e);
    e->op = op; e->cb = cb; e->seq = mk_seq++; e->qlock = -1;
    return e;
}
static mk_ev *mk_ev_at(uint64_t seq) { return seq >= mk_ev_base && seq < mk_seq ? &mk_evs[seq - mk_ev_base] : NULL; }
static int mk_inflight_uses(uint64_t h);
static void mk_del(uint64_t h, int kind) {
    if (!h) return;   // destroying VK_NULL_HANDLE is legal
    pthread_mutex_lock(&mk_mu);
    mk_obj *o = mk_find(h, kind);
    if (o && kind != MK_MEMORY && kind != MK_CB && kind != MK_FENCE && kind != MK_POOL && mk_inflight_uses(h))
        mk_err("destroy of %s %#llx while a pending submission uses it", mk_kind_name[kind], (unsigned long long)h);
    if (!o) mk_err("destroy of %s %#llx that is not a live %s", mk_kind_name[kind], (unsigned long long)h, mk_kind_name[kind]);
    else {
        o->live = 0; mk_destroyed[kind]++; if (kind == MK_BUFFER) mk_dead_buf = h;   // [5.4д] (mk_buf_reuse)
        if (kind == MK_MEMORY) { if (o->mmap_len) munmap(o->cpu, (size_t)o->mmap_len); else free(o->cpu); o->cpu = NULL; if (o->xfd1) close(o->xfd1 - 1); o->xfd1 = 0; }
        if (kind == MK_IMAGE) { free(o->dpx); o->dpx = NULL; free(o->ipx); o->ipx = NULL; }   // [stage 5.1 A5]; [ETERNAL 2.12] ipx
        if (kind == MK_QPOOL) { free(o->qv); o->qv = NULL; free(o->qocc); o->qocc = NULL; free(o->qst); o->qst = NULL; free(o->qsv); o->qsv = NULL; }   // [2.8] [5.20 V0]
        if (kind == MK_DPOOL)   // its sets die with it
            for (uint32_t i = 0; i < mk_nobj; i++) { mk_obj *s = mk_obj_tab[i]; if (s->kind == MK_DSET && s->live && s->dpool == h) { s->live = 0; mk_destroyed[MK_DSET]++; } }
    }
    pthread_mutex_unlock(&mk_mu);
}
// public helpers for the test
static mk_obj *mk_obj_of(uint64_t h) { pthread_mutex_lock(&mk_mu); mk_obj *o = mk_any(h); pthread_mutex_unlock(&mk_mu); return o; }
static MK_U int mk_is_live(uint64_t h, int kind) { pthread_mutex_lock(&mk_mu); const int r = mk_find(h, kind) != NULL; pthread_mutex_unlock(&mk_mu); return r; }
static uint64_t mk_live(int kind) { return mk_created[kind] - mk_destroyed[kind]; }
static MK_U uint64_t mk_last(int kind) {   // the newest object of a kind (0 = none)
    pthread_mutex_lock(&mk_mu); uint64_t h = 0;
    for (uint32_t i = mk_nobj; i-- > 0;) if (mk_obj_tab[i]->kind == kind) { h = MK_BASE + MK_STEP * i; break; }
    pthread_mutex_unlock(&mk_mu); return h;
}
// The live views of an image, in creation order (up to n).
static MK_U uint32_t mk_views_of(VkImage img, VkImageView *out, uint32_t n) {
    uint32_t k = 0; pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < mk_nobj; i++) { mk_obj *o = mk_obj_tab[i]; if (o->kind == MK_VIEW && o->live && o->vci.image == img && k < n) out[k++] = (VkImageView)(uintptr_t)(MK_BASE + MK_STEP * i); }
    pthread_mutex_unlock(&mk_mu); return k;
}

// ---------------------------------------------------------------- configuration
static int mk_dev_on = 1;               // dm_vk_handles reports a device
static int mk_bc = 1;                   // BC formats sampled (optimal tiling)
static int mk_astc = 7;                 // stage 4: ASTC 4x4 / 5x5 / 6x6 (bits 0 / 1 / 2) sampled with linear filtering (other ASTC: never)
static int mk_astc_hdr MK_U;            // [bcx 3.12] ASTC 4x4 SFLOAT (HDR) sampled with linear filtering
static int mk_rgb3 = 0;                 // 3-component 8 / 16 / 32-bit formats sampled
static int mk_d24 = 1;                  // X8_D24 / D24S8 usable as depth attachments
static int mk_vtx3 = 1;                 // 3-component 8 / 16-bit vertex formats
static uint32_t mk_dyn_limit = 8;       // maxDescriptorSetUniformBuffersDynamic
static uint32_t mk_sampled_limit MK_U;   // [ETERNAL 1.5] maxPerStageDescriptorSampledImages / maxDescriptorSetSampledImages (0 = not reported)
static int mk_blit = 0;                 // stage 3: colour / depth formats report BLIT_SRC / BLIT_DST (optimal tiling)
static int mk_qlock_depth, mk_qlocks, mk_submits;
#define MK_BAD_MODULE ((VkShaderModule)(uintptr_t)0xbad0000ull)

static int mk_fmt_bc(VkFormat f) { return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK; }
static int mk_fmt_astc(VkFormat f) { return f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; }
static int mk_astc_bit(VkFormat f) {   // the mk_astc bit of an ASTC format, -1 = a block size the mock never samples
    if (f == VK_FORMAT_ASTC_4x4_UNORM_BLOCK || f == VK_FORMAT_ASTC_4x4_SRGB_BLOCK) return 0;
    if (f == VK_FORMAT_ASTC_5x5_UNORM_BLOCK || f == VK_FORMAT_ASTC_5x5_SRGB_BLOCK) return 1;
    if (f == VK_FORMAT_ASTC_6x6_UNORM_BLOCK || f == VK_FORMAT_ASTC_6x6_SRGB_BLOCK) return 2;
    if (mk_fmt_astc(f)) return 3;   // [ETERNAL 2.12b] every other block size (5x4, 8x6, ...): bit 3, off by default (mk_astc = 7)
    return -1;
}
static int mk_fmt_rgb3(VkFormat f) {
    return (f >= VK_FORMAT_R8G8B8_UNORM && f <= VK_FORMAT_B8G8R8_SRGB) || (f >= VK_FORMAT_R16G16B16_UNORM && f <= VK_FORMAT_R16G16B16_SFLOAT) ||
           (f >= VK_FORMAT_R32G32B32_UINT && f <= VK_FORMAT_R32G32B32_SFLOAT);
}
static int mk_fmt_rgb3_small(VkFormat f) { return (f >= VK_FORMAT_R8G8B8_UNORM && f <= VK_FORMAT_B8G8R8_SRGB) || (f >= VK_FORMAT_R16G16B16_UNORM && f <= VK_FORMAT_R16G16B16_SFLOAT); }
static int mk_fmt_depth(VkFormat f) { return f >= VK_FORMAT_D16_UNORM && f <= VK_FORMAT_D32_SFLOAT_S8_UINT; }
static int mk_fmt_int(VkFormat f) {
    static const VkFormat k[] = {VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
        VK_FORMAT_A2B10G10R10_UINT_PACK32};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (k[i] == f) return 1;
    return 0;
}

// ---------------------------------------------------------------- front end doors
int dm_vk_handles(VkInstance *i, VkPhysicalDevice *p, VkDevice *d, VkQueue *q, uint32_t *f) {
    if (!mk_dev_on) return 0;
    *i = (VkInstance)(uintptr_t)0x1110; *p = (VkPhysicalDevice)(uintptr_t)0x2220; *d = (VkDevice)(uintptr_t)0x3330; *q = (VkQueue)(uintptr_t)0x4440; *f = 2;
    return 1;
}
#define MK_DEV ((VkDevice)(uintptr_t)0x3330)
#define MK_PHYS ((VkPhysicalDevice)(uintptr_t)0x2220)
#define MK_QUEUE ((VkQueue)(uintptr_t)0x4440)
void dm_present_queue_lock(void) {
    pthread_mutex_lock(&mk_mu); pthread_mutex_t *m = mk_qlock_mu; pthread_mutex_unlock(&mk_mu);
    if (m) pthread_mutex_lock(m);   // [ETERNAL 5.5f] (outside mk_mu: the holder may wait in the mock)
    pthread_mutex_lock(&mk_mu); mk_qlock_depth++; mk_qlocks++; pthread_mutex_unlock(&mk_mu);
}
void dm_present_queue_unlock(void) {
    pthread_mutex_lock(&mk_mu); if (mk_qlock_depth <= 0) mk_err("queue unlock without lock"); else mk_qlock_depth--; pthread_mutex_t *m = mk_qlock_mu; pthread_mutex_unlock(&mk_mu);
    if (m) pthread_mutex_unlock(m);
}

// ---------------------------------------------------------------- physical device
static void mk_dev_check(VkDevice d, const char *fn) { if (d != MK_DEV) mk_err("%s on device %p", fn, (void *)d); }
// [ETERNAL pool] the memory types the device reports (index = type); the host-visible ones get CPU memory
static uint32_t mk_mem_n = 3;
static VkMemoryPropertyFlags mk_mem_fl[8] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT};
static int mk_exec_xfer MK_U, mk_gpu_stale MK_U, mk_flushes MK_U, mk_invalidates MK_U, mk_fail_alloc MK_U;   // mk_fail_alloc: the next N vkAllocateMemory fail
// [2.11] the KB ADR-09 model (squares on Turnip / KGSL): with mk_alias_stale the "GPU" reads zeros through a buffer that is not the first one
// bound to its memory (a second VkBuffer over the same VkDeviceMemory: what the old path's zero-copy adopted), copies and shader reads alike;
// 1 = always, 2 = only on memory not allocated exportable (KGSL's own memory; a dma-buf export reads fine), 3 = shader reads only (copies fine),
// 4 = only on exportable memory of a host-cached type (the other direction of the kind fallback, one type of two).
// mk_cs_runs counts emulated dispatches.
static int mk_alias_stale MK_U, mk_cs_runs MK_U;
static uint32_t mk_mem_bits(void) { return (1u << mk_mem_n) - 1; }
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *m) {
    if (p != MK_PHYS) mk_err("memory properties of %p", (void *)p);
    memset(m, 0, sizeof *m);
    m->memoryTypeCount = mk_mem_n;   // [ETERNAL pool] configurable (default: the three types of DOS2's mock)
    for (uint32_t i = 0; i < mk_mem_n; i++) m->memoryTypes[i].propertyFlags = mk_mem_fl[i];
    m->memoryHeapCount = 1; m->memoryHeaps[0].size = 8ull << 30; m->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}
static float mk_ts_period MK_U; static uint32_t mk_api_version MK_U; static int mk_feat_vis MK_U;   // [2.8] timestampPeriod; [ETERNAL 2.6] (0 = as before)
static int mk_feat_v0 MK_U;   // [ETERNAL 5.20 V0] 1 = the device has pipelineStatisticsQuery and geometryShader (0 = as before)
static PFN_vkVoidFunction mk_dic_fn MK_U;   // [5.4б 30.11] VK_KHR_draw_indirect_count: vkGetDeviceProcAddr hands this out (and maxDrawIndirectCount 2^20)
static uint32_t mk_ssbo_range MK_U;   // [ETERNAL 2.12] limits.maxStorageBufferRange (0 = as before: the other tests' device)
// [ETERNAL ubo 29.11] limits.maxUniformBufferRange (0 = not reported; the write check stays 64 KiB), limits.minStorageBufferOffsetAlignment
// (0 = not reported; the dynamic check takes 64), and mk_dyn_check = 1: vkCmdBindDescriptorSets checks every dynamic offset (VUID 01971 /
// 01972 / 01979: a multiple of the alignment, offset + dynamic offset + range inside the buffer; the count = the sets' dynamic descriptors)
static uint32_t mk_ubo_range MK_U, mk_ssbo_align MK_U; static int mk_dyn_check MK_U;
static uint8_t mk_uuid0 MK_U;   // [ETERNAL 3.3] the first byte of pipelineCacheUUID (the pipeline cache model below)
void vkGetPhysicalDeviceProperties(VkPhysicalDevice p, VkPhysicalDeviceProperties *o) {
    (void)p; memset(o, 0, sizeof *o);
    o->limits.maxStorageBufferRange = mk_ssbo_range;
    o->limits.maxUniformBufferRange = mk_ubo_range; o->limits.minStorageBufferOffsetAlignment = mk_ssbo_align;   /* [ETERNAL ubo 29.11] */
    o->apiVersion = VK_API_VERSION_1_1; o->vendorID = 0x5143; o->driverVersion = 1; strcpy(o->deviceName, "mock GPU");
    o->pipelineCacheUUID[0] = mk_uuid0;   /* [ETERNAL 3.3] */
    o->limits.timestampPeriod = mk_ts_period;   /* [2.8] */
    o->limits.maxSamplerAnisotropy = 16.0f; o->limits.maxDescriptorSetUniformBuffersDynamic = mk_dyn_limit; o->limits.minUniformBufferOffsetAlignment = 64; o->limits.maxPerStageDescriptorInputAttachments = 8; o->limits.maxDescriptorSetInputAttachments = 8;   /* [P10] */
    o->limits.maxPerStageDescriptorSampledImages = o->limits.maxDescriptorSetSampledImages = mk_sampled_limit;   /* [ETERNAL 1.5] */
    o->limits.timestampPeriod = mk_ts_period; if (mk_api_version) o->apiVersion = mk_api_version;   /* [ETERNAL 2.6] */
    o->limits.maxPushConstantsSize = 128;   /* [ETERNAL 3.7] the spec's minimum */
    if (mk_dic_fn) o->limits.maxDrawIndirectCount = 1u << 20;   /* [5.4б] */
}
// [stage 5 A0] vkn_prof.c: 4 queue families (the tests' device uses family 2), each graphics + compute with 64 valid timestamp bits
static uint32_t mk_ts_bits = 64;
void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p, uint32_t *n, VkQueueFamilyProperties *o) {
    (void)p; if (!o) { *n = 4; return; }
    if (*n > 4) *n = 4;
    for (uint32_t i = 0; i < *n; i++) { memset(&o[i], 0, sizeof o[i]); o[i].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT; o[i].queueCount = 1; o[i].timestampValidBits = mk_ts_bits; }
}
void vkGetPhysicalDeviceFeatures(VkPhysicalDevice p, VkPhysicalDeviceFeatures *f) {
    (void)p; memset(f, 0, sizeof *f);
    if (mk_feat_vis) { f->occlusionQueryPrecise = VK_TRUE; f->fragmentStoresAndAtomics = VK_TRUE; }   /* [ETERNAL 2.6] */
    if (mk_feat_v0) { f->pipelineStatisticsQuery = VK_TRUE; f->geometryShader = VK_TRUE; }   /* [ETERNAL 5.20 V0] */
    f->samplerAnisotropy = VK_TRUE; f->independentBlend = VK_TRUE; /* [VK-DRV] as every real device here */ f->depthBiasClamp = VK_TRUE; f->fillModeNonSolid = VK_TRUE; f->textureCompressionASTC_LDR = VK_TRUE;
}
void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) {
    if (p != MK_PHYS) mk_err("format properties of %p", (void *)p);
    memset(o, 0, sizeof *o);
    const VkFormatFeatureFlags xfer = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    VkFormatFeatureFlags v;
    if (mk_fmt_depth(f)) {
        v = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | xfer;
        if (!mk_d24 && (f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D24_UNORM_S8_UINT)) v = 0;
    } else if (mk_fmt_bc(f)) v = mk_bc ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | xfer : 0;
    else if (mk_fmt_astc(f)) { const int b = mk_astc_bit(f); v = b >= 0 && (mk_astc >> b & 1) ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | xfer : 0; }
    else if (f == VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK) v = mk_astc_hdr ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | xfer : 0;   // [bcx 3.12]
    else if (mk_fmt_rgb3(f)) v = mk_rgb3 ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | xfer : 0;
    else {
        v = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | xfer;
        if (!mk_fmt_int(f)) v |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    }
    if (mk_blit && v) v |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    o->optimalTilingFeatures = v;
    o->bufferFeatures = (mk_fmt_rgb3_small(f) && !mk_vtx3) ? 0 : VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
}

// ---------------------------------------------------------------- memory, buffers, images
VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out) {
    (void)a; mk_dev_check(d, "vkCreateBuffer");
    if (ci->sType != VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO || !ci->size) mk_err("vkCreateBuffer: bad create info");
    pthread_mutex_lock(&mk_mu); mk_obj *o; uint64_t h;
    if (mk_buf_reuse && mk_dead_buf && mk_any(mk_dead_buf) && !mk_any(mk_dead_buf)->live) {   // [5.4д] the freed handle again: a new object behind it (the old one leaks: the log may point at it)
        h = mk_dead_buf; mk_dead_buf = 0;
        o = (mk_obj *)calloc(1, sizeof *o); o->kind = MK_BUFFER; o->live = 1; o->kser = mk_created[MK_BUFFER]++;
        mk_obj_tab[(h - MK_BASE) / MK_STEP] = o;
    } else h = mk_new(MK_BUFFER, &o);
    o->size = ci->size; o->usage = ci->usage; pthread_mutex_unlock(&mk_mu);
    *out = (VkBuffer)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkDestroyBuffer"); mk_del((uint64_t)(uintptr_t)b, MK_BUFFER); }
void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)b, MK_BUFFER);
    if (!o) mk_err("buffer requirements of a dead buffer");
    r->size = o ? (o->size + 255) & ~255ull : 256; r->alignment = 256; r->memoryTypeBits = mk_mem_bits();
    pthread_mutex_unlock(&mk_mu);
}
void vkGetImageMemoryRequirements(VkDevice d, VkImage img, VkMemoryRequirements *r) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)img, MK_IMAGE);
    if (!o) mk_err("image requirements of a dead image");
    const uint64_t px = o ? (uint64_t)o->ici.extent.width * o->ici.extent.height * o->ici.extent.depth * o->ici.arrayLayers * o->ici.samples : 1;
    r->size = (px * 16 * 2 + 4095) & ~4095ull; r->alignment = 4096; r->memoryTypeBits = mk_mem_bits();
    pthread_mutex_unlock(&mk_mu);
}
// [3.4] VK_KHR_external_memory_fd export (mk_fd_ext = 1: vkGetDeviceProcAddr hands out vkGetMemoryFdKHR): exportable host-visible memory
// is a memfd mapped MAP_SHARED (the "dma-buf"); vkGetMemoryFdKHR gives a dup of it, so a CPU mapping of that fd elsewhere sees what the
// mock GPU reads and writes (buffers bound to the memory read / write its cpu mapping). mk_fd_fail: the next N vkGetMemoryFdKHR fail.
static int mk_fd_ext MK_U, mk_fd_fail MK_U; static uint64_t mk_fd_exports MK_U, mk_fd_gets MK_U;
VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    (void)a; mk_dev_check(d, "vkAllocateMemory");
    if (mk_fail_alloc > 0) { mk_fail_alloc--; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }   // [ETERNAL pool]
    if (ai->memoryTypeIndex >= mk_mem_n || !ai->allocationSize) mk_err("vkAllocateMemory: type %u size %llu", ai->memoryTypeIndex, (unsigned long long)ai->allocationSize);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_MEMORY, &o); o->size = ai->allocationSize; o->mem_type = ai->memoryTypeIndex;
    for (const VkBaseInStructure *x = (const VkBaseInStructure *)ai->pNext; x; x = x->pNext) if (x->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) o->exportable = 1;   // [2.11]
    if (ai->memoryTypeIndex < mk_mem_n && (mk_mem_fl[ai->memoryTypeIndex] & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && o->exportable && mk_fd_ext) {   // [3.4] a dma-buf export: a memfd
        const size_t len = (size_t)((ai->allocationSize + 4095) & ~4095ull);
        const int fd = (int)syscall(SYS_memfd_create, "mk-dmabuf", 0);
        void *p = fd >= 0 && !ftruncate(fd, (off_t)len) ? mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        if (p != MAP_FAILED) { o->cpu = p; o->mmap_len = len; o->xfd1 = fd + 1; mk_fd_exports++; } else if (fd >= 0) close(fd);
    } else if (ai->memoryTypeIndex < mk_mem_n && (mk_mem_fl[ai->memoryTypeIndex] & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {   // [ETERNAL pool] page aligned, zeroed
        const size_t len = (size_t)((ai->allocationSize + 4095) & ~4095ull);
#ifdef MAP_32BIT   // below 2 GB on x86-64: route B pools must lie below 2^40 (the sanitizers keep the low 2 GB for the application)
        void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        if (p == MAP_FAILED) p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#else
        void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
        if (p != MAP_FAILED) { o->cpu = p; o->mmap_len = len; }
    }
    pthread_mutex_unlock(&mk_mu);
    *out = (VkDeviceMemory)(uintptr_t)h; return VK_SUCCESS;
}
void vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkFreeMemory"); mk_del((uint64_t)(uintptr_t)m, MK_MEMORY); }
VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    (void)d; pthread_mutex_lock(&mk_mu);
    mk_obj *ob = mk_find((uint64_t)(uintptr_t)b, MK_BUFFER), *om = mk_find((uint64_t)(uintptr_t)m, MK_MEMORY);
    // [2.11] an offset is fine when 256-aligned (the requirement the mock reports) and the buffer fits: a second buffer over the same memory
    if (!ob || !om || (off & 255) || ob->bound) mk_err("vkBindBufferMemory: bad arguments");
    else { ob->bound = (uint64_t)(uintptr_t)m; ob->cpu = om->cpu ? (uint8_t *)om->cpu + off : NULL; ob->bind_off = off; ob->bind_idx = om->nbind++; if (om->size < off + ob->size) mk_err("memory smaller than the buffer"); }
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkBindImageMemory(VkDevice d, VkImage img, VkDeviceMemory m, VkDeviceSize off) {
    (void)d; pthread_mutex_lock(&mk_mu);
    mk_obj *oi = mk_find((uint64_t)(uintptr_t)img, MK_IMAGE), *om = mk_find((uint64_t)(uintptr_t)m, MK_MEMORY);
    // [ETERNAL 1.5] sub-allocation: an offset is fine when aligned to the requirement (4096) and the image fits (vkn_heap's chunks)
    const uint64_t need = oi ? ((uint64_t)oi->ici.extent.width * oi->ici.extent.height * oi->ici.extent.depth * oi->ici.arrayLayers * oi->ici.samples * 16 * 2 + 4095) & ~4095ull : 0;
    if (!oi || !om || (off % 4096) || off + need > om->size || oi->bound) mk_err("vkBindImageMemory: bad arguments"); else oi->bound = (uint64_t)(uintptr_t)m;
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags fl, void **pp) {
    (void)d; (void)fl; pthread_mutex_lock(&mk_mu); mk_obj *om = mk_find((uint64_t)(uintptr_t)m, MK_MEMORY); VkResult r = VK_SUCCESS;
    if (!om || !om->cpu || om->mapped || (size != VK_WHOLE_SIZE && off + size > om->size)) { mk_err("vkMapMemory: bad arguments"); r = VK_ERROR_MEMORY_MAP_FAILED; *pp = NULL; }
    else { om->mapped = 1; *pp = (uint8_t *)om->cpu + off; }
    pthread_mutex_unlock(&mk_mu); return r;
}
VkResult vkCreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) {
    (void)a; mk_dev_check(d, "vkCreateImage");
    if (ci->sType != VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO || !ci->extent.width || !ci->extent.height || !ci->extent.depth || !ci->mipLevels || !ci->arrayLayers || ci->format == VK_FORMAT_UNDEFINED)
        mk_err("vkCreateImage: bad create info");
    if ((ci->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) && (ci->extent.width != ci->extent.height || ci->arrayLayers % 6)) mk_err("vkCreateImage: cube flag on a non-cube shape");
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_IMAGE, &o); o->ici = *ci; o->ici.pNext = NULL; o->ici.pQueueFamilyIndices = NULL; pthread_mutex_unlock(&mk_mu);
    *out = (VkImage)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyImage(VkDevice d, VkImage img, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkDestroyImage"); mk_del((uint64_t)(uintptr_t)img, MK_IMAGE); }
VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)a; mk_dev_check(d, "vkCreateImageView");
    pthread_mutex_lock(&mk_mu);
    mk_obj *oi = mk_find((uint64_t)(uintptr_t)ci->image, MK_IMAGE);
    if (!oi) mk_err("vkCreateImageView of a dead image");
    else {
        const VkImageSubresourceRange *r = &ci->subresourceRange;
        if (!r->levelCount || !r->layerCount || r->baseMipLevel + r->levelCount > oi->ici.mipLevels || r->baseArrayLayer + r->layerCount > oi->ici.arrayLayers)
            mk_err("vkCreateImageView: range outside the image (levels %u+%u of %u, layers %u+%u of %u)", r->baseMipLevel, r->levelCount, oi->ici.mipLevels,
                   r->baseArrayLayer, r->layerCount, oi->ici.arrayLayers);
        if ((ci->viewType == VK_IMAGE_VIEW_TYPE_CUBE || ci->viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && !(oi->ici.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)) mk_err("cube view of a non-cube image");
        if (!oi->bound) mk_err("view of an image without memory");
    }
    mk_obj *o; const uint64_t h = mk_new(MK_VIEW, &o); o->vci = *ci; o->vci.pNext = NULL;
    pthread_mutex_unlock(&mk_mu);
    *out = (VkImageView)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkDestroyImageView"); mk_del((uint64_t)(uintptr_t)v, MK_VIEW); }
VkResult vkCreateSampler(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *out) {
    (void)a; mk_dev_check(d, "vkCreateSampler");
    VkSamplerReductionMode red = VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
    for (const VkBaseInStructure *p = (const VkBaseInStructure *)ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO) { red = ((const VkSamplerReductionModeCreateInfo *)p)->reductionMode; break; }
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_SAMPLER, &o); o->sci = *ci; o->sci.pNext = NULL; o->sred = red; pthread_mutex_unlock(&mk_mu);
    *out = (VkSampler)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroySampler(VkDevice d, VkSampler s, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkDestroySampler"); mk_del((uint64_t)(uintptr_t)s, MK_SAMPLER); }

// ---------------------------------------------------------------- layouts, passes, framebuffers, pipelines
VkResult vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *out) {
    (void)a; mk_dev_check(d, "vkCreateDescriptorSetLayout");
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_DSL, &o);
    o->nb = ci->bindingCount > 64 ? 64 : ci->bindingCount; if (o->nb) memcpy(o->b, ci->pBindings, sizeof *o->b * o->nb);
    for (uint32_t i = 0; i < ci->bindingCount; i++) for (uint32_t j = 0; j < i; j++) if (ci->pBindings[i].binding == ci->pBindings[j].binding) mk_err("set layout: binding %u twice", ci->pBindings[i].binding);
    pthread_mutex_unlock(&mk_mu);
    *out = (VkDescriptorSetLayout)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del((uint64_t)(uintptr_t)l, MK_DSL); }
VkResult vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *out) {
    (void)a; mk_dev_check(d, "vkCreatePipelineLayout");
    pthread_mutex_lock(&mk_mu);
    if (ci->setLayoutCount && !mk_find((uint64_t)(uintptr_t)ci->pSetLayouts[0], MK_DSL)) mk_err("pipeline layout of a dead set layout");
    mk_obj *o; const uint64_t h = mk_new(MK_PL, &o); o->nset = ci->setLayoutCount; o->set0 = ci->setLayoutCount ? ci->pSetLayouts[0] : VK_NULL_HANDLE;
    for (uint32_t k = 0; k < ci->setLayoutCount && k < 4; k++) o->setl[k] = ci->pSetLayouts[k];   // [ETERNAL 2.3]
    if (ci->pushConstantRangeCount > 4) mk_err("pipeline layout: %u push-constant ranges (the mock keeps 4)", ci->pushConstantRangeCount);   // [ETERNAL 3.7]
    o->npcr = ci->pushConstantRangeCount < 4 ? ci->pushConstantRangeCount : 4;
    for (uint32_t k = 0; k < o->npcr; k++) {
        const VkPushConstantRange *r = &ci->pPushConstantRanges[k]; o->pcr[k] = *r;
        if (!r->stageFlags || (r->offset & 3) || !r->size || (r->size & 3) || r->offset + r->size > 128) mk_err("pipeline layout: push-constant range %u bad (stages %#x, %u + %u)", k, r->stageFlags, r->offset, r->size);
        for (uint32_t j = 0; j < k; j++) if (ci->pPushConstantRanges[j].stageFlags & r->stageFlags) mk_err("pipeline layout: two push-constant ranges share a stage");
    }
    pthread_mutex_unlock(&mk_mu);
    *out = (VkPipelineLayout)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del((uint64_t)(uintptr_t)l, MK_PL); }
VkResult vkCreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    (void)a; mk_dev_check(d, "vkCreateRenderPass");
    if (ci->subpassCount < 1 || ci->subpassCount > 6 || ci->attachmentCount > 12) mk_err("render pass: %u subpasses, %u attachments", ci->subpassCount, ci->attachmentCount);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_RP, &o); mk_rp *r = &o->rp;
    r->natt = ci->attachmentCount; if (r->natt) memcpy(r->att, ci->pAttachments, sizeof *r->att * r->natt);
    const VkSubpassDescription *s = ci->pSubpasses;
    r->ncolor = s->colorAttachmentCount; if (r->ncolor) memcpy(r->color, s->pColorAttachments, sizeof *r->color * r->ncolor);
    r->has_depth = s->pDepthStencilAttachment != NULL; if (r->has_depth) r->depth = *s->pDepthStencilAttachment;
    r->nsub = ci->subpassCount > 6 ? 6 : ci->subpassCount;
    for (uint32_t k = 0; k < r->nsub; k++) {   // [P10]
        const VkSubpassDescription *q = &ci->pSubpasses[k];
        r->sub[k].ncolor = q->colorAttachmentCount > 8 ? 8 : q->colorAttachmentCount; if (r->sub[k].ncolor) memcpy(r->sub[k].color, q->pColorAttachments, sizeof *r->color * r->sub[k].ncolor);
        r->sub[k].has_depth = q->pDepthStencilAttachment != NULL; if (r->sub[k].has_depth) r->sub[k].depth = *q->pDepthStencilAttachment;
        r->sub[k].ninput = q->inputAttachmentCount > 16 ? 16 : q->inputAttachmentCount; if (r->sub[k].ninput) memcpy(r->sub[k].input, q->pInputAttachments, sizeof *r->color * r->sub[k].ninput);
        for (uint32_t i = 0; i < r->sub[k].ninput; i++) {
            const VkAttachmentReference *x = &r->sub[k].input[i]; if (x->attachment == VK_ATTACHMENT_UNUSED) continue;
            if (x->attachment >= r->natt) { mk_err("render pass: input reference out of range"); continue; }
            for (uint32_t c = 0; c < r->sub[k].ncolor; c++) if (r->sub[k].color[c].attachment == x->attachment) mk_err("render pass: subpass %u reads attachment %u as input and writes it as colour", k, x->attachment);
            if (r->sub[k].has_depth && r->sub[k].depth.attachment == x->attachment) mk_err("render pass: subpass %u reads its own depth attachment as input", k);
            int before = 0; for (uint32_t j = 0; j < k; j++) { for (uint32_t c = 0; c < r->sub[j].ncolor; c++) before |= r->sub[j].color[c].attachment == x->attachment; before |= r->sub[j].has_depth && r->sub[j].depth.attachment == x->attachment; }
            if (!before && r->att[x->attachment].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD) mk_err("render pass: subpass %u reads attachment %u that nothing wrote or loaded", k, x->attachment);
        }
        // preserved: an attachment used before k and after k must be used or preserved in k
        for (uint32_t a = 0; a < r->natt && k > 0; a++) {
            int used = 0, pres = 0; for (uint32_t c = 0; c < r->sub[k].ncolor; c++) used |= r->sub[k].color[c].attachment == a;
            used |= r->sub[k].has_depth && r->sub[k].depth.attachment == a; for (uint32_t i = 0; i < r->sub[k].ninput; i++) used |= r->sub[k].input[i].attachment == a;
            for (uint32_t i = 0; i < q->preserveAttachmentCount; i++) pres |= q->pPreserveAttachments[i] == a;
            if (used && pres) mk_err("render pass: subpass %u uses and preserves attachment %u", k, a);
            int before = 0; for (uint32_t j = 0; j < k; j++) { for (uint32_t c = 0; c < r->sub[j].ncolor; c++) before |= r->sub[j].color[c].attachment == a; before |= r->sub[j].has_depth && r->sub[j].depth.attachment == a; for (uint32_t i = 0; i < r->sub[j].ninput; i++) before |= r->sub[j].input[i].attachment == a; }
            if (before && !used && !pres) mk_err("render pass: attachment %u is neither used nor preserved in subpass %u", a, k);
        }
    }
    r->ndep = ci->dependencyCount > 4 ? 4 : ci->dependencyCount; if (r->ndep) memcpy(r->dep, ci->pDependencies, sizeof *r->dep * r->ndep);
    for (uint32_t i = 0; i < r->ncolor; i++) if (r->color[i].attachment != VK_ATTACHMENT_UNUSED && r->color[i].attachment >= r->natt) mk_err("render pass: colour reference out of range");
    pthread_mutex_unlock(&mk_mu);
    *out = (VkRenderPass)(uintptr_t)h; return VK_SUCCESS;
}
VkResult vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *out) {
    (void)a; mk_dev_check(d, "vkCreateFramebuffer");
    pthread_mutex_lock(&mk_mu);
    mk_obj *rp = mk_find((uint64_t)(uintptr_t)ci->renderPass, MK_RP);
    if (!rp) mk_err("framebuffer of a dead render pass");
    else if (rp->rp.natt != ci->attachmentCount) mk_err("framebuffer: %u views for a pass of %u attachments", ci->attachmentCount, rp->rp.natt);
    for (uint32_t i = 0; i < ci->attachmentCount; i++) if (!mk_find((uint64_t)(uintptr_t)ci->pAttachments[i], MK_VIEW)) mk_err("framebuffer: view %u is not a live view", i);
    mk_obj *o; const uint64_t h = mk_new(MK_FB, &o);
    o->fb_pass = ci->renderPass; o->fb_n = ci->attachmentCount > 12 ? 12 : ci->attachmentCount; o->fb_w = ci->width; o->fb_h = ci->height; o->fb_layers = ci->layers;
    if (o->fb_n) memcpy(o->fb_view, ci->pAttachments, sizeof *o->fb_view * o->fb_n);
    pthread_mutex_unlock(&mk_mu);
    *out = (VkFramebuffer)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyFramebuffer(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del((uint64_t)(uintptr_t)f, MK_FB); }
// [ETERNAL 3.3] a pipeline cache model: a cache holds the content hashes (mk_gp.pc_hash) of the pipelines built through it; its data is
// the Vulkan header (32 bytes: length, version one, vendor, device, pipelineCacheUUID) + the hashes; data with another header (or torn)
// gives an empty cache, as drivers do (mk_pc_bad_data counts it). mk_pc_hits / mk_pc_misses: graphics builds through a cache that had /
// lacked the pipeline. mk_uuid0: the first byte of the device's pipelineCacheUUID (a "driver update").
enum { MK_PC_MAX = 8 };
static struct { uint64_t h; uint64_t *v; uint32_t n, cap; } mk_pc[MK_PC_MAX]; static uint32_t mk_npc;
static int mk_pc_hits MK_U, mk_pc_misses MK_U, mk_pc_bad_data MK_U, mk_pc_loaded MK_U;
// [ETERNAL Р6 2.12] mk_pc_shader = 1: the cache also keeps the compiled STAGES as Turnip does (their code hashes only: no fixed-function state,
// no vertex input, no pass), as entries with bit 63; mk_pc_sh_hits / _misses: graphics builds whose stage set the cache had / lacked
static int mk_pc_shader MK_U, mk_pc_sh_hits MK_U, mk_pc_sh_misses MK_U;
// [ETERNAL Р12 2.12] mk_pc_incomplete = N: the next N copies of a cache's data return VK_INCOMPLETE with half of it written (the cache "grew")
static int mk_pc_incomplete MK_U;
static int mk_pc_of(uint64_t h) { for (uint32_t i = 0; i < mk_npc; i++) if (mk_pc[i].h == h) return (int)i; return -1; }   // under mk_mu
static int mk_pc_add(int c, uint64_t v) {   // under mk_mu: 1 = it was there
    for (uint32_t i = 0; i < mk_pc[c].n; i++) if (mk_pc[c].v[i] == v) return 1;
    if (mk_pc[c].n == mk_pc[c].cap) { mk_pc[c].cap = mk_pc[c].cap ? mk_pc[c].cap * 2 : 64; mk_pc[c].v = (uint64_t *)realloc(mk_pc[c].v, 8 * mk_pc[c].cap); }
    mk_pc[c].v[mk_pc[c].n++] = v; return 0;
}
VkResult vkCreatePipelineCache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *out) {
    (void)a; mk_dev_check(d, "vkCreatePipelineCache");
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_PCACHE, &o);
    if (mk_npc < MK_PC_MAX) {
        const int c = (int)mk_npc++; memset(&mk_pc[c], 0, sizeof mk_pc[c]); mk_pc[c].h = h;
        if (ci && ci->initialDataSize) {
            const uint8_t *b = (const uint8_t *)ci->pInitialData; uint32_t hd[4] = {0, 0, 0, 0}; if (ci->initialDataSize >= 32) memcpy(hd, b, 16);
            if (ci->initialDataSize < 32 || hd[0] != 32 || hd[1] != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || hd[2] != 0x5143 || hd[3] != 0 || b[16] != mk_uuid0 || (ci->initialDataSize - 32) % 8) mk_pc_bad_data++;
            else for (size_t i = 32; i + 8 <= ci->initialDataSize; i += 8) { uint64_t v; memcpy(&v, b + i, 8); mk_pc_add(c, v); mk_pc_loaded++; }
        }
    }
    pthread_mutex_unlock(&mk_mu);
    *out = (VkPipelineCache)(uintptr_t)h; return VK_SUCCESS;
}
static int mk_pipe_fail_calls;
static int mk_fail_pipe MK_U;   // [ETERNAL 5.5f.6] the next N vkCreateGraphicsPipelines fail with VK_ERROR_OUT_OF_HOST_MEMORY (a temporary failure)
static int mk_smod_check;   // [ETERNAL 1.3] 1 = a graphics pipeline's stage modules must be live mock modules (tests of real modules only)
VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)a; mk_dev_check(d, "vkCreateGraphicsPipelines");
    if (n != 1) mk_err("vkCreateGraphicsPipelines: %u at once", n);
    if (__atomic_load_n(&mk_fail_pipe, __ATOMIC_RELAXED) > 0 && __atomic_sub_fetch(&mk_fail_pipe, 1, __ATOMIC_RELAXED) >= 0) { __atomic_add_fetch(&mk_pipe_fail_calls, 1, __ATOMIC_RELAXED); *out = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    for (uint32_t i = 0; i < ci->stageCount; i++) if (ci->pStages[i].module == MK_BAD_MODULE) { mk_pipe_fail_calls++; *out = VK_NULL_HANDLE; return VK_ERROR_INITIALIZATION_FAILED; }
    pthread_mutex_lock(&mk_mu);
    if (!mk_find((uint64_t)(uintptr_t)ci->layout, MK_PL)) mk_err("graphics pipeline with a dead layout");
    for (uint32_t i = 0; mk_smod_check && i < ci->stageCount; i++) if (!mk_find((uint64_t)(uintptr_t)ci->pStages[i].module, MK_SMOD)) mk_err("graphics pipeline with a dead shader module (stage %#x)", (unsigned)ci->pStages[i].stage);   // [ETERNAL 1.3]
    if (!mk_find((uint64_t)(uintptr_t)ci->renderPass, MK_RP)) mk_err("graphics pipeline with a dead render pass");
    mk_obj *o; const uint64_t h = mk_new(MK_PIPE, &o); mk_gp *g = &o->gp;
    g->nst = ci->stageCount > 2 ? 2 : ci->stageCount;
    for (uint32_t i = 0; i < g->nst; i++) { g->stage[i] = ci->pStages[i].stage; g->module[i] = ci->pStages[i].module; strncpy(g->entry[i], ci->pStages[i].pName, 7); }
    const VkPipelineVertexInputStateCreateInfo *vi = ci->pVertexInputState;
    g->nbind = vi->vertexBindingDescriptionCount; if (g->nbind > 8) { mk_err("too many vertex bindings"); g->nbind = 8; }
    g->nattr = vi->vertexAttributeDescriptionCount; if (g->nattr > 32) { mk_err("too many vertex attributes"); g->nattr = 32; }
    if (g->nbind) memcpy(g->bind, vi->pVertexBindingDescriptions, sizeof *g->bind * g->nbind);
    if (g->nattr) memcpy(g->attr, vi->pVertexAttributeDescriptions, sizeof *g->attr * g->nattr);
    g->topo = ci->pInputAssemblyState->topology; g->restart = ci->pInputAssemblyState->primitiveRestartEnable;
    g->nvp = ci->pViewportState->viewportCount; g->nsc = ci->pViewportState->scissorCount;
    g->rs = *ci->pRasterizationState; g->samples = ci->pMultisampleState->rasterizationSamples;
    g->has_ds = ci->pDepthStencilState != NULL; if (g->has_ds) g->ds = *ci->pDepthStencilState;
    g->natt = ci->pColorBlendState->attachmentCount; if (g->natt) memcpy(g->att, ci->pColorBlendState->pAttachments, sizeof *g->att * g->natt);
    g->ndyn = ci->pDynamicState ? ci->pDynamicState->dynamicStateCount : 0; if (g->ndyn) memcpy(g->dyn, ci->pDynamicState->pDynamicStates, sizeof *g->dyn * g->ndyn);
    g->layout = ci->layout; g->pass = ci->renderPass; g->subpass = ci->subpass; g->cache = cache;
    {   // [ETERNAL 3.3] the content hash; a build through a cache: hit / miss
        uint64_t x = 1469598103934665603ull;
#define MK_FOLD(p, n) do { const uint8_t *q_ = (const uint8_t *)(p); for (size_t i_ = 0; i_ < (size_t)(n); i_++) x = (x ^ q_[i_]) * 1099511628211ull; } while (0)
        MK_FOLD(&g->nst, 4);
        for (uint32_t i = 0; i < ci->stageCount; i++) { const mk_obj *m = mk_find((uint64_t)(uintptr_t)ci->pStages[i].module, MK_SMOD); const uint64_t c = m ? m->code_hash : 0; MK_FOLD(&ci->pStages[i].stage, 4); MK_FOLD(&c, 8); }
        MK_FOLD(&g->nbind, 4); MK_FOLD(g->bind, sizeof *g->bind * g->nbind); MK_FOLD(&g->nattr, 4); MK_FOLD(g->attr, sizeof *g->attr * g->nattr);
        MK_FOLD(&g->topo, 4); MK_FOLD(&g->restart, 4); MK_FOLD(&g->rs.polygonMode, 4); MK_FOLD(&g->rs.cullMode, 4); MK_FOLD(&g->rs.frontFace, 4); MK_FOLD(&g->rs.depthBiasEnable, 4);
        MK_FOLD(&g->samples, 4); MK_FOLD(&g->has_ds, 4);
        if (g->has_ds) { MK_FOLD(&g->ds.depthTestEnable, 4); MK_FOLD(&g->ds.depthWriteEnable, 4); MK_FOLD(&g->ds.depthCompareOp, 4); MK_FOLD(&g->ds.stencilTestEnable, 4); MK_FOLD(&g->ds.front, sizeof g->ds.front); MK_FOLD(&g->ds.back, sizeof g->ds.back); }
        MK_FOLD(&g->natt, 4); MK_FOLD(g->att, sizeof *g->att * g->natt); MK_FOLD(&g->ndyn, 4); MK_FOLD(g->dyn, sizeof *g->dyn * g->ndyn); MK_FOLD(&g->subpass, 4);
        const mk_obj *rp = mk_find((uint64_t)(uintptr_t)ci->renderPass, MK_RP);
        if (rp) { MK_FOLD(&rp->rp.natt, 4); for (uint32_t i = 0; i < rp->rp.natt; i++) { MK_FOLD(&rp->rp.att[i].format, 4); MK_FOLD(&rp->rp.att[i].samples, 4); }
                  MK_FOLD(&rp->rp.ncolor, 4); for (uint32_t i = 0; i < rp->rp.ncolor; i++) { const int un = rp->rp.color[i].attachment == VK_ATTACHMENT_UNUSED; MK_FOLD(&un, 4); } MK_FOLD(&rp->rp.has_depth, 4); }
        g->pc_hash = x;
        const int c = cache ? mk_pc_of((uint64_t)(uintptr_t)cache) : -1;
        if (c >= 0) { if (mk_pc_add(c, x)) mk_pc_hits++; else mk_pc_misses++; }
        if (c >= 0 && mk_pc_shader) {   // [ETERNAL Р6]
            x = 1469598103934665603ull;
            for (uint32_t i = 0; i < ci->stageCount; i++) { const mk_obj *m = mk_find((uint64_t)(uintptr_t)ci->pStages[i].module, MK_SMOD); const uint64_t cc = m ? m->code_hash : 0; MK_FOLD(&ci->pStages[i].stage, 4); MK_FOLD(&cc, 8); }
            if (mk_pc_add(c, x | 1ull << 63)) mk_pc_sh_hits++; else mk_pc_sh_misses++;
        }
#undef MK_FOLD
    }
    pthread_mutex_unlock(&mk_mu);
    *out = (VkPipeline)(uintptr_t)h; return VK_SUCCESS;
}
VkResult vkCreateComputePipelines(VkDevice d, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)a; (void)cache; mk_dev_check(d, "vkCreateComputePipelines");
    if (n != 1 || ci->stage.stage != VK_SHADER_STAGE_COMPUTE_BIT) mk_err("vkCreateComputePipelines: bad arguments");
    if (ci->stage.module == MK_BAD_MODULE) { *out = VK_NULL_HANDLE; return VK_ERROR_INITIALIZATION_FAILED; }
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_PIPE, &o); o->compute = 1; o->cs_module = ci->stage.module; o->cs_layout = ci->layout;
    { const VkSpecializationInfo *si = ci->stage.pSpecializationInfo; o->cs_spec0 = si && si->dataSize >= 4 && si->pData ? *(const uint32_t *)si->pData : 0;   // [ETERNAL 4.3]
      o->cs_spec1 = si && si->dataSize >= 8 && si->pData ? ((const uint32_t *)si->pData)[1] : 0; }
    pthread_mutex_unlock(&mk_mu);
    *out = (VkPipeline)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del((uint64_t)(uintptr_t)p, MK_PIPE); }

// ---------------------------------------------------------------- command buffers, the queue
VkResult vkCreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *out) {
    (void)a; mk_dev_check(d, "vkCreateCommandPool");
    if (mk_fail_cpool > 0) { mk_fail_cpool--; *out = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    if (ci->queueFamilyIndex != 2) mk_err("command pool of family %u", ci->queueFamilyIndex);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_POOL, &o); o->pool_family = ci->queueFamilyIndex; pthread_mutex_unlock(&mk_mu);
    *out = (VkCommandPool)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyCommandPool(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del((uint64_t)(uintptr_t)p, MK_POOL); }
VkResult vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
    mk_dev_check(d, "vkAllocateCommandBuffers");
    pthread_mutex_lock(&mk_mu);
    if (!mk_find((uint64_t)(uintptr_t)ai->commandPool, MK_POOL)) mk_err("command buffer of a dead pool");
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) { mk_obj *o; out[i] = (VkCommandBuffer)(uintptr_t)mk_new(MK_CB, &o); }
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
static mk_obj *mk_cb(VkCommandBuffer cb, const char *fn, int want) {   // under mk_mu
    mk_obj *o = mk_find((uint64_t)(uintptr_t)cb, MK_CB);
    if (!o) mk_err("%s on %p: not a live command buffer", fn, (void *)cb);
    else if (want >= 0 && o->cb_state != want) mk_err("%s on a command buffer in state %d (want %d)", fn, o->cb_state, want);
    return o;
}
VkResult vkResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags f) {
    (void)f; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_cb(cb, "vkResetCommandBuffer", -1);
    if (o && o->pend_seq) mk_err("vkResetCommandBuffer of a command buffer still in flight");
    if (o) o->cb_state = 0;
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    (void)bi; pthread_mutex_lock(&mk_mu);
    if (mk_fail_begin > 0) { mk_fail_begin--; pthread_mutex_unlock(&mk_mu); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    mk_obj *o = mk_cb(cb, "vkBeginCommandBuffer", 0);
    if (o && o->pend_seq) mk_err("vkBeginCommandBuffer of a command buffer still in flight");
    if (o) { o->cb_state = 1; o->ev_first = mk_log(cb, MK_E_BEGIN_CB)->seq; o->began = 1; o->wait_ev = 0;
        o->inh_flags = bi ? bi->flags : 0; o->inh = bi && bi->pInheritanceInfo; o->inh_rp = o->inh ? (uint64_t)(uintptr_t)bi->pInheritanceInfo->renderPass : 0; o->inh_sub = o->inh ? bi->pInheritanceInfo->subpass : 0; }
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkEndCommandBuffer(VkCommandBuffer cb) {
    pthread_mutex_lock(&mk_mu);
    if (mk_fail_end > 0) { mk_fail_end--; pthread_mutex_unlock(&mk_mu); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    mk_obj *o = mk_cb(cb, "vkEndCommandBuffer", 1); if (o) o->cb_state = 2;
    mk_log(cb, MK_E_END_CB);
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkCreateFence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *out) {
    (void)a; mk_dev_check(d, "vkCreateFence");
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_FENCE, &o); o->signaled = (ci->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0; pthread_mutex_unlock(&mk_mu);
    *out = (VkFence)(uintptr_t)h; return VK_SUCCESS;
}
VkResult vkResetFences(VkDevice d, uint32_t n, const VkFence *f) {
    (void)d; pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < n; i++) {
        mk_obj *o = mk_find((uint64_t)(uintptr_t)f[i], MK_FENCE);
        if (!o) mk_err("reset of a dead fence");
        else { if (o->pend_seq) mk_err("vkResetFences of a fence still in flight"); o->signaled = 0; }   // [ETERNAL 5.5f] (VUID-vkResetFences-pFences-01123)
    }
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
// The GPU finishes every submission up to sequence s (queue order): their fences signal, their command buffers leave flight. Under mk_mu.
// [ETERNAL pres] the GPU blocked on vkCmdWaitEvents of an unset event: everything submitted from that submission on stays in flight (queue
// order) until the host sets the event (vkSetEvent); several blocks queue up in submission order
typedef struct { uint64_t seq, ev; } mk_blk_t;
static mk_blk_t mk_blk[16] MK_U; static uint32_t mk_nblk MK_U; static uint64_t mk_blocked_submits MK_U, mk_blocked_waits MK_U;
static uint64_t mk_blk_lim(void) { return mk_nblk ? mk_blk[0].seq : ~0ull; }   // under mk_mu: the first submission that cannot finish
static void mk_gpu_done_upto(uint64_t s) {
    if (s >= mk_blk_lim()) s = mk_blk_lim() - 1;   // [ETERNAL pres]
    for (uint32_t i = 0; i < mk_nobj; i++) {
        mk_obj *o = mk_obj_tab[i];
        if ((o->kind == MK_FENCE || o->kind == MK_CB) && o->pend_seq && o->pend_seq <= s) { o->pend_seq = 0; if (o->kind == MK_FENCE) o->signaled = 1; }
    }
}
static uint64_t mk_fence_waits;   // waits that found the fence pending (mk_fence_hold)
VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    (void)d; (void)all; (void)timeout; VkResult r = VK_SUCCESS; pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < n; i++) {
        mk_obj *o = mk_find((uint64_t)(uintptr_t)f[i], MK_FENCE);
        if (o && !o->signaled && o->pend_seq && o->pend_seq >= mk_blk_lim()) {   // [ETERNAL pres] behind an unset event the GPU waits on
            mk_blocked_waits++; r = VK_TIMEOUT;
            if (timeout) { pthread_mutex_unlock(&mk_mu); struct timespec ts = {0, timeout < 100000 ? (long)timeout : 100000}; nanosleep(&ts, NULL); pthread_mutex_lock(&mk_mu); }
            continue;
        }
        if (o && !o->signaled && o->pend_seq && timeout && mk_park_wait == 1) {   // [ETERNAL 5.5f] a waiter that stays in the driver
            mk_park_wait = 2;
            while (mk_park_wait == 2) { pthread_mutex_unlock(&mk_mu); struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); pthread_mutex_lock(&mk_mu); }
            o = mk_find((uint64_t)(uintptr_t)f[i], MK_FENCE);
        }
        if (o && !o->signaled && o->pend_seq && mk_fence_lost) { mk_gpu_done_upto(~0ull); r = VK_ERROR_DEVICE_LOST; continue; }   // [ETERNAL 5.5f]
        if (o && !o->signaled && o->pend_seq) {   // in flight (mk_fence_hold): the GPU finishes it now, unless it is stuck
            mk_ev *e = mk_log(VK_NULL_HANDLE, MK_E_WAIT); e->a[0] = (uint64_t)(uintptr_t)f[i];
            if (mk_fence_stuck) {   // [ETERNAL 5.5f] (a stuck wait takes up to 1 ms of its timeout: no busy loop of the waiter)
                r = VK_TIMEOUT;
                if (timeout) { pthread_mutex_unlock(&mk_mu); struct timespec ts = {0, timeout < 1000000 ? (long)timeout : 1000000}; nanosleep(&ts, NULL); pthread_mutex_lock(&mk_mu); }
                continue;
            }
            mk_fence_waits++; mk_gpu_done_upto(o->pend_seq);
        }
        if (!o || !o->signaled) { mk_err("wait on a fence that is never signalled"); r = VK_TIMEOUT; }
    }
    pthread_mutex_unlock(&mk_mu); return r;
}
// [ETERNAL 5.5f] everything submitted finishes; behind an unset event the GPU waits (the caller waits with it, as a real queue would)
VkResult vkQueueWaitIdle(VkQueue q) {
    (void)q; pthread_mutex_lock(&mk_mu);
    while (mk_nblk) { pthread_mutex_unlock(&mk_mu); struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); pthread_mutex_lock(&mk_mu); }
    mk_gpu_done_upto(~0ull); pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkGetFenceStatus(VkDevice d, VkFence f) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)f, MK_FENCE); VkResult r = VK_ERROR_DEVICE_LOST;
    if (!o) mk_err("vkGetFenceStatus of a dead fence"); else r = o->signaled ? VK_SUCCESS : VK_NOT_READY;
    pthread_mutex_unlock(&mk_mu); return r;
}
void vkDestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) {
    (void)a; (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)f, MK_FENCE);
    if (o && o->pend_seq) mk_err("vkDestroyFence of a fence still in flight");
    pthread_mutex_unlock(&mk_mu);
    mk_del((uint64_t)(uintptr_t)f, MK_FENCE);
}
static void mk_replay(mk_obj *cbo, VkCommandBuffer cb); static mk_obj mk_subview;
static void mk_jr_submit(mk_obj *cbo, VkCommandBuffer cb, const mk_ev *sub);   // [stage 5.5]
static void mk_xfer_exec(const mk_obj *cbo, VkCommandBuffer cb);   // [ETERNAL pool]
static VkCommandBuffer mk_last_submitted;
static void mk_events_exec(const mk_obj *cbo, VkCommandBuffer cb);   // [ETERNAL 2.13] below vkCmdSetEvent
static int mk_no_events MK_U;   // [ETERNAL 2.13] 1: vkGetDeviceProcAddr hands out no event entry points
static int mk_event_hold MK_U; static uint64_t mk_events_set MK_U;
VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fence) {
    pthread_mutex_lock(&mk_mu);
    if (mk_fail_submit > 0) { mk_fail_submit--; pthread_mutex_unlock(&mk_mu); return mk_fail_submit_r ? (VkResult)mk_fail_submit_r : VK_ERROR_DEVICE_LOST; }
    if (q != MK_QUEUE) mk_err("submit to queue %p", (void *)q);
    if (mk_qlock_depth != 1) mk_err("vkQueueSubmit outside the queue lock (depth %d)", mk_qlock_depth);
    const uint64_t s = ++mk_sub_seq;
    for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < si[i].commandBufferCount; j++) {
        const VkCommandBuffer cb = si[i].pCommandBuffers[j];
        mk_obj *o = mk_cb(cb, "vkQueueSubmit", 2); mk_last_submitted = cb;
        mk_ev *e = mk_log(cb, MK_E_SUBMIT); e->a[0] = (uint64_t)(uintptr_t)fence; e->qlock = mk_qlock_depth; e->u[0] = (uint32_t)s;
        if (o && o->wait_ev) {   // [ETERNAL pres] the GPU front end waits here until the host sets the event
            const mk_obj *ev = mk_find(o->wait_ev, MK_EVENT);
            if (!ev) mk_err("submit of a vkCmdWaitEvents of a dead event");
            else if (!ev->signaled) { if (mk_nblk < 16) { mk_blk[mk_nblk].seq = s; mk_blk[mk_nblk].ev = o->wait_ev; mk_nblk++; } else mk_err("mock: too many blocked waits"); }
        }
        if (o && mk_nblk) { mk_blocked_submits++; o->pend_seq = s; }   // [ETERNAL pres] (in flight until the block goes)
        if (o) { mk_replay(o, cb); if (mk_fence_hold) o->pend_seq = s; if (mk_exec_xfer) mk_xfer_exec(o, cb); mk_events_exec(o, cb); }
        if (o && mk_jr_on) mk_jr_submit(o, cb, e);   // [stage 5.5]
    }
    if (mk_jr_on && !mk_jr_recording()) mk_ev_base = mk_seq;   // [stage 5.5] nothing records: the log starts again
    if (fence) {
        mk_obj *o = mk_find((uint64_t)(uintptr_t)fence, MK_FENCE);
        if (!o || o->signaled || o->pend_seq) mk_err("submit with a dead, signalled or pending fence");
        else if (mk_fence_hold || mk_nblk) o->pend_seq = s; else o->signaled = 1;   // [ETERNAL pres] (blocked: pending)
    }
    mk_submits++;
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}

// recorded commands
typedef struct { VkImage img; VkImageLayout from, to; VkImageSubresourceRange r; } mk_bar_t;
typedef struct { VkCommandBuffer cb; VkBuffer buf; VkImage img; VkImageLayout layout; VkBufferImageCopy c; const uint8_t *src; } mk_copy_t;
typedef struct { VkImage src, dst; VkImageLayout sl, dl; uint32_t n; VkImageCopy c[16]; } mk_icopy_t;
enum { MK_LOG = 512 };
static mk_bar_t mk_bar[MK_LOG]; static uint32_t mk_nbar;
static mk_copy_t mk_copy[MK_LOG]; static uint32_t mk_ncopy;
static mk_icopy_t mk_icopy[64]; static uint32_t mk_nicopy;
static MK_U void mk_log_reset(void) { pthread_mutex_lock(&mk_mu); mk_nbar = mk_ncopy = mk_nicopy = 0; pthread_mutex_unlock(&mk_mu); }
void vkCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags dst, VkDependencyFlags df, uint32_t nm, const VkMemoryBarrier *m,
                          uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *im) {
    (void)s; (void)dst; (void)df; (void)nm; (void)m; (void)nb; (void)b;
    pthread_mutex_lock(&mk_mu); mk_cb(cb, "vkCmdPipelineBarrier", 1);
    for (uint32_t i = 0; i < ni; i++) {
        mk_obj *o = mk_find((uint64_t)(uintptr_t)im[i].image, MK_IMAGE);
        if (!o) mk_err("barrier on a dead image");
        else if (im[i].subresourceRange.levelCount > o->ici.mipLevels || im[i].subresourceRange.layerCount > o->ici.arrayLayers) mk_err("barrier range outside the image");
        if (mk_nbar < MK_LOG) mk_bar[mk_nbar++] = (mk_bar_t){im[i].image, im[i].oldLayout, im[i].newLayout, im[i].subresourceRange};
        mk_ev *e = mk_log(cb, MK_E_BARRIER); e->a[0] = (uint64_t)(uintptr_t)im[i].image; e->l0 = im[i].oldLayout; e->l1 = im[i].newLayout; e->r = im[i].subresourceRange;
        e->u[0] = s; e->u[1] = dst; e->u[2] = im[i].srcAccessMask; e->u[3] = im[i].dstAccessMask;
    }
    if (!ni) { mk_ev *e = mk_log(cb, MK_E_BARRIER); e->u[0] = s; e->u[1] = dst; e->u[2] = nm ? m[0].srcAccessMask : 0; e->u[3] = nm ? m[0].dstAccessMask : 0; }   // a memory / buffer barrier only (a[0] = 0); [stage 4: queries] + dst stage, access
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout l, uint32_t n, const VkBufferImageCopy *c) {
    pthread_mutex_lock(&mk_mu); mk_cb(cb, "vkCmdCopyBufferToImage", 1);
    mk_obj *ob = mk_find((uint64_t)(uintptr_t)buf, MK_BUFFER), *oi = mk_find((uint64_t)(uintptr_t)img, MK_IMAGE);
    if (!ob || !oi) mk_err("vkCmdCopyBufferToImage: dead buffer or image");
    if (l != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && l != VK_IMAGE_LAYOUT_GENERAL) mk_err("vkCmdCopyBufferToImage: layout %d", (int)l);   // [ETERNAL 2.12] GENERAL is legal
    for (uint32_t i = 0; i < n; i++) {
        if (c[i].bufferOffset % 4) mk_err("copy: bufferOffset %llu not a multiple of 4", (unsigned long long)c[i].bufferOffset);
        if (oi && (c[i].imageSubresource.mipLevel >= oi->ici.mipLevels || c[i].imageSubresource.baseArrayLayer + c[i].imageSubresource.layerCount > oi->ici.arrayLayers)) mk_err("copy outside the image");
        if (mk_ncopy < MK_LOG) mk_copy[mk_ncopy++] = (mk_copy_t){cb, buf, img, l, c[i], ob && ob->cpu ? (const uint8_t *)ob->cpu + c[i].bufferOffset : NULL};
    }
    mk_ev *e = mk_log(cb, MK_E_COPY_BUF_IMG); e->a[0] = (uint64_t)(uintptr_t)img; e->a[1] = (uint64_t)(uintptr_t)buf; e->l1 = l; e->n = n;
    memcpy(e->bic, c, sizeof *c * (n > 4 ? 4 : n));   // [ETERNAL 2.12]
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n, const VkImageCopy *c) {
    pthread_mutex_lock(&mk_mu); mk_cb(cb, "vkCmdCopyImage", 1);
    if (!mk_find((uint64_t)(uintptr_t)src, MK_IMAGE) || !mk_find((uint64_t)(uintptr_t)dst, MK_IMAGE)) mk_err("vkCmdCopyImage: dead image");
    if (mk_nicopy < 64) { mk_icopy_t *e = &mk_icopy[mk_nicopy++]; e->src = src; e->dst = dst; e->sl = sl; e->dl = dl; e->n = n > 16 ? 16 : n; memcpy(e->c, c, sizeof *c * e->n); }
    mk_ev *e = mk_log(cb, MK_E_COPY_IMG); e->a[0] = (uint64_t)(uintptr_t)src; e->a[1] = (uint64_t)(uintptr_t)dst; e->l0 = sl; e->l1 = dl;
    e->n = n; memcpy(e->ic, c, sizeof *c * (n > 4 ? 4 : n));
    pthread_mutex_unlock(&mk_mu);
}
// A command buffer of the test's own, recording (for vkn_upload_run).
static MK_U VkCommandBuffer mk_test_cb(void) {
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_CB, &o); o->cb_state = 1; pthread_mutex_unlock(&mk_mu);
    return (VkCommandBuffer)(uintptr_t)h;
}

// ---------------------------------------------------------------- stage 3: frame commands, descriptor sets, query pools
static mk_ev *mk_cmd(VkCommandBuffer cb, const char *fn, int op) {   // under mk_mu: a recording command buffer's new log entry
    mk_cb(cb, fn, 1); return mk_log(cb, op);
}
#define MK_H(x) ((uint64_t)(uintptr_t)(x))
// [ETERNAL 2.13] events (vkCmdSetEvent): a submitted buffer's events are set at once (the GPU passed them: mk_fence_hold keeps the fence pending,
// the model of "the point passed, the submit not finished"); mk_event_hold = 1: never set by the GPU (the fallback to the fence). The host
// may set / reset / read them; a reset of an event a buffer in flight sets is an error (VUID-vkResetEvent-event-03821 / -03822).
static void mk_events_exec(const mk_obj *cbo, VkCommandBuffer cb) {   // under mk_mu
    for (uint64_t seq = cbo->ev_first + 1; seq < mk_seq; seq++) {
        const mk_ev *e = mk_ev_at(seq);
        if (!e || e->cb != cb) continue;
        if (e->op == MK_E_END_CB) break;
        if (e->op != MK_E_SET_EVENT) continue;
        mk_obj *ev = mk_find(e->a[0], MK_EVENT);
        if (!ev) { mk_err("submit of a vkCmdSetEvent of a dead event"); continue; }
        ev->pend_seq = mk_sub_seq;
        if (mk_nblk) { ev->ev_defer = 1; continue; }   // [ETERNAL pres] behind a GPU wait: set when the queue moves on
        if (!mk_event_hold) { ev->signaled = 1; mk_events_set++; }
    }
}
VkResult vkCreateEvent(VkDevice d, const VkEventCreateInfo *ci, const VkAllocationCallbacks *a, VkEvent *out) {
    (void)a; (void)ci; mk_dev_check(d, "vkCreateEvent");
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_EVENT, &o); pthread_mutex_unlock(&mk_mu);
    *out = (VkEvent)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyEvent(VkDevice d, VkEvent e, const VkAllocationCallbacks *a) { (void)a; (void)d; if (e) mk_del(MK_H(e), MK_EVENT); }
VkResult vkGetEventStatus(VkDevice d, VkEvent e) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(e), MK_EVENT); VkResult r = VK_ERROR_DEVICE_LOST;
    if (!o) mk_err("vkGetEventStatus of a dead event"); else r = o->signaled ? VK_EVENT_SET : VK_EVENT_RESET;
    pthread_mutex_unlock(&mk_mu); return r;
}
// [ETERNAL pres] the blocks whose events are set go (in order); what they held finishes (fences / buffers / deferred events) unless mk_fence_hold
static void mk_unblock(void) {   // under mk_mu
    uint32_t k = 0;
    while (k < mk_nblk) { const mk_obj *ev = mk_find(mk_blk[k].ev, MK_EVENT); if (ev && !ev->signaled) break; k++; }
    if (!k) return;
    memmove(mk_blk, mk_blk + k, sizeof mk_blk[0] * (mk_nblk - k)); mk_nblk -= k;
    const uint64_t lim = mk_blk_lim();
    for (uint32_t i = 0; i < mk_nobj; i++) {
        mk_obj *o = mk_obj_tab[i];
        if (o->kind == MK_EVENT && o->ev_defer && o->pend_seq < lim) { o->ev_defer = 0; if (!mk_event_hold) { o->signaled = 1; mk_events_set++; } }
        if (!mk_fence_hold && (o->kind == MK_FENCE || o->kind == MK_CB) && o->pend_seq && o->pend_seq < lim) { o->pend_seq = 0; if (o->kind == MK_FENCE) o->signaled = 1; }
    }
}
VkResult vkSetEvent(VkDevice d, VkEvent e) { (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(e), MK_EVENT); if (o) { o->signaled = 1; mk_unblock(); } else mk_err("vkSetEvent of a dead event"); pthread_mutex_unlock(&mk_mu); return VK_SUCCESS; }
// [ETERNAL pres] vkCmdWaitEvents on events the host sets (the only use): srcStageMask HOST (VUID-vkCmdWaitEvents-srcStageMask-01158), outside a render
// pass (VUID-vkCmdWaitEvents-pEvents-01163), the host writes made visible (a memory barrier from HOST_WRITE); one event a call in this mock
void vkCmdWaitEvents(VkCommandBuffer cb, uint32_t n, const VkEvent *evs, VkPipelineStageFlags src, VkPipelineStageFlags dst, uint32_t nm, const VkMemoryBarrier *mb,
                     uint32_t nbb, const VkBufferMemoryBarrier *bb, uint32_t nib, const VkImageMemoryBarrier *ib) {
    (void)nbb; (void)bb; (void)nib; (void)ib;
    pthread_mutex_lock(&mk_mu);
    mk_obj *o = mk_find(MK_H(cb), MK_CB);
    int rp = 0;
    if (o) for (uint64_t q = o->ev_first + 1; q < mk_seq; q++) { const mk_ev *x = mk_ev_at(q); if (x && x->cb == cb) rp += x->op == MK_E_BEGIN_RP ? 1 : x->op == MK_E_END_RP ? -1 : 0; }
    if (rp > 0) mk_err("vkCmdWaitEvents of a host-set event inside a render pass");
    if (!(src & VK_PIPELINE_STAGE_HOST_BIT)) mk_err("vkCmdWaitEvents without VK_PIPELINE_STAGE_HOST_BIT in srcStageMask (a host-set event)");
    if (!nm || !(mb[0].srcAccessMask & VK_ACCESS_HOST_WRITE_BIT)) mk_err("vkCmdWaitEvents: host writes not made visible (no HOST_WRITE memory barrier)");
    if (n != 1) mk_err("mock: vkCmdWaitEvents of %u events", n);
    for (uint32_t i = 0; i < n; i++) {
        mk_ev *e = mk_cmd(cb, "vkCmdWaitEvents", MK_E_WAIT_EVENT); e->a[0] = MK_H(evs[i]); e->u[0] = src; e->u[1] = dst; e->u[2] = nm ? mb[0].srcAccessMask : 0;
        if (!mk_find(MK_H(evs[i]), MK_EVENT)) mk_err("vkCmdWaitEvents of a dead event");
        if (o) o->wait_ev = MK_H(evs[i]);
    }
    pthread_mutex_unlock(&mk_mu);
}
VkResult vkResetEvent(VkDevice d, VkEvent e) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(e), MK_EVENT);
    if (!o) mk_err("vkResetEvent of a dead event");
    else {
        for (uint32_t i = 0; i < mk_nobj; i++) { const mk_obj *c = mk_obj_tab[i]; if (c->kind == MK_CB && c->live && c->pend_seq && c->pend_seq >= o->pend_seq && o->pend_seq) { mk_err("vkResetEvent of an event a command buffer in flight sets"); break; } }
        for (uint32_t i = 0; i < mk_nblk; i++) if (mk_blk[i].ev == MK_H(e)) mk_err("vkResetEvent of an event the GPU waits on");   // [ETERNAL pres]
        o->signaled = 0;
    }
    pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
void vkCmdSetEvent(VkCommandBuffer cb, VkEvent ev, VkPipelineStageFlags st) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdSetEvent", MK_E_SET_EVENT); e->a[0] = MK_H(ev); e->u[0] = st;
    if (!mk_find(MK_H(ev), MK_EVENT)) mk_err("vkCmdSetEvent of a dead event");
    if (st & VK_PIPELINE_STAGE_HOST_BIT) mk_err("vkCmdSetEvent with the HOST stage");
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBeginRenderPass", MK_E_BEGIN_RP);
    e->a[0] = MK_H(bi->renderPass); e->a[1] = MK_H(bi->framebuffer); e->rect = bi->renderArea; e->u[0] = (uint32_t)c; e->u[1] = bi->clearValueCount;
    e->n = bi->clearValueCount > 12 ? 12 : bi->clearValueCount; if (e->n) memcpy(e->cv, bi->pClearValues, sizeof *e->cv * e->n);
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdEndRenderPass(VkCommandBuffer cb) { pthread_mutex_lock(&mk_mu); mk_cmd(cb, "vkCmdEndRenderPass", MK_E_END_RP); pthread_mutex_unlock(&mk_mu); }
// [P10]
static uint64_t mk_next_subpasses, mk_executes;
static uint64_t mk_store_none MK_U;   // [ETERNAL 5.3а] attachments of ended passes with a STORE_OP_NONE store (the validator's replay)
void vkCmdNextSubpass(VkCommandBuffer cb, VkSubpassContents c) { pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdNextSubpass", MK_E_NEXT_SUBPASS); e->u[0] = (uint32_t)c; mk_next_subpasses++; pthread_mutex_unlock(&mk_mu); }
void vkCmdExecuteCommands(VkCommandBuffer cb, uint32_t n, const VkCommandBuffer *list) {
    pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < n; i++) {
        mk_obj *o = mk_find((uint64_t)(uintptr_t)list[i], MK_CB);
        if (!o || o->cb_state != 2) mk_err("vkCmdExecuteCommands of a buffer that is not live and ended");
        mk_ev *e = mk_cmd(cb, "vkCmdExecuteCommands", MK_E_EXECUTE); e->a[0] = (uint64_t)(uintptr_t)list[i]; mk_executes++;
    }
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *ca, uint32_t nr, const VkClearRect *cr) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdClearAttachments", MK_E_CLEAR_ATT);
    e->n = n > 4 ? 4 : n; memcpy(e->ca, ca, sizeof *ca * e->n); e->u[0] = nr; memcpy(e->cr, cr, sizeof *cr * (nr > 2 ? 2 : nr));
    if (!n || !nr) mk_err("vkCmdClearAttachments with %u attachments / %u rects", n, nr);
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout l, const VkClearColorValue *v, uint32_t nr, const VkImageSubresourceRange *r) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdClearColorImage", MK_E_CLEAR_COLOR_IMG);
    e->a[0] = MK_H(img); e->l1 = l; e->cv[0].color = *v; e->r = r[0]; e->u[0] = nr; e->n = 1;
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdClearDepthStencilImage(VkCommandBuffer cb, VkImage img, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t nr, const VkImageSubresourceRange *r) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdClearDepthStencilImage", MK_E_CLEAR_DS_IMG);
    e->a[0] = MK_H(img); e->l1 = l; e->cv[0].depthStencil = *v; e->r = r[0]; e->u[0] = nr; e->n = 1;
    pthread_mutex_unlock(&mk_mu);
}
// (the warm-up's cache file, vkn_warm.c: no data in the mock)
VkResult vkGetPipelineCacheData(VkDevice d, VkPipelineCache c, size_t *n, void *data) {   // [ETERNAL 3.3] the model above
    (void)d; pthread_mutex_lock(&mk_mu);
    const int i = mk_pc_of((uint64_t)(uintptr_t)c);
    const size_t need = i < 0 ? 0 : 32 + 8 * (size_t)mk_pc[i].n; VkResult r = VK_SUCCESS;
    if (!data) { if (n) *n = need; }
    else if (i >= 0 && n && mk_pc_incomplete > 0) { mk_pc_incomplete--; *n = *n < need / 2 ? *n : need / 2; memset(data, 0, *n); r = VK_INCOMPLETE; }   // [Р12]
    else if (i >= 0 && n) {
        if (*n < need) r = VK_INCOMPLETE;
        else { uint8_t *b = (uint8_t *)data; const uint32_t hd[4] = {32, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, 0x5143, 0}; memcpy(b, hd, 16); memset(b + 16, 0, 16); b[16] = mk_uuid0;
               memcpy(b + 32, mk_pc[i].v, 8 * (size_t)mk_pc[i].n); *n = need; }
    } else if (n) *n = 0;
    pthread_mutex_unlock(&mk_mu); return r;
}
// (the DM_VK_NATIVE_DUMP debug aid of vkn_pass.c, which the tests never switch on, and the shadow cache's verify read-back) [stage 5.1 A5]
// logged only while the depth model is on (mk_depth_on): its replay writes the D16 texels of the region into the buffer's memory
static int mk_depth_on;
// [ETERNAL 5.8 2.12] mk_ds_aspects: the feedback rule per ASPECT (Vulkan's image subresources: a depth / stencil image's depth and stencil
// aspects are two) - a sampled depth view and a stencil write in one subpass is legal; and the depth content model also keeps the depth
// plane of D24_UNORM_S8_UINT images (16-bit, as D16; the stencil plane is not modelled: a stencil write changes no depth texel). 0 = as before.
static int mk_ds_aspects;
static int mk_img_on MK_U;   // [ETERNAL 2.12] the image content model: buffer <-> image copies executed by mk_xfer_exec (with mk_exec_xfer)
void vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkBuffer dst, uint32_t n, const VkBufferImageCopy *r) {
    if (mk_img_on && !mk_depth_on) {   // [ETERNAL 2.12]
        pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdCopyImageToBuffer", MK_E_COPY_IMG_BUF);
        e->a[0] = MK_H(src); e->a[1] = MK_H(dst); e->l0 = sl; e->n = n; e->u[2] = 0xffffffffu;   // (u[2] != 0: not the depth model's)
        memcpy(e->bic, r, sizeof *r * (n > 4 ? 4 : n));
        if (n > 4) mk_err("vkCmdCopyImageToBuffer: %u regions (the image model keeps 4)", n);
        pthread_mutex_unlock(&mk_mu); return;
    }
    if (!mk_depth_on) { (void)cb; (void)src; (void)sl; (void)dst; (void)n; (void)r; return; }
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdCopyImageToBuffer", MK_E_COPY_IMG_BUF);
    e->a[0] = MK_H(src); e->a[1] = MK_H(dst); e->l0 = sl; e->n = n;
    if (n) { e->off[0] = r[0].bufferOffset; e->rect.offset.x = r[0].imageOffset.x; e->rect.offset.y = r[0].imageOffset.y; e->rect.extent.width = r[0].imageExtent.width; e->rect.extent.height = r[0].imageExtent.height;
             e->u[0] = r[0].bufferRowLength; e->u[1] = r[0].imageSubresource.aspectMask; e->u[2] = r[0].imageSubresource.mipLevel; }
    if (n != 1) mk_err("vkCmdCopyImageToBuffer: %u regions (the depth model copies one)", n);
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdBlitImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n, const VkImageBlit *b, VkFilter f) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBlitImage", MK_E_BLIT_IMG);
    e->a[0] = MK_H(src); e->a[1] = MK_H(dst); e->l0 = sl; e->l1 = dl; e->n = n; memcpy(e->ib, b, sizeof *b * (n > 4 ? 4 : n)); e->filter = f;
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBindPipeline", MK_E_BIND_PIPE); e->u[0] = (uint32_t)bp; e->a[0] = MK_H(p); pthread_mutex_unlock(&mk_mu);
}
void vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *sets, uint32_t ndyn, const uint32_t *dyn) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBindDescriptorSets", MK_E_BIND_SETS);
    e->u[0] = (uint32_t)bp; e->a[0] = MK_H(l); e->u[1] = first; e->u[2] = n; e->a[1] = n ? MK_H(sets[0]) : 0;
    for (uint32_t k = 1; k < n && k < 3; k++) e->a[1 + k] = MK_H(sets[k]);   // [ETERNAL 2.3] sets first..first+n-1 (at most 3 at once, sets 0..3)
    if (!n || n > 3 || first + n > 4) mk_err("vkCmdBindDescriptorSets: sets %u..%u (the mock models sets 0..3, 3 at once)", first, first + n);
    if (ndyn > 16) mk_err("vkCmdBindDescriptorSets: %u dynamic offsets", ndyn);
    e->n = ndyn > 16 ? 16 : ndyn; if (e->n) memcpy(e->dyn, dyn, sizeof *dyn * e->n);
    if (mk_dyn_check) {   // [ETERNAL ubo 29.11] the dynamic offsets: set order, then binding order, then array element
        uint32_t q = 0;
        for (uint32_t k = 0; k < n && k < 3; k++) {
            mk_obj *so = mk_find(MK_H(sets[k]), MK_DSET); mk_obj *lo = so ? mk_any(MK_H(so->set_layout)) : NULL;
            if (!lo) continue;
            const VkDescriptorSetLayoutBinding *db[64]; uint32_t nd = 0;   // its dynamic bindings by number (the layout's own order may differ)
            for (uint32_t j = 0; j < lo->nb && nd < 64; j++)
                if (lo->b[j].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || lo->b[j].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
                    uint32_t p = nd++; while (p > 0 && db[p - 1]->binding > lo->b[j].binding) { db[p] = db[p - 1]; p--; }
                    db[p] = &lo->b[j];
                }
            for (uint32_t j = 0; j < nd; j++) {
                const VkDescriptorSetLayoutBinding *nx = db[j]; const int u = nx->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                for (uint32_t el = 0; el < nx->descriptorCount; el++, q++) {
                    if (q >= ndyn) { mk_err("vkCmdBindDescriptorSets: %u dynamic offsets, the sets need more", ndyn); goto dyn_done; }
                    const uint32_t al = u ? 64u : mk_ssbo_align ? mk_ssbo_align : 64u;
                    if (dyn[q] % al) mk_err("vkCmdBindDescriptorSets: dynamic offset %u (binding %u) not a multiple of %u", dyn[q], nx->binding, al);
                    const mk_dw *w = NULL; for (uint32_t t = 0; t < so->ndw; t++) if (so->dw[t].binding == nx->binding && so->dw[t].elem == el) w = &so->dw[t];
                    if (!w) { mk_err("vkCmdBindDescriptorSets: dynamic binding %u never written", nx->binding); continue; }
                    mk_obj *bo = mk_find(MK_H(w->buf), MK_BUFFER);
                    if (bo && w->range != VK_WHOLE_SIZE && w->off + dyn[q] + w->range > bo->size)
                        mk_err("vkCmdBindDescriptorSets: binding %u: offset %llu + dynamic %u + range %llu past the %llu-byte buffer", nx->binding, (unsigned long long)w->off, dyn[q], (unsigned long long)w->range, (unsigned long long)bo->size);
                }
            }
        }
        if (q != ndyn) mk_err("vkCmdBindDescriptorSets: %u dynamic offsets for %u dynamic descriptors", ndyn, q);
    dyn_done:;
    }
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *off) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBindVertexBuffers", MK_E_BIND_VB);
    e->u[0] = first; e->u[1] = n; if (n > 4) mk_err("vkCmdBindVertexBuffers: %u at once", n);
    for (uint32_t i = 0; i < n && i < 4; i++) { e->a[i] = MK_H(b[i]); e->off[i] = off[i]; }
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBindIndexBuffer", MK_E_BIND_IB); e->a[0] = MK_H(b); e->off[0] = off; e->u[0] = (uint32_t)t; pthread_mutex_unlock(&mk_mu);
}
void vkCmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdSetViewport", MK_E_VIEWPORT); e->u[0] = first; e->u[1] = n; e->vp = v[0]; pthread_mutex_unlock(&mk_mu);
}
void vkCmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *r) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdSetScissor", MK_E_SCISSOR); e->u[0] = first; e->u[1] = n; e->rect = r[0]; pthread_mutex_unlock(&mk_mu);
}
// [stage 4: queries] occlusion queries and VK_EXT_conditional_rendering, executed at record time like the timestamps: a draw adds
// mk_draw_samples to the active query unless the active predicate (read when the conditional block began) discards it; e->u[7] = 1
// marks a draw the predicate discarded. mk_cond_ext: vkGetDeviceProcAddr hands out the two entry points.
static uint32_t mk_draw_samples = 1; static int mk_cond_ext;
// [ETERNAL 5.20 V0] the active queries are the state of THEIR command buffer (Vulkan's rule): two buffers recorded at once (the pre-pass and
// OPAQUE of one frame) may each hold one; the first 64 buffers that begin one keep a slot (then slot 0 is shared, as before)
typedef struct { VkCommandBuffer cb; mk_obj *pool; uint32_t idx; int on; mk_obj *spool; uint32_t sidx; int son; } mk_qa_st;
static mk_qa_st mk_qas[64];
static mk_qa_st *mk_qa_of(VkCommandBuffer cb) {   // under mk_mu
    for (int i = 0; i < 64; i++) if (mk_qas[i].cb == cb) return &mk_qas[i];
    for (int i = 0; i < 64; i++) if (!mk_qas[i].cb) { mk_qas[i].cb = cb; return &mk_qas[i]; }
    return &mk_qas[0];
}
#define mk_q_pool (mk_qa_of(cb)->pool)
#define mk_q_idx (mk_qa_of(cb)->idx)
#define mk_q_on (mk_qa_of(cb)->on)
// [ETERNAL 5.20 V0] the active pipeline statistics query (one at a time, beside an occlusion one): a draw adds, in bit order of the five the
// fsprog census asks - input-assembly primitives 2, vertex invocations 6, clipping invocations 2, clipping primitives 2, fragment invocations
// 2 x mk_draw_samples (2 invocations a visible sample)
#define mk_qs_pool (mk_qa_of(cb)->spool)
#define mk_qs_idx (mk_qa_of(cb)->sidx)
#define mk_qs_on (mk_qa_of(cb)->son)
static uint64_t mk_cond_draws, mk_cond_discarded;
// [5.1b 30.11] the active conditional block is the state of ITS command buffer (Vulkan's rule): several threads record buffers at once
// (P3's chunks), each with its own blocks; the first 64 buffers that begin one keep a slot (then slot 0 is shared, as before)
typedef struct { VkCommandBuffer cb; int on, pass; } mk_cond_st;
static mk_cond_st mk_conds[64];
static mk_cond_st *mk_cond_of(VkCommandBuffer cb) {   // under mk_mu
    for (int i = 0; i < 64; i++) if (mk_conds[i].cb == cb) return &mk_conds[i];
    for (int i = 0; i < 64; i++) if (!mk_conds[i].cb) { mk_conds[i].cb = cb; return &mk_conds[i]; }
    return &mk_conds[0];
}
static void mk_q_draw(mk_ev *e) {   // under mk_mu
    const VkCommandBuffer cb = e->cb;   // [ETERNAL 5.20 V0] (the draw's buffer's queries)
    const mk_cond_st *cs = mk_cond_of(e->cb);
    if (cs->on) { mk_cond_draws++; if (!cs->pass) { e->u[7] = 1; mk_cond_discarded++; return; } }
    if (mk_q_on && mk_q_pool) mk_q_pool->qocc[mk_q_idx] += mk_draw_samples;
    if (mk_qs_on && mk_qs_pool) { static const uint64_t per[5] = {2, 6, 2, 2, 0}; uint64_t *v = mk_qs_pool->qsv + (size_t)mk_qs_idx * mk_qs_pool->qnstat;
                                  for (uint32_t k = 0; k < mk_qs_pool->qnstat && k < 5; k++) v[k] += k == 4 ? 2ull * mk_draw_samples : per[k]; }
}
void vkCmdBeginQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags fl) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBeginQuery", MK_E_BEGIN_Q); e->a[0] = MK_H(p); e->u[0] = q; e->u[1] = fl;
    { mk_obj *so = mk_find(MK_H(p), MK_QPOOL);   // [ETERNAL 5.20 V0] a pipeline statistics pool
      if (so && so->qnstat) {
          e->u[2] = 1;
          if (q >= so->size) mk_err("vkCmdBeginQuery: statistics query %u out of the pool", q);
          else if (mk_qs_on) mk_err("vkCmdBeginQuery: statistics query %u begun while %u is active", q, mk_qs_idx);
          else if (so->qst[q] != 1) mk_err("vkCmdBeginQuery: statistics query %u not reset (state %u)", q, so->qst[q]);
          else if (fl) mk_err("vkCmdBeginQuery: statistics query %u with flags %#x", q, fl);
          else { so->qst[q] = 2; memset(so->qsv + (size_t)q * so->qnstat, 0, 8ull * so->qnstat); mk_qs_pool = so; mk_qs_idx = q; mk_qs_on = 1; }
          pthread_mutex_unlock(&mk_mu); return;
      } }
    mk_obj *o = mk_find(MK_H(p), MK_QPOOL);
    if (!o || !o->qocclusion || q >= o->size) mk_err("vkCmdBeginQuery: bad pool / query %u", q);
    else if (mk_q_on) mk_err("vkCmdBeginQuery: query %u begun while query %u is active", q, mk_q_idx);
    else if (o->qst[q] != 1) mk_err("vkCmdBeginQuery: query %u not reset (state %u)", q, o->qst[q]);
    else { o->qst[q] = 2; o->qocc[q] = 0; mk_q_pool = o; mk_q_idx = q; mk_q_on = 1; }
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdEndQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdEndQuery", MK_E_END_Q); e->a[0] = MK_H(p); e->u[0] = q;
    { mk_obj *so = mk_find(MK_H(p), MK_QPOOL);   // [ETERNAL 5.20 V0]
      if (so && so->qnstat) {
          e->u[2] = 1;
          if (!mk_qs_on || mk_qs_pool != so || mk_qs_idx != q) mk_err("vkCmdEndQuery: statistics query %u is not the active one", q);
          else { so->qst[q] = 3; mk_qs_on = 0; }
          pthread_mutex_unlock(&mk_mu); return;
      } }
    mk_obj *o = mk_find(MK_H(p), MK_QPOOL);
    if (!o || !mk_q_on || mk_q_pool != o || mk_q_idx != q) mk_err("vkCmdEndQuery: query %u is not the active one", q);
    else { o->qst[q] = 3; mk_q_on = 0; e->u[1] = o->qocc[q]; }
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdCopyQueryPoolResults(VkCommandBuffer cb, VkQueryPool p, uint32_t first, uint32_t n, VkBuffer dst, VkDeviceSize off, VkDeviceSize stride, VkQueryResultFlags fl) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdCopyQueryPoolResults", MK_E_COPY_Q); e->a[0] = MK_H(p); e->a[1] = MK_H(dst); e->u[0] = first; e->u[1] = n;
    e->u[2] = (uint32_t)stride; e->u[3] = fl; e->off[0] = off;
    mk_obj *o = mk_find(MK_H(p), MK_QPOOL), *b = mk_find(MK_H(dst), MK_BUFFER);
    // [ETERNAL 2.6] 64-bit results (dstOffset / stride multiples of 8) and timestamp pools as well (VUIDs 00822 / 00823 / 00824)
    const uint64_t rs = (fl & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
    if (!o || first + n > o->size || !b || (off % rs) || (n > 1 && (stride < rs || stride % rs)) || off + stride * (n - 1) + rs > b->size) mk_err("vkCmdCopyQueryPoolResults: bad arguments");
    else for (uint32_t i = 0; i < n; i++) {
        if (!o->qocclusion) { const uint64_t v = o->qv[first + i]; if (!v) { mk_err("vkCmdCopyQueryPoolResults: timestamp %u never written", first + i); continue; } if (b->cpu) memcpy((uint8_t *)b->cpu + off + stride * i, &v, (size_t)rs); continue; }
        if (o->qst[first + i] != 3) { mk_err("vkCmdCopyQueryPoolResults: query %u is not available (state %u)%s", first + i, o->qst[first + i], (fl & VK_QUERY_RESULT_WAIT_BIT) ? ": the GPU would wait forever" : ""); continue; }
        const uint64_t v = o->qocc[first + i];
        if (b->cpu) memcpy((uint8_t *)b->cpu + off + stride * i, &v, (size_t)rs);
    }
    pthread_mutex_unlock(&mk_mu);
}
static void VKAPI_CALL mk_begin_cond(VkCommandBuffer cb, const VkConditionalRenderingBeginInfoEXT *bi) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdBeginConditionalRenderingEXT", MK_E_BEGIN_COND); e->a[0] = MK_H(bi->buffer); e->off[0] = bi->offset; e->u[0] = bi->flags;
    mk_obj *b = mk_find(MK_H(bi->buffer), MK_BUFFER); uint32_t v = 1;
    if (!b || !(b->usage & VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT) || bi->offset % 4 || bi->offset + 4 > b->size) mk_err("vkCmdBeginConditionalRenderingEXT: bad buffer / offset");
    else if (b->cpu) memcpy(&v, (const uint8_t *)b->cpu + bi->offset, 4);
    mk_cond_st *cs = mk_cond_of(cb);
    if (cs->on) mk_err("vkCmdBeginConditionalRenderingEXT: already active");
    cs->on = 1; cs->pass = (v != 0) != ((bi->flags & VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT) != 0); e->u[1] = v;
    pthread_mutex_unlock(&mk_mu);
}
static void VKAPI_CALL mk_end_cond(VkCommandBuffer cb) {
    pthread_mutex_lock(&mk_mu); mk_cmd(cb, "vkCmdEndConditionalRenderingEXT", MK_E_END_COND);
    mk_cond_st *cs = mk_cond_of(cb);
    if (!cs->on) mk_err("vkCmdEndConditionalRenderingEXT: not active");
    cs->on = 0; pthread_mutex_unlock(&mk_mu);
}
// [pool fix 2] VK_KHR_map_memory2 + VK_EXT_map_memory_placed (mk_placed_ext = 1: vkGetDeviceProcAddr hands both out). A placed map moves the
// memory's host backing to the address (mremap: MAP_FIXED semantics, whatever was there is gone; the bound buffers follow); mk_placed_extra =
// bytes the "driver" maps beyond the page-rounded size (a kernel rounding allocations up: the pool's probe must refuse). Unmap with
// VK_MEMORY_UNMAP_RESERVE_BIT_EXT moves the backing away and leaves PROT_NONE behind; vkFreeMemory of a placed mapping unmaps it there
// (Turnip: munmap(bo->map)).
static int mk_placed_ext MK_U; static uint64_t mk_placed_extra MK_U, mk_placed_maps MK_U, mk_placed_unmaps MK_U;
static void mk_rebind_cpu(uint64_t m, void *cpu) { for (uint32_t i = 0; i < mk_nobj; i++) { mk_obj *b = mk_obj_tab[i]; if (b->kind == MK_BUFFER && b->live && b->bound == m) b->cpu = cpu; } }
static VkResult VKAPI_CALL mk_map2(VkDevice d, const VkMemoryMapInfoKHR *mi, void **pp) {
    (void)d; pthread_mutex_lock(&mk_mu); const uint64_t h = (uint64_t)(uintptr_t)mi->memory; mk_obj *om = mk_find(h, MK_MEMORY); VkResult r = VK_SUCCESS; *pp = NULL;
    void *at = NULL; typedef struct { VkStructureType t; const void *n; void *a; } placed_info;
    for (const VkBaseInStructure *s = (const VkBaseInStructure *)mi->pNext; s; s = s->pNext) if ((int)s->sType == 1000272002) at = ((const placed_info *)s)->a;
    if (!om || !om->cpu || om->mapped || !om->mmap_len) { mk_err("vkMapMemory2KHR: bad arguments"); r = VK_ERROR_MEMORY_MAP_FAILED; }
    else if (!(mi->flags & 1)) { om->mapped = 1; *pp = (uint8_t *)om->cpu + mi->offset; }
    else if (!at || mi->offset || mi->size != VK_WHOLE_SIZE || ((uintptr_t)at & 4095)) { mk_err("vkMapMemory2KHR: bad placed map"); r = VK_ERROR_MEMORY_MAP_FAILED; }
    else {
        if (mk_placed_extra) { void *g = mremap(om->cpu, (size_t)om->mmap_len, (size_t)(om->mmap_len + mk_placed_extra), MREMAP_MAYMOVE);
                               if (g == MAP_FAILED) r = VK_ERROR_MEMORY_MAP_FAILED; else { om->cpu = g; om->mmap_len += mk_placed_extra; mk_rebind_cpu(h, g); } }
        void *p = r ? MAP_FAILED : mremap(om->cpu, (size_t)om->mmap_len, (size_t)om->mmap_len, MREMAP_MAYMOVE | MREMAP_FIXED, at);
        if (p != at) { mk_err("vkMapMemory2KHR: placed mremap failed"); r = VK_ERROR_MEMORY_MAP_FAILED; }
        else { om->cpu = at; om->mapped = 1; om->placed = 1; mk_rebind_cpu(h, at); mk_placed_maps++; *pp = at; }
    }
    pthread_mutex_unlock(&mk_mu); return r;
}
static VkResult VKAPI_CALL mk_unmap2(VkDevice d, const VkMemoryUnmapInfoKHR *ui) {
    (void)d; pthread_mutex_lock(&mk_mu); const uint64_t h = (uint64_t)(uintptr_t)ui->memory; mk_obj *om = mk_find(h, MK_MEMORY); VkResult r = VK_SUCCESS;
    if (!om || !om->mapped) { mk_err("vkUnmapMemory2KHR: not mapped"); r = VK_ERROR_MEMORY_MAP_FAILED; }
    else if (om->placed) {
        void *dst = mmap(NULL, (size_t)om->mmap_len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        void *p = dst == MAP_FAILED ? MAP_FAILED : mremap(om->cpu, (size_t)om->mmap_len, (size_t)om->mmap_len, MREMAP_MAYMOVE | MREMAP_FIXED, dst);
        if (p != dst) { mk_err("vkUnmapMemory2KHR: mremap failed"); r = VK_ERROR_MEMORY_MAP_FAILED; }
        else { if (ui->flags & 1) mmap(om->cpu, (size_t)om->mmap_len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
               mk_rebind_cpu(h, dst); om->cpu = dst; om->placed = 0; om->mapped = 0; mk_placed_unmaps++; }
    } else om->mapped = 0;
    pthread_mutex_unlock(&mk_mu); return r;
}
static VkResult VKAPI_CALL mk_get_fd(VkDevice d, const VkMemoryGetFdInfoKHR *gi, int *fd) {   // [3.4]
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *om = mk_find((uint64_t)(uintptr_t)gi->memory, MK_MEMORY); VkResult r = VK_SUCCESS; *fd = -1;
    if (mk_fd_fail > 0) { mk_fd_fail--; r = VK_ERROR_TOO_MANY_OBJECTS; }
    else if (!om || !om->xfd1 || gi->handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) { mk_err("vkGetMemoryFdKHR: not an exported memory"); r = VK_ERROR_INVALID_EXTERNAL_HANDLE; }
    else { *fd = dup(om->xfd1 - 1); mk_fd_gets++; }
    pthread_mutex_unlock(&mk_mu); return r;
}
// [ETERNAL 5.15c 30.11] mk_bda_ext: vkGetBufferDeviceAddress - a buffer's address = (its object index + 1) << 32 (so an address's low 32 bits
// are its offset in the buffer); a buffer made without SHADER_DEVICE_ADDRESS usage is an error
static int mk_bda_ext;
static VkDeviceAddress mk_gbda(VkDevice d, const VkBufferDeviceAddressInfo *bi) {
    (void)d; VkDeviceAddress a = 0;
    pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)bi->buffer, MK_BUFFER);
    if (!o) mk_err("vkGetBufferDeviceAddress: not a live buffer");
    else if (!(o->usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)) mk_err("vkGetBufferDeviceAddress: a buffer without SHADER_DEVICE_ADDRESS usage");
    else a = (((uint64_t)(uintptr_t)bi->buffer - MK_BASE) / MK_STEP + 1) << 32;
    pthread_mutex_unlock(&mk_mu); return a;
}
PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d, const char *name) {
    mk_dev_check(d, "vkGetDeviceProcAddr");
    if (mk_bda_ext && (!strcmp(name, "vkGetBufferDeviceAddress") || !strcmp(name, "vkGetBufferDeviceAddressKHR"))) return (PFN_vkVoidFunction)mk_gbda;   // [5.15c]
    if (mk_fd_ext && !strcmp(name, "vkGetMemoryFdKHR")) return (PFN_vkVoidFunction)mk_get_fd;   // [3.4]
    if (mk_placed_ext && !strcmp(name, "vkMapMemory2KHR")) return (PFN_vkVoidFunction)mk_map2;     // [pool fix 2]
    if (mk_placed_ext && !strcmp(name, "vkUnmapMemory2KHR")) return (PFN_vkVoidFunction)mk_unmap2;
    if (mk_dic_fn && !strcmp(name, "vkCmdDrawIndexedIndirectCountKHR")) return mk_dic_fn;   // [5.4б 30.11]
    if (mk_cond_ext && !strcmp(name, "vkCmdBeginConditionalRenderingEXT")) return (PFN_vkVoidFunction)mk_begin_cond;
    if (mk_cond_ext && !strcmp(name, "vkCmdEndConditionalRenderingEXT")) return (PFN_vkVoidFunction)mk_end_cond;
    if (!mk_no_events) {   // [ETERNAL 2.13] the event entry points (core 1.0; route B fetches them here, libdm.so's trampolines lack them)
        if (!strcmp(name, "vkCreateEvent")) return (PFN_vkVoidFunction)vkCreateEvent;
        if (!strcmp(name, "vkDestroyEvent")) return (PFN_vkVoidFunction)vkDestroyEvent;
        if (!strcmp(name, "vkResetEvent")) return (PFN_vkVoidFunction)vkResetEvent;
        if (!strcmp(name, "vkGetEventStatus")) return (PFN_vkVoidFunction)vkGetEventStatus;
        if (!strcmp(name, "vkCmdSetEvent")) return (PFN_vkVoidFunction)vkCmdSetEvent;
        if (!strcmp(name, "vkCmdWaitEvents")) return (PFN_vkVoidFunction)vkCmdWaitEvents;   // [ETERNAL pres]
        if (!strcmp(name, "vkSetEvent")) return (PFN_vkVoidFunction)vkSetEvent;
    }
    return NULL;
}
// [/stage 4: queries]
void vkCmdDraw(VkCommandBuffer cb, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDraw", MK_E_DRAW); e->u[0] = vc; e->u[1] = ic; e->u[2] = fv; e->u[3] = fi; mk_q_draw(e);
    if (mk_jr_on) e->jh = mk_jr_draw(cb, e, 0);   // [stage 5.5]
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdDrawIndexed(VkCommandBuffer cb, uint32_t ic, uint32_t inst, uint32_t fi, int32_t vo, uint32_t finst) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDrawIndexed", MK_E_DRAW_IDX);
    e->u[0] = ic; e->u[1] = inst; e->u[2] = fi; e->u[3] = (uint32_t)vo; e->u[4] = finst; mk_q_draw(e);
    if (mk_jr_on) e->jh = mk_jr_draw(cb, e, 1);   // [stage 5.5]
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdDispatch", MK_E_DISPATCH); e->u[0] = x; e->u[1] = y; e->u[2] = z; pthread_mutex_unlock(&mk_mu);
}
// [stage 4: GPU BC route] buffer copies (a[0] source, a[1] destination, off[0..2] source offset / destination offset / size; the source
// bytes stay readable through mk_buf_cpu while the source block lives), push constants (u[0..3] the first four words, u[4] offset, u[5] size)
void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *r) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdCopyBuffer", MK_E_COPY_BUF);
    mk_obj *os = mk_find(MK_H(src), MK_BUFFER), *od = mk_find(MK_H(dst), MK_BUFFER);
    if (!os || !od) mk_err("vkCmdCopyBuffer: dead buffer");
    if (n != 1) mk_err("vkCmdCopyBuffer: %u regions (the backend copies one)", n);
    if (os && r[0].srcOffset + r[0].size > os->size) mk_err("vkCmdCopyBuffer: source range outside the buffer");
    if (od && r[0].dstOffset + r[0].size > od->size) mk_err("vkCmdCopyBuffer: destination range outside the buffer");
    e->a[0] = MK_H(src); e->a[1] = MK_H(dst); e->off[0] = r[0].srcOffset; e->off[1] = r[0].dstOffset; e->off[2] = r[0].size; e->n = n;
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t off, uint32_t size, const void *v) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdPushConstants", MK_E_PUSH);
    if (!mk_find(MK_H(l), MK_PL)) mk_err("vkCmdPushConstants: dead pipeline layout");
    { mk_obj *pl = mk_find(MK_H(l), MK_PL);   // [ETERNAL 3.7] the rules of vkCmdPushConstants: every byte x stage in a range of the layout, and every
      if (pl) for (uint32_t b = off; b < off + size; b++) {   // range overlapping a byte has all its stages in stageFlags
          VkShaderStageFlags have = 0;
          for (uint32_t k = 0; k < pl->npcr; k++) if (b >= pl->pcr[k].offset && b < pl->pcr[k].offset + pl->pcr[k].size) {
              have |= pl->pcr[k].stageFlags;
              if ((pl->pcr[k].stageFlags & st) != pl->pcr[k].stageFlags) { mk_err("vkCmdPushConstants: byte %u lies in a range of stages %#x, stageFlags %#x lacks some", b, pl->pcr[k].stageFlags, st); b = off + size; break; }
          }
          if (b < off + size && (have & st) != st) { mk_err("vkCmdPushConstants: byte %u of stages %#x outside the layout's ranges (%#x)", b, st, have); break; }
      }
      if ((off & 3) || (size & 3) || !size) mk_err("vkCmdPushConstants: offset %u size %u not multiples of 4", off, size); }
    e->u[6] = st; e->a[0] = MK_H(l); e->u[4] = off; e->u[5] = size; memcpy(e->u, v, size < 16 ? size : 16);
    memcpy(e->pcx, v, size < sizeof e->pcx ? size : sizeof e->pcx);   // [ETERNAL 2.12]
    pthread_mutex_unlock(&mk_mu);
}
// [ETERNAL pool] vkCmdFillBuffer (logged), the flush / invalidate counters, the transfer execution of mk_exec_xfer
void vkCmdFillBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize off, VkDeviceSize size, uint32_t data) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdFillBuffer", MK_E_FILL_BUF);
    mk_obj *od = mk_find(MK_H(dst), MK_BUFFER);
    if (!od) mk_err("vkCmdFillBuffer: dead buffer");
    else if ((off & 3) || (size != VK_WHOLE_SIZE && ((size & 3) || off + size > od->size))) mk_err("vkCmdFillBuffer: bad range");
    e->a[0] = MK_H(dst); e->off[0] = off; e->off[1] = size == VK_WHOLE_SIZE && od ? od->size - off : size; e->u[0] = data;
    pthread_mutex_unlock(&mk_mu);
}
VkResult vkFlushMappedMemoryRanges(VkDevice d, uint32_t n, const VkMappedMemoryRange *r) {
    mk_dev_check(d, "vkFlushMappedMemoryRanges"); pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < n; i++) { mk_obj *o = mk_find(MK_H(r[i].memory), MK_MEMORY); if (!o || !o->mapped) mk_err("flush of memory that is not mapped");
        else if (r[i].size != VK_WHOLE_SIZE && r[i].offset + r[i].size > o->size) mk_err("flush range outside the memory"); }
    mk_flushes += (int)n; pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
VkResult vkInvalidateMappedMemoryRanges(VkDevice d, uint32_t n, const VkMappedMemoryRange *r) {
    (void)r; mk_dev_check(d, "vkInvalidateMappedMemoryRanges"); pthread_mutex_lock(&mk_mu); mk_invalidates += (int)n; pthread_mutex_unlock(&mk_mu); return VK_SUCCESS;
}
// [2.11] a buffer the mk_alias_stale model reads as zeros (under mk_mu)
static int mk_alias_reads_stale(const mk_obj *b) {
    if (!mk_alias_stale || !b || !b->bind_idx) return 0;
    const mk_obj *m = mk_find(b->bound, MK_MEMORY);
    const int ex = m && m->exportable;
    return mk_alias_stale == 2 ? !ex : mk_alias_stale == 4 ? ex && m->mem_type < mk_mem_n && (mk_mem_fl[m->mem_type] & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : 1;
}
// [2.11] compute dispatches the mock can run: the pool self-test shader of dm/gfx/vkn/vkn_pool_st.c (its words from vkn_pool_st_spv, weak:
// absent = not linked): o[i] = u[i] for i < nu (the uniform block, binding 0), o[nu + i] = s[i] for i < ns (the storage buffer, binding 1).
const uint32_t *vkn_pool_st_spv(size_t *words) __attribute__((weak));
static const mk_dw *mk_dw_of(const mk_obj *set, uint32_t binding) { for (uint32_t i = 0; set && i < set->ndw; i++) if (set->dw[i].binding == binding && !set->dw[i].elem) return &set->dw[i]; return NULL; }
static void mk_cs_exec(uint64_t pipe, uint64_t set, const uint32_t pc[4], const uint32_t grid[3]) {   // under mk_mu
    const mk_obj *p = mk_find(pipe, MK_PIPE), *ds = mk_find(set, MK_DSET);
    const mk_obj *m = p && p->compute ? mk_find(MK_H(p->cs_module), MK_SMOD) : NULL;
    if (!m || !ds || !vkn_pool_st_spv) return;
    size_t n = 0; const uint32_t *w = vkn_pool_st_spv(&n); uint64_t x = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) x = (x ^ w[i]) * 1099511628211ull;
    if (x != m->code_hash) return;
    const mk_dw *du = mk_dw_of(ds, 0), *dsb = mk_dw_of(ds, 1), *dout = mk_dw_of(ds, 2);
    const mk_obj *bu = du ? mk_find(MK_H(du->buf), MK_BUFFER) : NULL, *bs = dsb ? mk_find(MK_H(dsb->buf), MK_BUFFER) : NULL, *bo = dout ? mk_find(MK_H(dout->buf), MK_BUFFER) : NULL;
    if (!bu || !bs || !bo || !bu->cpu || !bs->cpu || !bo->cpu) { mk_err("pool self-test dispatch: a binding without host memory"); return; }
    const uint32_t nu = pc[0], ns = pc[1], inv = grid[0] * grid[1] * grid[2] * 64;
    if ((uint64_t)nu * 4 > du->range || (uint64_t)ns * 4 > dsb->range || ((uint64_t)nu + ns) * 4 > dout->range) { mk_err("pool self-test dispatch: ranges too small"); return; }
    const uint32_t *u = (const uint32_t *)((const uint8_t *)bu->cpu + du->off), *sb = (const uint32_t *)((const uint8_t *)bs->cpu + dsb->off);
    uint32_t *o = (uint32_t *)((uint8_t *)bo->cpu + dout->off);
    const int su = mk_gpu_stale || mk_alias_reads_stale(bu), ss = mk_gpu_stale || mk_alias_reads_stale(bs);
    for (uint32_t i = 0; i < inv; i++) { if (i < nu) o[i] = su ? 0 : u[i]; if (i < ns) o[nu + i] = ss ? 0 : sb[i]; }
    mk_cs_runs++;
}
// [ETERNAL 2.12] the image content model (mk_img_on): texel block bytes / size of a colour format the tests use (0 = not modelled), the
// byte offset of a subresource inside mk_obj.ipx (layer-major, levels inside; tight rows of blocks, slices after each other)
static MK_U int mk_fmt_blk(VkFormat f, uint32_t *bw, uint32_t *bh) {
    *bw = *bh = 1;
    switch (f) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: return 1;
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: return 2;
        case VK_FORMAT_R8G8B8_UNORM: return 3;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R16G16_SFLOAT: return 4;
        case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R32G32_SFLOAT: return 8;
        case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: return 16;
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC4_UNORM_BLOCK: *bw = *bh = 4; return 8;
        case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC5_UNORM_BLOCK: case VK_FORMAT_BC7_UNORM_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK: case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
        case VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK: *bw = *bh = 4; return 16;   // [bcx 3.12] (SFLOAT)
        default: break;
    }
    if (mk_fmt_astc(f)) {   // [ETERNAL 2.12b] every ASTC block size, UNORM and sRGB (the order of VkFormat = NVN's 0x79..)
        static const uint8_t d[14][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
        const int k = ((int)f - (int)VK_FORMAT_ASTC_4x4_UNORM_BLOCK) / 2; *bw = d[k][0]; *bh = d[k][1]; return 16;
    }
    return 0;
}
static MK_U uint64_t mk_img_sub(const mk_obj *im, uint32_t level, uint32_t layer, uint32_t *row, uint32_t *rows, uint32_t *slices) {
    uint32_t bw, bh; const int bpb = mk_fmt_blk(im->ici.format, &bw, &bh); uint64_t off = 0;
    for (uint32_t ly = 0; ly < im->ici.arrayLayers; ly++)
        for (uint32_t lv = 0; lv < im->ici.mipLevels; lv++) {
            const uint32_t w = im->ici.extent.width >> lv ? im->ici.extent.width >> lv : 1, h = im->ici.extent.height >> lv ? im->ici.extent.height >> lv : 1;
            const uint32_t d = im->ici.imageType == VK_IMAGE_TYPE_3D ? (im->ici.extent.depth >> lv ? im->ici.extent.depth >> lv : 1) : 1;
            const uint32_t r = (w + bw - 1) / bw * (uint32_t)bpb, n = (h + bh - 1) / bh;
            if (ly == layer && lv == level) { if (row) *row = r; if (rows) *rows = n; if (slices) *slices = d; return off; }
            off += (uint64_t)r * n * d;
        }
    if (row) *row = 0;
    if (rows) *rows = 0;
    if (slices) *slices = 0;
    return off;   // (= the whole size for a level / layer out of range)
}
static void mk_img_copy(const mk_ev *e, int to_image) {   // under mk_mu, at the submit (mk_xfer_exec)
    mk_obj *im = mk_find(e->a[0], MK_IMAGE), *b = mk_find(e->a[1], MK_BUFFER);
    if (!im || !b || !b->cpu) return;
    uint32_t bw, bh; const int bpb = mk_fmt_blk(im->ici.format, &bw, &bh);
    if (!bpb) { mk_err("image model: format %d is not modelled", (int)im->ici.format); return; }
    if (!im->ipx) { im->ipx_n = mk_img_sub(im, im->ici.mipLevels, 0, NULL, NULL, NULL); im->ipx = (uint8_t *)calloc(1, im->ipx_n ? im->ipx_n : 1); }
    for (uint32_t i = 0; i < e->n && i < 4; i++) {
        const VkBufferImageCopy *c = &e->bic[i];
        for (uint32_t L = 0; L < c->imageSubresource.layerCount; L++) {
            const uint32_t layer = c->imageSubresource.baseArrayLayer + L; uint32_t row, rows, sl;
            const uint64_t so = mk_img_sub(im, c->imageSubresource.mipLevel, layer, &row, &rows, &sl);
            if (!row) { mk_err("image model: copy outside the image"); continue; }
            const uint32_t bx0 = (uint32_t)c->imageOffset.x / bw, by0 = (uint32_t)c->imageOffset.y / bh, nbx = (c->imageExtent.width + bw - 1) / bw, nby = (c->imageExtent.height + bh - 1) / bh;
            const uint64_t brow = (uint64_t)(c->bufferRowLength ? (c->bufferRowLength + bw - 1) / bw : nbx) * (uint64_t)bpb;
            const uint64_t bimg = brow * (c->bufferImageHeight ? (c->bufferImageHeight + bh - 1) / bh : nby);
            for (uint32_t z = 0; z < c->imageExtent.depth; z++)
                for (uint32_t y = 0; y < nby; y++) {
                    const uint64_t bo = c->bufferOffset + (uint64_t)(L * c->imageExtent.depth + z) * bimg + y * brow;
                    const uint64_t io = so + ((uint64_t)(c->imageOffset.z + z) * rows + by0 + y) * row + (uint64_t)bx0 * bpb, n = (uint64_t)nbx * bpb;
                    if (bo + n > b->size || io + n > im->ipx_n || by0 + y >= rows || (uint32_t)c->imageOffset.z + z >= sl) { mk_err("image model: copy region outside the buffer / image"); continue; }
                    if (to_image) memcpy(im->ipx + io, (uint8_t *)b->cpu + bo, n); else memcpy((uint8_t *)b->cpu + bo, im->ipx + io, n);
                }
        }
    }
}
// [ETERNAL 2.12] a compute dispatch the TEST runs on the CPU: the shader module's FNV-1a hash, the bound set, the first 64 push bytes, the grid
int mk_cs_user(uint64_t code_hash, const mk_obj *set, const uint32_t pc[16], const uint32_t grid[3]) __attribute__((weak));
static uint32_t mk_cs_spec0 MK_U, mk_cs_spec1 MK_U;   // [ETERNAL 4.3] the dispatching pipeline's first (second: [bcx 3.12]) specialization word, while mk_cs_user runs
static void mk_xfer_exec(const mk_obj *cbo, VkCommandBuffer cb) {   // under mk_mu, at the submit
    uint64_t cpipe = 0, cset = 0; uint32_t pc[4] = {0, 0, 0, 0}, pcx[16] = {0};   // [2.11] the compute state of the replay; [2.12] pcx
    for (uint64_t q = cbo->ev_first; q < mk_seq; q++) {
        const mk_ev *e = mk_ev_at(q); if (!e || e->cb != cb) continue;
        if (e->op == MK_E_BIND_PIPE && e->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE) cpipe = e->a[0];
        else if (e->op == MK_E_BIND_SETS && e->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE) cset = e->a[1];
        else if (e->op == MK_E_PUSH && !e->u[4] && (e->u[6] & VK_SHADER_STAGE_COMPUTE_BIT)) { memcpy(pc, e->u, sizeof pc); memcpy(pcx, e->pcx, sizeof pcx); }   // [ETERNAL 3.7] (a graphics push is not the dispatch's)
        else if (e->op == MK_E_DISPATCH) {
            mk_cs_exec(cpipe, cset, pc, e->u);
            if (mk_cs_user) {   // [2.12]
                const mk_obj *p = mk_find(cpipe, MK_PIPE), *m = p && p->compute ? mk_any(MK_H(p->cs_module)) : NULL, *ds = mk_find(cset, MK_DSET);   // (the module may be destroyed after the pipeline: legal)
                if (m && ds) { mk_cs_spec0 = p->cs_spec0; mk_cs_spec1 = p->cs_spec1; mk_cs_user(m->code_hash, ds, pcx, e->u); }
            }
        }
        if (mk_img_on && e->op == MK_E_COPY_BUF_IMG) mk_img_copy(e, 1);   // [2.12]
        if (mk_img_on && !mk_depth_on && e->op == MK_E_COPY_IMG_BUF) mk_img_copy(e, 0);
        if (e->op == MK_E_COPY_BUF) {
            mk_obj *s = mk_find(e->a[0], MK_BUFFER), *t = mk_find(e->a[1], MK_BUFFER);
            if (!s || !t || !s->cpu || !t->cpu) continue;
            if (mk_gpu_stale || (mk_alias_stale != 3 && mk_alias_reads_stale(s))) memset((uint8_t *)t->cpu + e->off[1], 0, (size_t)e->off[2]);
            else memmove((uint8_t *)t->cpu + e->off[1], (const uint8_t *)s->cpu + e->off[0], (size_t)e->off[2]);
        } else if (e->op == MK_E_FILL_BUF) {
            mk_obj *t = mk_find(e->a[0], MK_BUFFER);
            if (!t || !t->cpu || mk_gpu_stale) continue;
            uint32_t *w = (uint32_t *)((uint8_t *)t->cpu + e->off[0]);
            for (uint64_t i = 0; i < e->off[1] / 4; i++) w[i] = e->u[0];
        }
    }
}
static MK_U const uint8_t *mk_buf_cpu(VkBuffer b) { pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(b), MK_BUFFER); pthread_mutex_unlock(&mk_mu); return o ? (const uint8_t *)o->cpu : NULL; }
static int mk_img_props_fail;   // vkGetPhysicalDeviceImageFormatProperties reports VK_ERROR_FORMAT_NOT_SUPPORTED
VkResult vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice p, VkFormat f, VkImageType t, VkImageTiling tl, VkImageUsageFlags u, VkImageCreateFlags fl,
                                                  VkImageFormatProperties *o) {
    (void)f; (void)t; (void)tl; (void)u; (void)fl; if (p != MK_PHYS) mk_err("image format properties of %p", (void *)p);
    memset(o, 0, sizeof *o);
    if (mk_img_props_fail) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    o->maxExtent = (VkExtent3D){16384, 16384, 1}; o->maxMipLevels = 15; o->maxArrayLayers = 2048; o->sampleCounts = VK_SAMPLE_COUNT_1_BIT; o->maxResourceSize = 1ull << 32;
    return VK_SUCCESS;
}
void vkUnmapMemory(VkDevice d, VkDeviceMemory m) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *om = mk_find(MK_H(m), MK_MEMORY);
    if (!om || !om->mapped) mk_err("vkUnmapMemory: memory not mapped"); else om->mapped = 0;
    pthread_mutex_unlock(&mk_mu);
}
VkResult vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    (void)a; mk_dev_check(d, "vkCreateShaderModule");
    if (!ci->codeSize || ci->codeSize % 4 || !ci->pCode || ci->pCode[0] != 0x07230203u) mk_err("vkCreateShaderModule: not SPIR-V (%zu bytes)", ci->codeSize);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_SMOD, &o); o->size = ci->codeSize;
    { uint64_t x = 1469598103934665603ull; for (size_t i = 0; ci->pCode && i < ci->codeSize / 4; i++) x = (x ^ ci->pCode[i]) * 1099511628211ull; o->code_hash = x; }   // [2.11]
    for (size_t i = 5; ci->pCode && i < ci->codeSize / 4;) { const uint32_t wc = ci->pCode[i] >> 16; if (!wc) break; if ((ci->pCode[i] & 0xffff) == 59 && wc >= 4 && i + 3 < ci->codeSize / 4 && ci->pCode[i + 3] == 9) o->pcvar = 1; i += wc; }   // [ETERNAL 3.7]
    pthread_mutex_unlock(&mk_mu);
    *out = (VkShaderModule)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del(MK_H(m), MK_SMOD); }
VkResult vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *out) {
    (void)a; mk_dev_check(d, "vkCreateQueryPool");
    const int occ = ci->queryType == VK_QUERY_TYPE_OCCLUSION;   // [stage 4: queries]
    const int stp = ci->queryType == VK_QUERY_TYPE_PIPELINE_STATISTICS;   // [ETERNAL 5.20 V0]
    if (stp && !ci->pipelineStatistics) mk_err("vkCreateQueryPool: statistics pool without statistics");
    if ((ci->queryType != VK_QUERY_TYPE_TIMESTAMP || ci->queryCount > 65536 || !ci->queryCount) && !((occ || stp) && ci->queryCount && ci->queryCount <= 4096)) mk_err("vkCreateQueryPool: type %d count %u", (int)ci->queryType, ci->queryCount);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_QPOOL, &o); o->size = ci->queryCount; o->qv = (uint64_t *)calloc(ci->queryCount ? ci->queryCount : 1, 8);   // [2.8]
    if (occ) { o->qocclusion = 1; o->qocc = (uint32_t *)calloc(ci->queryCount, 4); o->qst = (uint8_t *)calloc(ci->queryCount, 1); }
    if (stp) { o->qnstat = (uint32_t)__builtin_popcount(ci->pipelineStatistics); o->qsv = (uint64_t *)calloc((size_t)ci->queryCount * o->qnstat, 8); o->qst = (uint8_t *)calloc(ci->queryCount, 1); }   // [ETERNAL 5.20 V0]
    pthread_mutex_unlock(&mk_mu);
    *out = (VkQueryPool)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyQueryPool(VkDevice d, VkQueryPool p, const VkAllocationCallbacks *a) { (void)a; (void)d; mk_del(MK_H(p), MK_QPOOL); }
void vkCmdResetQueryPool(VkCommandBuffer cb, VkQueryPool p, uint32_t first, uint32_t n) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdResetQueryPool", MK_E_RESET_QP); e->a[0] = MK_H(p); e->u[0] = first; e->u[1] = n;
    mk_obj *o = mk_find(MK_H(p), MK_QPOOL);
    if (!o || first + n > o->size) mk_err("vkCmdResetQueryPool: bad pool / range");
    else if (o->qocclusion) {   // [stage 4: queries]
        for (uint32_t i = 0; i < n; i++) { if (o->qst[first + i] == 2) mk_err("vkCmdResetQueryPool: query %u is active", first + i); o->qocc[first + i] = 0; o->qst[first + i] = 1; }
    } else if (o->qnstat) {   // [ETERNAL 5.20 V0]
        for (uint32_t i = 0; i < n; i++) { if (o->qst[first + i] == 2) mk_err("vkCmdResetQueryPool: statistics query %u is active", first + i); o->qst[first + i] = 1; }
    } else for (uint32_t i = 0; i < n; i++) o->qv[first + i] = 0;
    pthread_mutex_unlock(&mk_mu);
}
void vkCmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits st, VkQueryPool p, uint32_t q) {
    pthread_mutex_lock(&mk_mu); mk_ev *e = mk_cmd(cb, "vkCmdWriteTimestamp", MK_E_TIMESTAMP); e->a[0] = MK_H(p); e->u[0] = q; e->u[1] = (uint32_t)st;
    mk_obj *o = mk_find(MK_H(p), MK_QPOOL);
    if (!o || q >= o->size) mk_err("vkCmdWriteTimestamp: bad pool / query"); else { o->qv[q] = (mk_ts_clock += 1000); e->a[1] = o->qv[q]; }   // (written at record time: the mock GPU runs as recorded)
    pthread_mutex_unlock(&mk_mu);
}
VkResult vkGetQueryPoolResults(VkDevice d, VkQueryPool p, uint32_t first, uint32_t n, size_t sz, void *data, VkDeviceSize stride, VkQueryResultFlags fl) {
    (void)d; pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(p), MK_QPOOL); VkResult r = VK_SUCCESS;
    if (!o || first + n > o->size || !(fl & VK_QUERY_RESULT_64_BIT) || stride < 8 || sz < stride * (n - 1) + 8) { mk_err("vkGetQueryPoolResults: bad arguments"); r = VK_ERROR_DEVICE_LOST; }
    else if (o->qocclusion || o->qnstat) {   // [ETERNAL 5.20 V0] occlusion / statistics: the values of the available ones (the mock GPU ran as recorded), + availability
        const uint32_t nv = o->qocclusion ? 1 : o->qnstat, nw = nv + ((fl & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ? 1 : 0);
        if (stride < 8ull * nw || sz < stride * (n - 1) + 8ull * nw) { mk_err("vkGetQueryPoolResults: stride %llu for %u words", (unsigned long long)stride, nw); r = VK_ERROR_DEVICE_LOST; }
        else for (uint32_t i = 0; i < n; i++) {
            uint64_t *d = (uint64_t *)(void *)((uint8_t *)data + stride * i); const int av = o->qst[first + i] == 3;
            if (av) for (uint32_t k = 0; k < nv; k++) d[k] = o->qocclusion ? o->qocc[first + i] : o->qsv[(size_t)(first + i) * nv + k];
            if (fl & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) d[nv] = (uint64_t)av;
            if (!av) r = VK_NOT_READY;
        }
    }
    else for (uint32_t i = 0; i < n; i++) { const uint64_t v = o->qv[first + i]; memcpy((uint8_t *)data + stride * i, &v, 8); if (!v) r = VK_NOT_READY; }
    pthread_mutex_unlock(&mk_mu); return r;
}
VkResult vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    (void)a; mk_dev_check(d, "vkCreateDescriptorPool");
    if (!ci->maxSets || !ci->poolSizeCount) mk_err("vkCreateDescriptorPool: %u sets, %u sizes", ci->maxSets, ci->poolSizeCount);
    pthread_mutex_lock(&mk_mu); mk_obj *o; const uint64_t h = mk_new(MK_DPOOL, &o); o->max_sets = ci->maxSets; pthread_mutex_unlock(&mk_mu);
    *out = (VkDescriptorPool)(uintptr_t)h; return VK_SUCCESS;
}
void vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) { (void)a; mk_dev_check(d, "vkDestroyDescriptorPool"); mk_del(MK_H(p), MK_DPOOL); }
VkResult vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    mk_dev_check(d, "vkAllocateDescriptorSets"); pthread_mutex_lock(&mk_mu); VkResult r = VK_SUCCESS;
    mk_obj *p = mk_find(MK_H(ai->descriptorPool), MK_DPOOL);
    if (!p) { mk_err("vkAllocateDescriptorSets from a dead pool"); r = VK_ERROR_OUT_OF_POOL_MEMORY; }
    else if (mk_fail_dset > 0) { mk_fail_dset--; r = VK_ERROR_OUT_OF_POOL_MEMORY; }
    else if (p->nsets + ai->descriptorSetCount > p->max_sets) r = VK_ERROR_OUT_OF_POOL_MEMORY;
    else for (uint32_t i = 0; i < ai->descriptorSetCount; i++) {
        if (!mk_find(MK_H(ai->pSetLayouts[i]), MK_DSL)) mk_err("vkAllocateDescriptorSets with a dead set layout");
        mk_obj *o; out[i] = (VkDescriptorSet)(uintptr_t)mk_new(MK_DSET, &o); o->set_layout = ai->pSetLayouts[i]; o->dpool = MK_H(ai->descriptorPool);
        o->dw = (mk_dw *)calloc(MK_DW_MAX, sizeof *o->dw); p->nsets++;
    }
    pthread_mutex_unlock(&mk_mu); return r;
}
static int mk_is_img_desc(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; }
static int mk_is_buf_desc(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; }
static int mk_is_dyn_desc(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; }
static uint64_t mk_desc_writes, mk_input_reads;   // [P10] input-attachment descriptors seen by the validator at draws
void vkUpdateDescriptorSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    (void)c; mk_dev_check(d, "vkUpdateDescriptorSets"); pthread_mutex_lock(&mk_mu);
    if (nc) mk_err("vkUpdateDescriptorSets: copies are not modelled");
    for (uint32_t i = 0; i < n; i++) {
        mk_obj *s = mk_find(MK_H(w[i].dstSet), MK_DSET);
        if (!s) { mk_err("descriptor write to a dead set"); continue; }
        mk_obj *l = mk_any(MK_H(s->set_layout)); const VkDescriptorSetLayoutBinding *lb = NULL;
        for (uint32_t k = 0; l && k < l->nb; k++) if (l->b[k].binding == w[i].dstBinding) lb = &l->b[k];
        if (!lb) { mk_err("descriptor write to binding %u the set layout lacks", w[i].dstBinding); continue; }
        if (lb->descriptorType != w[i].descriptorType) mk_err("descriptor write of type %d to binding %u of type %d", (int)w[i].descriptorType, w[i].dstBinding, (int)lb->descriptorType);
        if (w[i].dstArrayElement + w[i].descriptorCount > lb->descriptorCount) mk_err("descriptor write beyond binding %u's count", w[i].dstBinding);
        for (uint32_t k = 0; k < w[i].descriptorCount; k++) {
            mk_dw x; memset(&x, 0, sizeof x); x.binding = w[i].dstBinding; x.elem = w[i].dstArrayElement + k; x.type = w[i].descriptorType;
            if (mk_is_img_desc(x.type)) {
                const VkDescriptorImageInfo *ii = &w[i].pImageInfo[k]; x.view = ii->imageView; x.smp = ii->sampler; x.layout = ii->imageLayout;
                if (!mk_find(MK_H(x.view), MK_VIEW)) mk_err("descriptor write (binding %u): view %#llx is not live", x.binding, (unsigned long long)MK_H(x.view));
                if (x.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && !mk_find(MK_H(x.smp), MK_SAMPLER)) mk_err("descriptor write (binding %u): sampler is not live", x.binding);
            } else if (mk_is_buf_desc(x.type)) {
                const VkDescriptorBufferInfo *bi = &w[i].pBufferInfo[k]; x.buf = bi->buffer; x.off = bi->offset; x.range = bi->range;
                mk_obj *b = mk_find(MK_H(x.buf), MK_BUFFER);
                if (b) x.bser = b->kser;   // [5.4д]
                if (!b) mk_err("descriptor write (binding %u): buffer is not live", x.binding);
                else if (!x.range || (x.range != VK_WHOLE_SIZE && x.off + x.range > b->size)) mk_err("descriptor write (binding %u): range %llu at %llu of a %llu-byte buffer", x.binding, (unsigned long long)x.range, (unsigned long long)x.off, (unsigned long long)b->size);
                if (x.off % 64) mk_err("descriptor write (binding %u): offset %llu not aligned to 64", x.binding, (unsigned long long)x.off);
                if ((x.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || x.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) && x.range > (mk_ubo_range ? mk_ubo_range : 65536u)) mk_err("uniform range %llu > maxUniformBufferRange %u", (unsigned long long)x.range, mk_ubo_range ? mk_ubo_range : 65536u);   // [ETERNAL ubo 29.11]
            }
            uint32_t j = 0; while (j < s->ndw && (s->dw[j].binding != x.binding || s->dw[j].elem != x.elem)) j++;
            if (j >= MK_DW_MAX) { mk_err("too many descriptors in one set"); break; }
            s->dw[j] = x; if (j == s->ndw) s->ndw++;
            mk_desc_writes++;
        }
    }
    pthread_mutex_unlock(&mk_mu);
}
static MK_U const mk_dw *mk_set_dw(VkDescriptorSet set, uint32_t binding, uint32_t elem) {   // the test reads a set's descriptor
    mk_obj *s = mk_obj_of(MK_H(set)); if (!s || s->kind != MK_DSET) return NULL;
    for (uint32_t j = 0; j < s->ndw; j++) if (s->dw[j].binding == binding && s->dw[j].elem == elem) return &s->dw[j];
    return NULL;
}

// ---- objects in flight
static int mk_inflight_uses(uint64_t h) {   // under mk_mu
    for (uint32_t i = 0; i < mk_nobj; i++) {
        mk_obj *o = mk_obj_tab[i];
        if (o->kind == MK_CB && o->pend_seq) for (uint32_t k = 0; k < o->nuses; k++) if (o->uses[k] == h) return 1;
    }
    return 0;
}
static void mk_use(mk_obj *cbo, uint64_t h) {
    if (!h) return;
    for (uint32_t k = 0; k < cbo->nuses; k++) if (cbo->uses[k] == h) return;
    if (cbo->nuses == cbo->capuses) { cbo->capuses = cbo->capuses ? 2 * cbo->capuses : 64; cbo->uses = (uint64_t *)realloc(cbo->uses, sizeof *cbo->uses * cbo->capuses); }
    cbo->uses[cbo->nuses++] = h;
}
static MK_U void mk_gpu_finish_all(void) { pthread_mutex_lock(&mk_mu); mk_gpu_done_upto(~0ull); pthread_mutex_unlock(&mk_mu); }

// ---- the validator: replays one command buffer's recording at its submit (GPU order), under mk_mu
static VkImageAspectFlags mk_fmt_aspects(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}
static int mk_rp_compat(const mk_rp *a, const mk_rp *b) {   // (Vulkan: equal but for load / store ops and layouts; [P10] every subpass)
    if (a->natt != b->natt || a->nsub != b->nsub) return 0;
    for (uint32_t i = 0; i < a->natt; i++) if (a->att[i].format != b->att[i].format || a->att[i].samples != b->att[i].samples) return 0;
    for (uint32_t k = 0; k < a->nsub; k++) {
        if (a->sub[k].ncolor != b->sub[k].ncolor || a->sub[k].has_depth != b->sub[k].has_depth || a->sub[k].ninput != b->sub[k].ninput) return 0;
        for (uint32_t i = 0; i < a->sub[k].ncolor; i++) if (a->sub[k].color[i].attachment != b->sub[k].color[i].attachment) return 0;
        for (uint32_t i = 0; i < a->sub[k].ninput; i++) if (a->sub[k].input[i].attachment != b->sub[k].input[i].attachment) return 0;
        if (a->sub[k].has_depth && a->sub[k].depth.attachment != b->sub[k].depth.attachment) return 0;
    }
    return 1;
}
static uint32_t mk_mipdim(uint32_t s, uint32_t l) { s >>= l; return s ? s : 1; }
static uint64_t mk_view_image(uint64_t v) { mk_obj *o = mk_any(v); return o && o->kind == MK_VIEW ? MK_H(o->vci.image) : 0; }

typedef struct mk_vstate {
    int in; mk_obj *rp, *fb; VkRect2D area; uint64_t att_img[12];
    uint32_t sub, contents; mk_obj *rp_real;   // [P10] the current subpass, VkSubpassContents, the pass object itself (rp: its view of this subpass)
    uint64_t gpipe, cpipe, gset, cset, glayout, clayout; uint32_t gndyn, cndyn, gdyn[16], cdyn[16];
    uint64_t gsetk[4], glayoutk[4]; uint32_t gndynk[4], gdynk[4][16];   // [ETERNAL 2.3] graphics sets 0..3 (gset / glayout / gdyn = set 0)
    uint64_t vb[16]; VkDeviceSize vboff[16]; uint64_t ib; VkDeviceSize iboff; uint32_t itype;
    int vp, sc; VkRect2D scr; VkViewport vpv;
    int qon, condon, cond_in;   // [stage 4: queries]; [ETERNAL 2.6] cond_in: the block began inside a pass
    int qson;                   // [ETERNAL 5.20 V0] a pipeline statistics query is active
    uint64_t gpush;             // [ETERNAL 3.7] the layout of the last vkCmdPushConstants with a graphics stage
    uint8_t fbr[12], awr[12]; uint64_t h0[12];   // [ETERNAL 5.17] per attachment of the open pass: sampled by a draw of it, written by it (depth); its texels at the begin (mk_rdj_on)
                                                 // [ETERNAL 5.8] with mk_ds_aspects: bit 0 the depth (or colour) aspect, bit 1 the stencil aspect
} mk_vstate;
static VkCommandBuffer mk_v_cb; static const mk_ev *mk_v_ev;
#define MK_V(...) do { if (mk_validate_on) { mk_val_errors++; printf("VALIDATION (cb %#llx, #%llu %s): ", (unsigned long long)MK_H(mk_v_cb), (unsigned long long)mk_v_ev->seq, mk_ev_name[mk_v_ev->op]); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static mk_obj *mk_v_img(mk_obj *cbo, uint64_t img) {
    mk_obj *o = mk_find(img, MK_IMAGE);
    if (!o) MK_V("image %#llx is not live", (unsigned long long)img); else mk_use(cbo, img);
    return o;
}
static void mk_v_whole(const mk_obj *im, const VkImageSubresourceRange *r) {
    const uint32_t lc = r->levelCount == VK_REMAINING_MIP_LEVELS ? im->ici.mipLevels - r->baseMipLevel : r->levelCount;
    const uint32_t ac = r->layerCount == VK_REMAINING_ARRAY_LAYERS ? im->ici.arrayLayers - r->baseArrayLayer : r->layerCount;
    if (r->baseMipLevel || r->baseArrayLayer || lc != im->ici.mipLevels || ac != im->ici.arrayLayers) MK_V("barrier of part of an image (levels %u+%u of %u, layers %u+%u of %u): layouts are tracked per image", r->baseMipLevel, lc, im->ici.mipLevels, r->baseArrayLayer, ac, im->ici.arrayLayers);
    if (r->aspectMask != mk_fmt_aspects(im->ici.format)) MK_V("barrier aspect %#x, the format %d has %#x", r->aspectMask, (int)im->ici.format, mk_fmt_aspects(im->ici.format));
}
// [ETERNAL 5.17 30.11] Feedback loops by Vulkan's rule (VUID-vkCmdDraw-None-06538 / 06539): the DEPTH attachment of the subpass may be
// sampled when its subpass layout is GENERAL (or DEPTH_STENCIL_READ_ONLY_OPTIMAL) and the descriptor names the image's layout, and no command
// of that subpass writes it (a draw with depth test + depth write or a stencil test, a depth / stencil vkCmdClearAttachments, a CLEAR load):
// the read is noted (fbr) and checked against the writes (awr) when the pass ends. A colour attachment sampled: an error at once, as before.
// mk_fb_depth_reads counts the legal reads. mk_rdj_on: the READER JOURNAL - at every draw, for every sampled D16 image, the hash of the
// texels that draw reads as a TILE GPU would show them: an attachment of the open pass as memory held it at the pass begin (nothing is
// stored before the end), any other image as it is; mk_rd_split counts reads where the live texels (a sysmem GPU) differ from that view.
static int mk_rdj_on MK_U; static uint64_t mk_rdj[8192] MK_U; static uint32_t mk_rdj_n MK_U; static uint64_t mk_rd_split MK_U, mk_fb_depth_reads MK_U;
static uint16_t *mk_dpx(mk_obj *im);
static uint64_t mk_dhash(mk_obj *im) {   // the depth model's texels of a D16 image (0 = none)
    const uint16_t *p = im ? mk_dpx(im) : NULL; if (!p) return 0;   // [5.8] (D16, and D24S8's depth plane with mk_ds_aspects)
    uint64_t h = 1469598103934665603ull; const size_t n = (size_t)im->ici.extent.width * im->ici.extent.height;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h ? h : 1;
}
// A bound set at a draw / dispatch: written fully, image layouts as the descriptors say, no attachment of the pass sampled, dynamic ranges.
// [ETERNAL 2.3] k: the set number (its layout is the pipeline layout's set k; a set layout with an array of more than 16 descriptors - a
// bindless heap - is only checked for being bound with a compatible layout)
static void mk_v_setk(mk_obj *cbo, mk_vstate *st, uint64_t set, uint64_t pl_draw, uint64_t pl_bound, const uint32_t *dyn, uint32_t ndyn, uint32_t k) {
    mk_obj *pl = mk_any(pl_draw); mk_obj *sl = pl && pl->nset > k ? mk_any(MK_H(pl->setl[k])) : NULL;
    if (!sl || !sl->nb) return;   // nothing statically used
    if (!set) { MK_V("no descriptor set %u bound for a pipeline layout with %u bindings there", k, sl->nb); return; }
    mk_obj *pb = mk_any(pl_bound);
    int compat = pb && pb->nset > k; for (uint32_t j = 0; compat && j <= k; j++) compat = pb->setl[j] == pl->setl[j];
    if (compat && (pb->npcr != pl->npcr || memcmp(pb->pcr, pl->pcr, sizeof pb->pcr[0] * pl->npcr))) compat = 0;   // [ETERNAL 3.7] the push ranges too
    if (!compat) MK_V("set %u bound with pipeline layout %#llx, the pipeline's layout %#llx is not compatible for it", k, (unsigned long long)pl_bound, (unsigned long long)pl_draw);
    mk_obj *s = mk_find(set, MK_DSET);
    if (!s) { MK_V("descriptor set %#llx is not live (pool destroyed?)", (unsigned long long)set); return; }
    mk_use(cbo, set); mk_use(cbo, s->dpool);
    if (MK_H(s->set_layout) != MK_H(pl->setl[k])) MK_V("set of layout %#llx used with a pipeline of set layout %#llx", (unsigned long long)MK_H(s->set_layout), (unsigned long long)MK_H(pl->setl[k]));
    for (uint32_t i = 0; i < sl->nb; i++) if (sl->b[i].descriptorCount > 16) return;   // (an array of more than 16: a bindless heap, written as its owner likes)
    // bindings in binding order (dynamic offsets follow it)
    uint32_t order[64], n = sl->nb < 64 ? sl->nb : 64, kd = 0;
    for (uint32_t i = 0; i < n; i++) order[i] = i;
    for (uint32_t i = 1; i < n; i++) for (uint32_t j = i; j > 0 && sl->b[order[j]].binding < sl->b[order[j - 1]].binding; j--) { const uint32_t t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    for (uint32_t i = 0; i < n; i++) {
        const VkDescriptorSetLayoutBinding *lb = &sl->b[order[i]];
        for (uint32_t k = 0; k < lb->descriptorCount; k++) {
            const mk_dw *w = NULL;
            for (uint32_t j = 0; j < s->ndw; j++) if (s->dw[j].binding == lb->binding && s->dw[j].elem == k) w = &s->dw[j];
            if (!w) { MK_V("binding %u element %u of the set was never written", lb->binding, k); if (mk_is_dyn_desc(lb->descriptorType)) kd++; continue; }
            if (mk_is_img_desc(w->type)) {
                if (!mk_find(MK_H(w->view), MK_VIEW)) { MK_V("binding %u: view is dead", lb->binding); continue; }
                mk_use(cbo, MK_H(w->view)); mk_use(cbo, MK_H(w->smp));
                const uint64_t img = mk_view_image(MK_H(w->view)); mk_obj *im = mk_v_img(cbo, img); if (!im) continue;
                const VkImageLayout want = w->type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                if (w->type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {   // [P10] an input of the current subpass, in the layout its reference says
                    int ok = 0; mk_input_reads++;
                    if (st->in && st->rp_real) { const mk_rp *r = &st->rp_real->rp;
                        for (uint32_t x = 0; x < r->sub[st->sub].ninput; x++) { const VkAttachmentReference *ar = &r->sub[st->sub].input[x]; if (ar->attachment < 12 && st->att_img[ar->attachment] == img && ar->layout == w->layout) ok = 1; } }
                    if (!ok) MK_V("binding %u: input attachment descriptor of image %#llx (layout %d) is not an input of subpass %u", lb->binding, (unsigned long long)img, (int)w->layout, st->sub);
                    if (im->gpu_layout != w->layout) MK_V("binding %u: input image %#llx is in layout %d, the descriptor says %d", lb->binding, (unsigned long long)img, (int)im->gpu_layout, (int)w->layout);
                    continue;
                }
                if (w->layout != want && !(w->layout == VK_IMAGE_LAYOUT_GENERAL)) MK_V("binding %u: descriptor layout %d", lb->binding, (int)w->layout);
                if (im->gpu_layout != w->layout) MK_V("binding %u: image %#llx is in layout %d, the descriptor says %d", lb->binding, (unsigned long long)img, (int)im->gpu_layout, (int)w->layout);
                int att = -1;
                if (st->in) for (int a = 0; a < 12; a++) if (st->att_img[a] == img) {
                    const mk_rp *sp = st->rp ? &st->rp->rp : NULL;   // [ETERNAL 5.17] the depth of the subpass in a feedback-loop layout: legal unless written (the pass end)
                    const VkImageLayout dl = sp && sp->has_depth && sp->depth.attachment == (uint32_t)a ? sp->depth.layout : VK_IMAGE_LAYOUT_UNDEFINED;
                    if (dl == VK_IMAGE_LAYOUT_GENERAL || dl == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
                        uint8_t ab = 1;   // [ETERNAL 5.8] the aspect the view samples
                        if (mk_ds_aspects) { mk_obj *vo = mk_any(MK_H(w->view)); const VkImageAspectFlags va = vo ? vo->vci.subresourceRange.aspectMask : 0;
                                             ab = (uint8_t)(((va & VK_IMAGE_ASPECT_DEPTH_BIT) ? 1 : 0) | ((va & VK_IMAGE_ASPECT_STENCIL_BIT) ? 2 : 0)); if (!ab) ab = 3; }
                        st->fbr[a] |= ab; mk_fb_depth_reads++; att = a; }
                    else MK_V("binding %u: image %#llx is sampled while it is an attachment of the render pass (feedback loop)", lb->binding, (unsigned long long)img);
                }
                if (mk_rdj_on && (im->ici.format == VK_FORMAT_D16_UNORM || (mk_ds_aspects && im->ici.format == VK_FORMAT_D24_UNORM_S8_UINT))) {   // [ETERNAL 5.17] the reader journal ([5.8] D24S8's depth plane)
                    const uint64_t live = mk_dhash(im), seen = att >= 0 && st->h0[att] ? st->h0[att] : live;
                    if (seen != live) mk_rd_split++;
                    if (mk_rdj_n < 8192) mk_rdj[mk_rdj_n++] = seen;
                }
            } else if (mk_is_buf_desc(w->type)) {
                mk_obj *b = mk_find(MK_H(w->buf), MK_BUFFER); if (!b) { MK_V("binding %u: buffer is dead", lb->binding); continue; }
                if (b->kser != w->bser) { MK_V("binding %u: buffer %#llx was destroyed after the descriptor write - its handle names a newer buffer now (the set holds freed memory)", lb->binding, (unsigned long long)MK_H(w->buf)); continue; }   // [5.4д]
                mk_use(cbo, MK_H(w->buf));
                uint64_t d = 0;
                if (mk_is_dyn_desc(w->type)) {
                    if (kd < ndyn) d = dyn[kd];
                    kd++;
                    if (d % 64) MK_V("binding %u: dynamic offset %llu not aligned", lb->binding, (unsigned long long)d);
                }
                // [ETERNAL 4.3] VK_WHOLE_SIZE (vkn_bcgpu.c sets): legal for a plain buffer descriptor, not for a dynamic one
                if (w->range == VK_WHOLE_SIZE ? (w->off + d > b->size || mk_is_dyn_desc(w->type)) : w->off + d + w->range > b->size) MK_V("binding %u: offset %llu + dynamic %llu + range %llu beyond the %llu-byte buffer", lb->binding, (unsigned long long)w->off, (unsigned long long)d, (unsigned long long)w->range, (unsigned long long)b->size);
            }
        }
    }
    if (kd != ndyn) MK_V("%u dynamic offsets bound, the set layout has %u dynamic descriptors", ndyn, kd);
}
static void mk_v_set(mk_obj *cbo, mk_vstate *st, uint64_t set, uint64_t pl_draw, uint64_t pl_bound, const uint32_t *dyn, uint32_t ndyn) { mk_v_setk(cbo, st, set, pl_draw, pl_bound, dyn, ndyn, 0); }

// ---- [stage 5.1 A5] the depth content model (mk_depth_on; vkn_stage3_test's shadow-cache block). Every D16_UNORM image keeps its level-0 /
// layer-0 texels on the CPU, and the validator's replay (GPU order) executes on them: whole-image depth clears, render-pass load ops
// (CLEAR: the value, DONT_CARE: garbage 0x5a5a), vkCmdClearAttachments rectangles, image copies, image -> buffer copies (into the buffer's
// memory) and DRAWS. A draw with a depth test writes one constant z over one rectangle, both derived from a hash of what its fragments
// depend on - by CONTENT, never by handle (two runs of the same scenario that create other objects in between give equal draws equal z):
// the first 16 bytes the draw fetches from each vertex binding (bound offset + vertexOffset / firstVertex x stride), the first 8 index
// bytes (bound offset + firstIndex x size), the index / vertex count, instances, the first 16 bytes of every buffer descriptor of the
// bound set (dynamic offsets applied), the viewport and the scissor. The rectangle lies inside the viewport, cut by scissor, render area
// and image; the depth compare op / write enable of the pipeline apply per texel (rasterizer discard, a predicate that discarded the draw:
// nothing). So min(clear, z of every LESS draw) is order-free exactly as the shadow cache assumes, and GREATER / ALWAYS draws are not.
static uint64_t mk_depth_draws;
static uint16_t *mk_dpx(mk_obj *im) {
    if (!mk_depth_on || !im || (im->ici.format != VK_FORMAT_D16_UNORM && !(mk_ds_aspects && im->ici.format == VK_FORMAT_D24_UNORM_S8_UINT))) return NULL;   // [5.8]
    if (!im->dpx) {
        const size_t n = (size_t)im->ici.extent.width * im->ici.extent.height;
        im->dpx = (uint16_t *)malloc(n * 2); if (!im->dpx) return NULL;
        for (size_t i = 0; i < n; i++) im->dpx[i] = 0x5a5a;   // undefined content
    }
    return im->dpx;
}
static uint16_t mk_q16(float d) { if (!(d > 0.0f)) return 0; if (d >= 1.0f) return 0xffff; return (uint16_t)(d * 65535.0f + 0.5f); }
static void mk_dfill(mk_obj *im, int32_t x, int32_t y, int64_t w, int64_t h, uint16_t v) {
    uint16_t *p = mk_dpx(im); if (!p) return;
    const int64_t W = im->ici.extent.width, Hh = im->ici.extent.height;
    int64_t x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = (int64_t)x + w, y1 = (int64_t)y + h;
    if (x1 > W) x1 = W;
    if (y1 > Hh) y1 = Hh;
    for (int64_t j = y0; j < y1; j++) for (int64_t i = x0; i < x1; i++) p[j * W + i] = v;
}
static uint64_t mk_hmix(uint64_t h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h ^= h >> 31; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 29; return h; }
static uint64_t mk_hbytes(uint64_t h, uint64_t buf, uint64_t off, uint32_t n) {   // n bytes of a buffer's memory (zeros past its end / without memory)
    mk_obj *b = mk_any(buf); uint8_t t[16] = {0};
    if (n > 16) n = 16;
    if (b && b->kind == MK_BUFFER && b->cpu) for (uint32_t i = 0; i < n && off + i < b->size; i++) t[i] = ((const uint8_t *)b->cpu)[off + i];
    uint64_t a, c; memcpy(&a, t, 8); memcpy(&c, t + 8, 8);
    return mk_hmix(mk_hmix(h, a), c);
}
static int mk_dcmp(VkCompareOp op, uint16_t z, uint16_t d) {
    switch (op) {
    case VK_COMPARE_OP_NEVER: return 0;
    case VK_COMPARE_OP_LESS: return z < d;
    case VK_COMPARE_OP_EQUAL: return z == d;
    case VK_COMPARE_OP_LESS_OR_EQUAL: return z <= d;
    case VK_COMPARE_OP_GREATER: return z > d;
    case VK_COMPARE_OP_NOT_EQUAL: return z != d;
    case VK_COMPARE_OP_GREATER_OR_EQUAL: return z >= d;
    default: return 1;
    }
}
// ---- [VK-SHADOWS-MOVING] a GEOMETRIC model for two kinds of draws (mk_geo_on; vkn_stage3_test's "moving" block): the hash model above
// puts a draw's rectangle anywhere in its viewport, which says nothing about a scrolled layer. With mk_geo_on:
//   - a draw whose vertex module is mk_geo_vs is a flat box: its vertices (float3 at offset 0 of binding 0, through the index buffer)
//     go through World (the first 4 rows of the buffer descriptor at binding mk_geo_bw: x y z coefficients + translation each) and
//     ViewProjection (4 rows at byte 128 of the descriptor at binding mk_geo_bp), then the viewport transform; it writes ONE z (the
//     smallest clip z of its vertices) over the pixel rectangle [round(min), round(max)) of its vertices, cut by scissor / render area /
//     image, with the pipeline's depth test. The test's numbers are whole pixels and binary fractions: exact in floats.
//   - the scroll piece (vkn_shs.c: a 3-vertex non-indexed draw whose set has a 48-byte uniform block at binding 0 and a D16 image at
//     binding 1): for every pixel of viewport and scissor it reads the layer texel at tile origin + (pixel - tile origin + offset) mod
//     tile size, discards the clear value, and writes texel + par.x with the depth test - the fragment shader's text.
static int mk_geo_on; static VkShaderModule mk_geo_vs; static uint32_t mk_geo_bw, mk_geo_bp; static uint64_t mk_geo_boxes, mk_geo_layers;
static const uint8_t *mk_dbuf(const mk_vstate *st, mk_obj *p, uint32_t binding, uint64_t *avail, VkImageView *view) {
    mk_obj *pl = mk_any(MK_H(p->gp.layout)); mk_obj *sl = pl && pl->nset ? mk_any(MK_H(pl->set0)) : NULL; mk_obj *s = st->gset ? mk_any(st->gset) : NULL;
    if (!sl || !s || s->kind != MK_DSET) return NULL;
    uint32_t order[64], n = sl->nb < 64 ? sl->nb : 64, kd = 0;
    for (uint32_t i = 0; i < n; i++) order[i] = i;
    for (uint32_t i = 1; i < n; i++) for (uint32_t j = i; j > 0 && sl->b[order[j]].binding < sl->b[order[j - 1]].binding; j--) { const uint32_t t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    for (uint32_t i = 0; i < n; i++) {
        const VkDescriptorSetLayoutBinding *lb = &sl->b[order[i]];
        const mk_dw *w = NULL; for (uint32_t j = 0; j < s->ndw; j++) if (s->dw[j].binding == lb->binding && s->dw[j].elem == 0) w = &s->dw[j];
        if (mk_is_buf_desc(lb->descriptorType)) {
            uint64_t d = 0; if (mk_is_dyn_desc(lb->descriptorType)) { if (kd < st->gndyn) d = st->gdyn[kd]; kd++; }
            if (lb->binding != binding) continue;
            mk_obj *b = w ? mk_any(MK_H(w->buf)) : NULL;
            if (!b || b->kind != MK_BUFFER || !b->cpu || w->off + d >= b->size) return NULL;
            *avail = b->size - (w->off + d);
            return (const uint8_t *)b->cpu + w->off + d;
        } else if (lb->binding == binding) { if (w && view) *view = w->view; return NULL; }
    }
    return NULL;
}
// 1 = the draw was one of the two kinds (handled here); 0 = the hash model
static int mk_dgeo(const mk_vstate *st, const mk_ev *e, mk_obj *im, uint16_t *px, mk_obj *p) {
    if (!mk_geo_on) return 0;
    const int idx = e->op == MK_E_DRAW_IDX;
    const double vpx = st->vpv.x, vpy = st->vpv.y, vpw = st->vpv.width, vph = st->vpv.height;
    int64_t cx0 = st->area.offset.x, cy0 = st->area.offset.y, cx1 = (int64_t)st->area.offset.x + st->area.extent.width, cy1 = (int64_t)st->area.offset.y + st->area.extent.height;
    if (st->sc) {
        if (cx0 < st->scr.offset.x) cx0 = st->scr.offset.x;
        if (cy0 < st->scr.offset.y) cy0 = st->scr.offset.y;
        if (cx1 > (int64_t)st->scr.offset.x + st->scr.extent.width) cx1 = (int64_t)st->scr.offset.x + st->scr.extent.width;
        if (cy1 > (int64_t)st->scr.offset.y + st->scr.extent.height) cy1 = (int64_t)st->scr.offset.y + st->scr.extent.height;
    }
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > (int64_t)im->ici.extent.width) cx1 = im->ici.extent.width;
    if (cy1 > (int64_t)im->ici.extent.height) cy1 = im->ici.extent.height;
    const int64_t W = im->ici.extent.width; const VkCompareOp op = p->gp.ds.depthCompareOp; const int wr = p->gp.ds.depthWriteEnable != 0;
    if (!idx && e->u[0] == 3) {   // the scroll piece?
        uint64_t av = 0; VkImageView view = VK_NULL_HANDLE;
        const uint8_t *u = mk_dbuf(st, p, 0, &av, NULL); (void)mk_dbuf(st, p, 1, &av, &view);
        mk_obj *lim = view ? mk_find(mk_view_image(MK_H(view)), MK_IMAGE) : NULL; const uint16_t *lp = lim ? mk_dpx(lim) : NULL;
        if (!u || !lp || lim == im) return 0;
        int32_t iv[8]; float fv[4]; memcpy(iv, u, 32); memcpy(fv, u + 32, 16);
        const int64_t vx0 = (int64_t)vpx, vy0 = (int64_t)(vph < 0 ? vpy + vph : vpy), vx1 = vx0 + (int64_t)vpw, vy1 = vy0 + (int64_t)(vph < 0 ? -vph : vph);
        const int64_t LW = lim->ici.extent.width, LH = lim->ici.extent.height;
        for (int64_t j = cy0 > vy0 ? cy0 : vy0; j < (cy1 < vy1 ? cy1 : vy1); j++) for (int64_t i = cx0 > vx0 ? cx0 : vx0; i < (cx1 < vx1 ? cx1 : vx1); i++) {
            int64_t qx = i - iv[0] + iv[4], qy = j - iv[1] + iv[5];
            if (qx >= iv[2]) qx -= iv[2];
            if (qy >= iv[3]) qy -= iv[3];
            const int64_t lx = iv[0] + qx, ly = iv[1] + qy;
            if (lx < 0 || ly < 0 || lx >= LW || ly >= LH) { mk_err("scroll piece: layer texel (%lld, %lld) outside the layer", (long long)lx, (long long)ly); continue; }
            const float d = (float)lp[ly * LW + lx] / 65535.0f;
            if (d >= fv[1]) continue;
            const uint16_t z = mk_q16(d + fv[0]); uint16_t *t = &px[j * W + i];
            if (mk_dcmp(op, z, *t) && wr) *t = z;
        }
        mk_geo_layers++; mk_depth_draws++;
        return 1;
    }
    if (!mk_geo_vs || p->gp.module[0] != mk_geo_vs) return 0;
    uint64_t aw = 0, ap = 0;
    const uint8_t *wb = mk_dbuf(st, p, mk_geo_bw, &aw, NULL), *pb = mk_dbuf(st, p, mk_geo_bp, &ap, NULL);
    if (!wb || !pb || aw < 64 || ap < 192) { mk_err("geometric draw: World / per-view block missing"); return 1; }
    float wm[16], vm[16]; memcpy(wm, wb, 64); memcpy(vm, pb + 128, 64);
    uint32_t stride = 0; for (uint32_t i = 0; i < p->gp.nbind; i++) if (p->gp.bind[i].binding == 0) stride = p->gp.bind[i].stride;
    mk_obj *vbo = mk_any(st->vb[0]), *ibo = idx ? mk_any(st->ib) : NULL;
    const uint32_t cnt = e->u[0]; const int64_t vo = idx ? (int32_t)e->u[3] : (int64_t)e->u[2];
    if (!stride || !vbo || !vbo->cpu || (idx && (!ibo || !ibo->cpu)) || !cnt || cnt > 64) { mk_err("geometric draw: buffers"); return 1; }
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30, zmin = 1e30;
    for (uint32_t k = 0; k < cnt; k++) {
        int64_t v;
        if (idx) {
            const uint64_t isz = st->itype == VK_INDEX_TYPE_UINT32 ? 4 : 2, at = st->iboff + ((uint64_t)e->u[2] + k) * isz;
            if (at + isz > ibo->size) { mk_err("geometric draw: index past the buffer"); return 1; }
            if (isz == 2) { uint16_t q; memcpy(&q, (const uint8_t *)ibo->cpu + at, 2); v = q; } else { uint32_t q; memcpy(&q, (const uint8_t *)ibo->cpu + at, 4); v = q; }
        } else v = k;
        const int64_t at = (int64_t)st->vboff[0] + (v + vo) * (int64_t)stride;
        if (at < 0 || (uint64_t)at + 12 > vbo->size) { mk_err("geometric draw: vertex past the buffer"); return 1; }
        float pt[3]; memcpy(pt, (const uint8_t *)vbo->cpu + at, 12);
        float wp[4], cl[4];
        for (int r = 0; r < 4; r++) wp[r] = pt[0] * wm[4 * r] + pt[1] * wm[4 * r + 1] + pt[2] * wm[4 * r + 2] + wm[4 * r + 3];
        for (int r = 0; r < 4; r++) cl[r] = wp[0] * vm[4 * r] + wp[1] * vm[4 * r + 1] + wp[2] * vm[4 * r + 2] + wp[3] * vm[4 * r + 3];
        const double xf = 0.5 * vpw * (double)cl[0] + (vpx + 0.5 * vpw), yf = 0.5 * vph * (double)cl[1] + (vpy + 0.5 * vph);
        if (xf < x0) x0 = xf;
        if (xf > x1) x1 = xf;
        if (yf < y0) y0 = yf;
        if (yf > y1) y1 = yf;
        if (cl[2] < zmin) zmin = cl[2];
    }
    const int64_t rx0 = (int64_t)floor(x0 + 0.5), ry0 = (int64_t)floor(y0 + 0.5), rx1 = (int64_t)floor(x1 + 0.5), ry1 = (int64_t)floor(y1 + 0.5);
    const uint16_t z = mk_q16((float)zmin);
    for (int64_t j = ry0 > cy0 ? ry0 : cy0; j < (ry1 < cy1 ? ry1 : cy1); j++) for (int64_t i = rx0 > cx0 ? rx0 : cx0; i < (rx1 < cx1 ? rx1 : cx1); i++) { uint16_t *t = &px[j * W + i]; if (mk_dcmp(op, z, *t) && wr) *t = z; }
    mk_geo_boxes++; mk_depth_draws++;
    return 1;
}
// The z and rectangle of a draw (identity hash above). 0 = the draw writes nothing.
static int mk_dmodel_draw(const mk_vstate *st, const mk_ev *e) {
    if (!mk_depth_on || !st->in || !st->rp || !st->rp->rp.has_depth || e->u[7]) return 0;
    const uint32_t da = st->rp->rp.depth.attachment; if (da >= 9) return 0;
    mk_obj *im = st->att_img[da] ? mk_find(st->att_img[da], MK_IMAGE) : NULL; uint16_t *px = mk_dpx(im);
    mk_obj *p = st->gpipe ? mk_find(st->gpipe, MK_PIPE) : NULL;
    if (!px || !p || p->compute || p->gp.rs.rasterizerDiscardEnable || !p->gp.has_ds || !p->gp.ds.depthTestEnable) return 0;
    if (mk_dgeo(st, e, im, px, p)) return 1;   // [VK-SHADOWS-MOVING] the geometric model (mk_geo_on)
    const int idx = e->op == MK_E_DRAW_IDX;
    uint64_t h = mk_hmix(0xD3, (uint64_t)e->u[0] | (uint64_t)e->u[1] << 32);
    const int64_t vo = idx ? (int32_t)e->u[3] : (int64_t)e->u[2];
    if (idx) { const uint64_t isz = st->itype == VK_INDEX_TYPE_UINT32 ? 4 : 2; h = mk_hbytes(h, st->ib, st->iboff + (uint64_t)e->u[2] * isz, 8); }
    for (uint32_t i = 0; i < p->gp.nbind; i++) {
        const VkVertexInputBindingDescription *b = &p->gp.bind[i]; if (b->binding >= 8) continue;
        const int64_t a = (int64_t)st->vboff[b->binding] + (b->inputRate == VK_VERTEX_INPUT_RATE_VERTEX ? vo * (int64_t)b->stride : 0);
        h = mk_hbytes(mk_hmix(h, b->binding), st->vb[b->binding], a < 0 ? 0 : (uint64_t)a, 16);
    }
    {   // the buffer descriptors of the bound set (binding order, dynamic offsets in that order)
        mk_obj *pl = mk_any(MK_H(p->gp.layout)); mk_obj *sl = pl && pl->nset ? mk_any(MK_H(pl->set0)) : NULL; mk_obj *s = st->gset ? mk_any(st->gset) : NULL;
        if (sl && s && s->kind == MK_DSET) {
            uint32_t order[64], n = sl->nb < 64 ? sl->nb : 64, kd = 0;
            for (uint32_t i = 0; i < n; i++) order[i] = i;
            for (uint32_t i = 1; i < n; i++) for (uint32_t j = i; j > 0 && sl->b[order[j]].binding < sl->b[order[j - 1]].binding; j--) { const uint32_t t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
            for (uint32_t i = 0; i < n; i++) {
                const VkDescriptorSetLayoutBinding *lb = &sl->b[order[i]];
                if (!mk_is_buf_desc(lb->descriptorType)) continue;
                const mk_dw *w = NULL; for (uint32_t j = 0; j < s->ndw; j++) if (s->dw[j].binding == lb->binding && s->dw[j].elem == 0) w = &s->dw[j];
                uint64_t d = 0; if (mk_is_dyn_desc(lb->descriptorType)) { if (kd < st->gndyn) d = st->gdyn[kd]; kd++; }
                if (w) h = mk_hbytes(mk_hmix(h, lb->binding), MK_H(w->buf), w->off + d, 16);
            }
        }
    }
    uint32_t vb[4]; memcpy(&vb[0], &st->vpv.x, 4); memcpy(&vb[1], &st->vpv.y, 4); memcpy(&vb[2], &st->vpv.width, 4); memcpy(&vb[3], &st->vpv.height, 4);
    h = mk_hmix(mk_hmix(h, (uint64_t)vb[0] | (uint64_t)vb[1] << 32), (uint64_t)vb[2] | (uint64_t)vb[3] << 32);
    h = mk_hmix(mk_hmix(h, (uint64_t)(uint32_t)st->scr.offset.x | (uint64_t)(uint32_t)st->scr.offset.y << 32), (uint64_t)st->scr.extent.width | (uint64_t)st->scr.extent.height << 32);
    const uint16_t z = (uint16_t)(0x0800 + h % 0xF000);
    // the rectangle: inside the viewport (its height may be negative: the backend's y flip)
    const int64_t vx = (int64_t)st->vpv.x, vh = (int64_t)(st->vpv.height < 0 ? -st->vpv.height : st->vpv.height), vw = (int64_t)st->vpv.width;
    const int64_t vy = (int64_t)(st->vpv.height < 0 ? st->vpv.y + st->vpv.height : st->vpv.y);
    if (vw <= 0 || vh <= 0) return 0;
    const int64_t rw = vw / 4 + (int64_t)((h >> 8) % (uint64_t)(vw / 2 + 1)), rh = vh / 4 + (int64_t)((h >> 20) % (uint64_t)(vh / 2 + 1));
    int64_t x0 = vx + (int64_t)((h >> 32) % (uint64_t)(vw - rw + 1)), y0 = vy + (int64_t)((h >> 44) % (uint64_t)(vh - rh + 1)), x1 = x0 + rw, y1 = y0 + rh;
    if (st->sc) { if (x0 < st->scr.offset.x) x0 = st->scr.offset.x; if (y0 < st->scr.offset.y) y0 = st->scr.offset.y;
                  if (x1 > (int64_t)st->scr.offset.x + st->scr.extent.width) x1 = (int64_t)st->scr.offset.x + st->scr.extent.width;
                  if (y1 > (int64_t)st->scr.offset.y + st->scr.extent.height) y1 = (int64_t)st->scr.offset.y + st->scr.extent.height; }
    if (x0 < st->area.offset.x) x0 = st->area.offset.x;
    if (y0 < st->area.offset.y) y0 = st->area.offset.y;
    if (x1 > (int64_t)st->area.offset.x + st->area.extent.width) x1 = (int64_t)st->area.offset.x + st->area.extent.width;
    if (y1 > (int64_t)st->area.offset.y + st->area.extent.height) y1 = (int64_t)st->area.offset.y + st->area.extent.height;
    if (x1 > (int64_t)im->ici.extent.width) x1 = im->ici.extent.width;
    if (y1 > (int64_t)im->ici.extent.height) y1 = im->ici.extent.height;
    const int64_t W = im->ici.extent.width; const VkCompareOp op = p->gp.ds.depthCompareOp; const int wr = p->gp.ds.depthWriteEnable != 0;
    for (int64_t j = y0 < 0 ? 0 : y0; j < y1; j++) for (int64_t i = x0 < 0 ? 0 : x0; i < x1; i++) { uint16_t *d = &px[j * W + i]; if (mk_dcmp(op, z, *d) && wr) *d = z; }
    mk_depth_draws++;
    return 1;
}
// One replayed command on the model (called by mk_replay after its own checks of the command, with the state before / after as noted).
static void mk_dmodel(const mk_vstate *st, const mk_ev *e) {
    if (!mk_depth_on) return;
    switch (e->op) {
    case MK_E_CLEAR_DS_IMG: {   // the whole image (its only level / layer)
        mk_obj *im = mk_find(e->a[0], MK_IMAGE);
        if (im && (e->r.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)) mk_dfill(im, 0, 0, im->ici.extent.width, im->ici.extent.height, mk_q16(e->cv[0].depthStencil.depth));
        break;
    }
    case MK_E_BEGIN_RP: {       // (st: the pass just begun) load ops of the depth attachment over the render area
        if (!st->rp || !st->rp->rp.has_depth) break;
        const uint32_t da = st->rp->rp.depth.attachment; if (da >= 9) break;
        mk_obj *im = st->att_img[da] ? mk_find(st->att_img[da], MK_IMAGE) : NULL; if (!im) break;
        const VkAttachmentLoadOp lo = st->rp->rp.att[da].loadOp;
        if (lo == VK_ATTACHMENT_LOAD_OP_CLEAR) mk_dfill(im, e->rect.offset.x, e->rect.offset.y, e->rect.extent.width, e->rect.extent.height, mk_q16(da < e->n ? e->cv[da].depthStencil.depth : 0.0f));
        else if (lo == VK_ATTACHMENT_LOAD_OP_DONT_CARE) mk_dfill(im, e->rect.offset.x, e->rect.offset.y, e->rect.extent.width, e->rect.extent.height, 0x5a5a);
        break;
    }
    case MK_E_CLEAR_ATT: {
        if (!st->rp || !st->rp->rp.has_depth) break;
        const uint32_t da = st->rp->rp.depth.attachment; if (da >= 9) break;
        mk_obj *im = st->att_img[da] ? mk_find(st->att_img[da], MK_IMAGE) : NULL; if (!im) break;
        for (uint32_t i = 0; i < e->n; i++) if (e->ca[i].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)
            for (uint32_t r = 0; r < e->u[0] && r < 2; r++) mk_dfill(im, e->cr[r].rect.offset.x, e->cr[r].rect.offset.y, e->cr[r].rect.extent.width, e->cr[r].rect.extent.height, mk_q16(e->ca[i].clearValue.depthStencil.depth));
        break;
    }
    case MK_E_COPY_IMG: {
        mk_obj *s = mk_find(e->a[0], MK_IMAGE), *d = mk_find(e->a[1], MK_IMAGE); uint16_t *sp = mk_dpx(s), *dp = mk_dpx(d);
        if (!sp || !dp) break;
        for (uint32_t k = 0; k < e->n && k < 4; k++) {
            const VkImageCopy *c = &e->ic[k];
            if (c->srcSubresource.mipLevel || c->dstSubresource.mipLevel) continue;
            for (uint32_t j = 0; j < c->extent.height; j++) for (uint32_t i = 0; i < c->extent.width; i++) {
                const int64_t sx = c->srcOffset.x + i, sy = c->srcOffset.y + j, dx = c->dstOffset.x + i, dy = c->dstOffset.y + j;
                if (sx < s->ici.extent.width && sy < s->ici.extent.height && dx < d->ici.extent.width && dy < d->ici.extent.height)
                    dp[dy * d->ici.extent.width + dx] = sp[sy * s->ici.extent.width + sx];
            }
        }
        break;
    }
    case MK_E_COPY_IMG_BUF: {
        mk_obj *s = mk_find(e->a[0], MK_IMAGE), *b = mk_find(e->a[1], MK_BUFFER); uint16_t *sp = mk_dpx(s);
        if (!sp || !b || !b->cpu || e->u[2]) break;
        const uint32_t w = e->rect.extent.width, hh = e->rect.extent.height, row = e->u[0] ? e->u[0] : w;
        for (uint32_t j = 0; j < hh; j++) for (uint32_t i = 0; i < w; i++) {
            const uint64_t at = e->off[0] + ((uint64_t)j * row + i) * 2; const int64_t x = e->rect.offset.x + i, y = e->rect.offset.y + j;
            if (at + 2 <= b->size && x < s->ici.extent.width && y < s->ici.extent.height) memcpy((uint8_t *)b->cpu + at, &sp[y * s->ici.extent.width + x], 2);
        }
        break;
    }
    case MK_E_DRAW: case MK_E_DRAW_IDX: mk_dmodel_draw(st, e); break;
    default: break;
    }
}
// The test's view of an image's model texels (NULL = not a D16 image / model off).
static MK_U const uint16_t *mk_depth_px(VkImage img, uint32_t *w, uint32_t *h) {
    pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find(MK_H(img), MK_IMAGE); const uint16_t *p = mk_dpx(o);
    if (w) *w = o ? o->ici.extent.width : 0;
    if (h) *h = o ? o->ici.extent.height : 0;
    pthread_mutex_unlock(&mk_mu); return p;
}

static void mk_replay_x(mk_obj *cbo, mk_obj *src, VkCommandBuffer cb, mk_vstate *stp);
static void mk_replay(mk_obj *cbo, VkCommandBuffer cb) { cbo->nuses = 0; mk_replay_x(cbo, cbo, cb, NULL); }
// cbo: the submitted buffer (owner of the uses); src / cb: the buffer whose log is replayed (a secondary one inside vkCmdExecuteCommands:
// stp = the caller's state - the pass, the subpass and the attachments are inherited, nothing bound is)
static void mk_replay_x(mk_obj *cbo, mk_obj *src, VkCommandBuffer cb, mk_vstate *stp) {
    const VkCommandBuffer cb_up = mk_v_cb; mk_v_cb = cb;
    static const mk_ev nil = {0}; mk_v_ev = &nil;
    if (!src->began || src->ev_first < mk_ev_base) { MK_V("the log of this recording was reset before its submit"); mk_v_cb = cb_up; return; }
    mk_vstate st; memset(&st, 0, sizeof st);
    if (stp) { st.in = stp->in; st.rp = stp->rp; st.fb = stp->fb; st.area = stp->area; memcpy(st.att_img, stp->att_img, sizeof st.att_img); st.sub = stp->sub; st.rp_real = stp->rp_real; st.contents = 0;
               memcpy(st.fbr, stp->fbr, sizeof st.fbr); memcpy(st.awr, stp->awr, sizeof st.awr); memcpy(st.h0, stp->h0, sizeof st.h0); }   // [ETERNAL 5.17]
    for (uint64_t seq = src->ev_first + 1; seq < mk_seq; seq++) {
        const mk_ev *e = mk_ev_at(seq);
        if (e->cb != cb) continue;
        mk_v_ev = e;
        if (e->op == MK_E_END_CB) { if (st.in && !stp) MK_V("command buffer ended inside a render pass"); if (st.qon || st.qson || st.condon) MK_V("command buffer ended with a query / conditional block active"); break; }
        if (e->op == MK_E_SUBMIT || e->op == MK_E_BEGIN_CB) { MK_V("recording without its end"); break; }
        const int outside = e->op == MK_E_BARRIER || e->op == MK_E_COPY_BUF_IMG || e->op == MK_E_COPY_IMG || e->op == MK_E_BLIT_IMG || e->op == MK_E_CLEAR_COLOR_IMG ||
                            e->op == MK_E_CLEAR_DS_IMG || e->op == MK_E_DISPATCH || e->op == MK_E_RESET_QP || e->op == MK_E_BEGIN_RP || e->op == MK_E_COPY_Q ||
                            e->op == MK_E_COPY_IMG_BUF ||   // [stage 5.1 A5]
                            e->op == MK_E_SET_EVENT;        // [ETERNAL 2.13]
        if (outside && st.in) MK_V("not allowed inside a render pass");
        const int inside = e->op == MK_E_END_RP || e->op == MK_E_CLEAR_ATT || e->op == MK_E_DRAW || e->op == MK_E_DRAW_IDX ||
                           e->op == MK_E_BEGIN_Q || e->op == MK_E_END_Q ||   // [stage 4: queries] (the port's rule; [ETERNAL 2.6] conditional blocks may be outside: checked below)
                           e->op == MK_E_NEXT_SUBPASS || e->op == MK_E_EXECUTE;   // [P10]
        if (inside && !st.in) MK_V("allowed only inside a render pass");
        if (stp && (e->op == MK_E_BEGIN_RP || e->op == MK_E_END_RP || e->op == MK_E_NEXT_SUBPASS || e->op == MK_E_EXECUTE)) MK_V("not allowed in a secondary command buffer");
        if (!stp && st.in && st.contents == 1 && e->op != MK_E_EXECUTE && e->op != MK_E_NEXT_SUBPASS && e->op != MK_E_END_RP && e->op != MK_E_TIMESTAMP) MK_V("inline command in a subpass whose contents are secondary command buffers");
        if (!stp && st.in && st.contents == 0 && e->op == MK_E_EXECUTE) MK_V("vkCmdExecuteCommands in a subpass with inline contents");
        switch (e->op) {
        case MK_E_NEXT_SUBPASS: {   // [P10] the next subpass: its view of the pass, the layouts of what it references
            if (!st.rp_real) break;
            const mk_rp *r = &st.rp_real->rp;
            if (st.qon || st.qson || st.condon) MK_V("subpass ended with a query / conditional block active");
            if (st.sub + 1 >= r->nsub) { MK_V("vkCmdNextSubpass beyond the pass's %u subpasses", r->nsub); break; }
            st.sub++; st.contents = e->u[0];
            mk_subview = *st.rp_real; mk_subview.rp.ncolor = r->sub[st.sub].ncolor; memcpy(mk_subview.rp.color, r->sub[st.sub].color, sizeof mk_subview.rp.color);
            mk_subview.rp.has_depth = r->sub[st.sub].has_depth; mk_subview.rp.depth = r->sub[st.sub].depth; st.rp = &mk_subview;
            for (uint32_t i = 0; i < r->natt && i < 12; i++) {
                mk_obj *im = st.att_img[i] ? mk_find(st.att_img[i], MK_IMAGE) : NULL; if (!im) continue;
                for (uint32_t c = 0; c < r->sub[st.sub].ncolor; c++) if (r->sub[st.sub].color[c].attachment == i) im->gpu_layout = r->sub[st.sub].color[c].layout;
                if (r->sub[st.sub].has_depth && r->sub[st.sub].depth.attachment == i) im->gpu_layout = r->sub[st.sub].depth.layout;
                for (uint32_t c = 0; c < r->sub[st.sub].ninput; c++) if (r->sub[st.sub].input[c].attachment == i) im->gpu_layout = r->sub[st.sub].input[c].layout;
            }
            st.gpipe = 0; st.gset = 0; memset(st.gsetk, 0, sizeof st.gsetk); memset(st.vb, 0, sizeof st.vb); st.ib = 0; st.vp = st.sc = 0;
            break;
        }
        case MK_E_EXECUTE: {
            mk_obj *so = mk_find(e->a[0], MK_CB);
            if (!so) { MK_V("executed secondary buffer is dead"); break; }
            {   // [P10 fix 3] what a driver takes from the begin of a secondary buffer (Turnip reads its subpass from the inheritance, not the caller)
                mk_obj *irp = so->inh_rp ? mk_any(so->inh_rp) : NULL;
                if (!(so->inh_flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) || !so->inh) MK_V("secondary buffer executed in a render pass without RENDER_PASS_CONTINUE / inheritance");
                else if (!irp || irp->kind != MK_RP || !st.rp_real || !mk_rp_compat(&irp->rp, &st.rp_real->rp)) MK_V("secondary buffer inherits a render pass incompatible with the open one");
                else if (so->inh_sub != st.sub) MK_V("secondary buffer inherits subpass %u, executed in subpass %u", so->inh_sub, st.sub);
            }
            { const mk_ev *keep = mk_v_ev; mk_replay_x(cbo, so, (VkCommandBuffer)(uintptr_t)e->a[0], &st); mk_v_ev = keep; }
            st.gpipe = 0; st.gset = 0; memset(st.gsetk, 0, sizeof st.gsetk); memset(st.vb, 0, sizeof st.vb); st.ib = 0; st.vp = st.sc = 0;   // (nothing bound survives vkCmdExecuteCommands)
            break;
        }
        case MK_E_BARRIER: {
            if (!e->a[0]) break;
            mk_obj *im = mk_v_img(cbo, e->a[0]); if (!im) break;
            mk_v_whole(im, &e->r);
            if (e->l0 != VK_IMAGE_LAYOUT_UNDEFINED && e->l0 != im->gpu_layout) MK_V("old layout %d, the image %#llx is in %d", (int)e->l0, (unsigned long long)e->a[0], (int)im->gpu_layout);
            if (e->l1 == VK_IMAGE_LAYOUT_UNDEFINED || e->l1 == VK_IMAGE_LAYOUT_PREINITIALIZED) MK_V("new layout %d", (int)e->l1);
            im->gpu_layout = e->l1;
            break;
        }
        case MK_E_COPY_BUF_IMG: {
            mk_obj *im = mk_v_img(cbo, e->a[0]); mk_use(cbo, e->a[1]);
            if (im && (im->gpu_layout != e->l1 || (e->l1 != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && e->l1 != VK_IMAGE_LAYOUT_GENERAL))) MK_V("destination layout %d, the image is in %d", (int)e->l1, (int)im->gpu_layout);
            break;
        }
        case MK_E_COPY_IMG: case MK_E_BLIT_IMG: {
            mk_obj *s = mk_v_img(cbo, e->a[0]), *d = mk_v_img(cbo, e->a[1]); if (!s || !d) break;
            if (s->gpu_layout != e->l0 || (e->l0 != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && e->l0 != VK_IMAGE_LAYOUT_GENERAL)) MK_V("source layout %d, the image is in %d", (int)e->l0, (int)s->gpu_layout);
            if (d->gpu_layout != e->l1 || (e->l1 != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && e->l1 != VK_IMAGE_LAYOUT_GENERAL)) MK_V("destination layout %d, the image is in %d", (int)e->l1, (int)d->gpu_layout);
            if (s == d) MK_V("copy of an image onto itself");
            for (uint32_t i = 0; i < e->n && i < 4; i++) {
                const VkImageSubresourceLayers *ss = e->op == MK_E_COPY_IMG ? &e->ic[i].srcSubresource : &e->ib[i].srcSubresource, *ds = e->op == MK_E_COPY_IMG ? &e->ic[i].dstSubresource : &e->ib[i].dstSubresource;
                if (ss->mipLevel >= s->ici.mipLevels || ss->baseArrayLayer + ss->layerCount > s->ici.arrayLayers || ds->mipLevel >= d->ici.mipLevels || ds->baseArrayLayer + ds->layerCount > d->ici.arrayLayers)
                    MK_V("region %u outside an image (src level %u layers %u+%u, dst level %u layers %u+%u)", i, ss->mipLevel, ss->baseArrayLayer, ss->layerCount, ds->mipLevel, ds->baseArrayLayer, ds->layerCount);
                if (ss->aspectMask != mk_fmt_aspects(s->ici.format) || ds->aspectMask != mk_fmt_aspects(d->ici.format)) MK_V("region %u aspects %#x / %#x", i, ss->aspectMask, ds->aspectMask);
                if (e->op == MK_E_COPY_IMG) {
                    const VkImageCopy *c = &e->ic[i];
                    if (c->srcOffset.x + c->extent.width > mk_mipdim(s->ici.extent.width, ss->mipLevel) || c->srcOffset.y + c->extent.height > mk_mipdim(s->ici.extent.height, ss->mipLevel) ||
                        c->dstOffset.x + c->extent.width > mk_mipdim(d->ici.extent.width, ds->mipLevel) || c->dstOffset.y + c->extent.height > mk_mipdim(d->ici.extent.height, ds->mipLevel) ||
                        c->srcOffset.z + c->extent.depth > mk_mipdim(s->ici.extent.depth, ss->mipLevel) || c->dstOffset.z + c->extent.depth > mk_mipdim(d->ici.extent.depth, ds->mipLevel))
                        MK_V("copy region %u (%ux%ux%u) outside a level", i, c->extent.width, c->extent.height, c->extent.depth);
                    if (ss->layerCount != ds->layerCount) MK_V("copy region %u: %u source layers, %u destination layers", i, ss->layerCount, ds->layerCount);
                } else {
                    const VkImageBlit *b = &e->ib[i];
                    if ((uint32_t)b->srcOffsets[1].x > mk_mipdim(s->ici.extent.width, ss->mipLevel) || (uint32_t)b->srcOffsets[1].y > mk_mipdim(s->ici.extent.height, ss->mipLevel) ||
                        (uint32_t)b->dstOffsets[1].x > mk_mipdim(d->ici.extent.width, ds->mipLevel) || (uint32_t)b->dstOffsets[1].y > mk_mipdim(d->ici.extent.height, ds->mipLevel))
                        MK_V("blit region %u outside a level", i);
                    if (mk_fmt_aspects(s->ici.format) != VK_IMAGE_ASPECT_COLOR_BIT && e->filter != VK_FILTER_NEAREST) MK_V("depth blit with a linear filter");
                }
            }
            break;
        }
        case MK_E_CLEAR_COLOR_IMG: case MK_E_CLEAR_DS_IMG: {
            mk_obj *im = mk_v_img(cbo, e->a[0]); if (!im) break;
            if (im->gpu_layout != e->l1 || (e->l1 != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && e->l1 != VK_IMAGE_LAYOUT_GENERAL)) MK_V("layout %d, the image is in %d", (int)e->l1, (int)im->gpu_layout);
            const VkImageAspectFlags fa = mk_fmt_aspects(im->ici.format);
            if (e->op == MK_E_CLEAR_COLOR_IMG ? fa != VK_IMAGE_ASPECT_COLOR_BIT || e->r.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT : (fa & VK_IMAGE_ASPECT_COLOR_BIT) || !e->r.aspectMask || (e->r.aspectMask & ~fa))
                MK_V("aspect %#x of a format with %#x", e->r.aspectMask, fa);
            if (e->r.baseMipLevel + e->r.levelCount > im->ici.mipLevels || e->r.baseArrayLayer + e->r.layerCount > im->ici.arrayLayers) MK_V("range outside the image");
            break;
        }
        case MK_E_BEGIN_RP: {
            mk_obj *rp = mk_find(e->a[0], MK_RP), *fb = mk_find(e->a[1], MK_FB);
            if (!rp || !fb) { MK_V("dead render pass / framebuffer"); break; }
            mk_use(cbo, e->a[0]); mk_use(cbo, e->a[1]);
            mk_obj *fbrp = mk_any(MK_H(fb->fb_pass));
            if (!fbrp || !mk_rp_compat(&fbrp->rp, &rp->rp)) MK_V("framebuffer of an incompatible render pass");
            if (fb->fb_n != rp->rp.natt) MK_V("framebuffer with %u views, pass with %u attachments", fb->fb_n, rp->rp.natt);
            if (e->rect.offset.x < 0 || e->rect.offset.y < 0 || e->rect.offset.x + e->rect.extent.width > fb->fb_w || e->rect.offset.y + e->rect.extent.height > fb->fb_h || !e->rect.extent.width || !e->rect.extent.height)
                MK_V("render area %d,%d %ux%u outside the %ux%u framebuffer", e->rect.offset.x, e->rect.offset.y, e->rect.extent.width, e->rect.extent.height, fb->fb_w, fb->fb_h);
            st.in = 1; st.rp = rp; st.fb = fb; st.area = e->rect; memset(st.att_img, 0, sizeof st.att_img); st.sub = 0; st.rp_real = rp; st.contents = e->u[0];   // [P10]
            memset(st.fbr, 0, sizeof st.fbr); memset(st.awr, 0, sizeof st.awr); memset(st.h0, 0, sizeof st.h0);   // [ETERNAL 5.17]
            for (uint32_t i = 0; i < rp->rp.natt && i < fb->fb_n; i++) {
                const VkAttachmentDescription *ad = &rp->rp.att[i];
                mk_obj *v = mk_find(MK_H(fb->fb_view[i]), MK_VIEW); if (!v) { MK_V("attachment %u: dead view", i); continue; }
                mk_use(cbo, MK_H(fb->fb_view[i]));
                mk_obj *im = mk_v_img(cbo, MK_H(v->vci.image)); if (!im) continue;
                st.att_img[i] = MK_H(v->vci.image);
                if (v->vci.format != ad->format) MK_V("attachment %u: view format %d, pass format %d", i, (int)v->vci.format, (int)ad->format);
                if (v->vci.subresourceRange.levelCount != 1 || v->vci.subresourceRange.layerCount != 1) MK_V("attachment %u: view of %u levels / %u layers", i, v->vci.subresourceRange.levelCount, v->vci.subresourceRange.layerCount);
                const uint32_t lv = v->vci.subresourceRange.baseMipLevel;
                if (mk_mipdim(im->ici.extent.width, lv) < fb->fb_w || mk_mipdim(im->ici.extent.height, lv) < fb->fb_h) MK_V("attachment %u: level %u smaller than the framebuffer", i, lv);
                if (ad->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED && ad->initialLayout != im->gpu_layout) MK_V("attachment %u: initial layout %d, the image %#llx is in %d", i, (int)ad->initialLayout, (unsigned long long)MK_H(v->vci.image), (int)im->gpu_layout);
                if ((ad->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || ad->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) && e->u[1] <= i) MK_V("attachment %u is cleared, only %u clear values", i, e->u[1]);
                VkImageLayout in_layout = ad->finalLayout;
                if (i < 12 && (ad->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || ad->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR))   // [ETERNAL 5.3а] a CLEAR load writes it
                    st.awr[i] = mk_ds_aspects ? (uint8_t)((ad->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? 1 : 0) | (ad->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? 2 : 0)) : 1;   // [5.8] by aspect
                for (uint32_t c = 0; c < rp->rp.ncolor; c++) if (rp->rp.color[c].attachment == i) in_layout = rp->rp.color[c].layout;
                if (rp->rp.has_depth && rp->rp.depth.attachment == i) {
                    in_layout = rp->rp.depth.layout;
                    if (!mk_ds_aspects && (ad->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR || ad->stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)) st.awr[i] = 1;   // [ETERNAL 5.17] a write of the subpass ([5.8] by aspect above)
                    if (mk_rdj_on && i < 12) st.h0[i] = mk_dhash(im);   // (before the load op: memory as the begin finds it)
                }
                im->gpu_layout = in_layout;
            }
            break;
        }
        case MK_E_BEGIN_Q:   // [stage 4: queries]; [ETERNAL 5.20 V0] u[2]: a pipeline statistics query (one of each type at a time)
            if (e->u[2]) { if (st.qson) { MK_V("statistics query begun while one is active"); } st.qson = 1; break; }
            if (st.qon) { MK_V("query begun while one is active"); } st.qon = 1; break;
        case MK_E_END_Q:
            if (e->u[2]) { if (!st.qson) { MK_V("statistics query ended without one active"); } st.qson = 0; break; }
            if (!st.qon) { MK_V("query ended without one active"); } st.qon = 0; break;
        case MK_E_BEGIN_COND: if (st.condon) MK_V("conditional block nested"); st.condon = 1; st.cond_in = st.in; break;
        // [ETERNAL 2.6] Vulkan allows a block outside a pass too (dispatches): it must end in the state it began in (VUID 01986 / 01987)
        case MK_E_END_COND: if (!st.condon) MK_V("conditional block ended without one active"); if (st.condon && st.cond_in != st.in) MK_V("conditional block ended in another pass state than it began"); st.condon = 0; break;
        case MK_E_END_RP:
            if (st.qon || st.qson) MK_V("render pass ended with an active query");
            if (st.condon && st.cond_in) MK_V("render pass ended inside a conditional block");
            if (st.rp_real && st.sub + 1 != st.rp_real->rp.nsub) MK_V("render pass ended in subpass %u of %u", st.sub, st.rp_real->rp.nsub);   // [P10]
            for (int a = 0; a < 12; a++) if (st.fbr[a] & st.awr[a]) MK_V("attachment %d (image %#llx) is sampled by a draw of the subpass and written in it (a feedback loop with a write)", a, (unsigned long long)st.att_img[a]);   // [ETERNAL 5.17]
            if (st.rp_real) for (uint32_t a = 0; a < st.rp_real->rp.natt && a < 12; a++) {   // [ETERNAL 5.3а] the store ops: NONE keeps memory only when nothing of the pass wrote it
                const VkAttachmentDescription *ad = &st.rp_real->rp.att[a];
                const int none = ad->storeOp == VK_ATTACHMENT_STORE_OP_NONE || ad->stencilStoreOp == VK_ATTACHMENT_STORE_OP_NONE;
                if (none) mk_store_none++;
                if (none && st.awr[a]) MK_V("attachment %u (image %#llx) begun STORE_OP_NONE is written in its pass (its content is undefined after it)", a, (unsigned long long)st.att_img[a]);
                mk_obj *im = st.att_img[a] ? mk_find(st.att_img[a], MK_IMAGE) : NULL;   // the depth content model: an undefined store leaves garbage
                if (im && mk_depth_on && (ad->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE || (none && st.awr[a]))) mk_dfill(im, st.area.offset.x, st.area.offset.y, st.area.extent.width, st.area.extent.height, 0x5a5a);
            }
            memset(st.fbr, 0, sizeof st.fbr); memset(st.awr, 0, sizeof st.awr);
            if (st.rp && st.fb) for (uint32_t i = 0; i < st.rp->rp.natt && i < 12; i++) { mk_obj *im = st.att_img[i] ? mk_find(st.att_img[i], MK_IMAGE) : NULL; if (im) im->gpu_layout = st.rp->rp.att[i].finalLayout; }
            st.in = 0; st.rp = st.fb = NULL; st.rp_real = NULL; st.sub = 0; st.contents = 0; memset(st.att_img, 0, sizeof st.att_img);
            break;
        case MK_E_CLEAR_ATT:
            if (!st.rp) break;
            for (uint32_t i = 0; i < e->n; i++) {
                const VkClearAttachment *ca = &e->ca[i];
                if (ca->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) {
                    if (ca->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || ca->colorAttachment >= st.rp->rp.ncolor || st.rp->rp.color[ca->colorAttachment].attachment == VK_ATTACHMENT_UNUSED) MK_V("colour attachment %u is not in the subpass", ca->colorAttachment);
                    else if (st.rp->rp.color[ca->colorAttachment].attachment < 12) st.awr[st.rp->rp.color[ca->colorAttachment].attachment] = 1;   // [ETERNAL 5.3а]
                } else if (!st.rp->rp.has_depth || (ca->aspectMask & ~mk_fmt_aspects(st.rp->rp.att[st.rp->rp.depth.attachment].format))) MK_V("depth / stencil clear (aspect %#x) without such an attachment", ca->aspectMask);
                else if (st.rp->rp.depth.attachment < 12) st.awr[st.rp->rp.depth.attachment] |= mk_ds_aspects ? (uint8_t)(((ca->aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) ? 1 : 0) | ((ca->aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) ? 2 : 0)) : 1;   // [ETERNAL 5.17]; [5.8] by aspect
            }
            for (uint32_t i = 0; i < e->u[0] && i < 2; i++) {
                const VkClearRect *r = &e->cr[i];
                if (r->rect.offset.x < st.area.offset.x || r->rect.offset.y < st.area.offset.y || r->rect.offset.x + r->rect.extent.width > st.area.offset.x + st.area.extent.width ||
                    r->rect.offset.y + r->rect.extent.height > st.area.offset.y + st.area.extent.height || !r->rect.extent.width || !r->rect.extent.height) MK_V("clear rect outside the render area");
                if (r->baseArrayLayer != 0 || r->layerCount != 1) MK_V("clear rect layers %u+%u of a 1-layer framebuffer", r->baseArrayLayer, r->layerCount);
            }
            break;
        case MK_E_BIND_PIPE: {
            mk_obj *p = mk_find(e->a[0], MK_PIPE); if (!p) { MK_V("dead pipeline"); break; }
            mk_use(cbo, e->a[0]);
            if ((e->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE) != (p->compute != 0)) MK_V("pipeline bound at the wrong bind point");
            if (e->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE) st.cpipe = e->a[0]; else st.gpipe = e->a[0];
            break;
        }
        case MK_E_BIND_SETS: {
            mk_obj *pl = mk_find(e->a[0], MK_PL);
            if (!pl) { MK_V("dead set / pipeline layout"); break; }
            for (uint32_t j = 0; j < e->u[2] && j < 3; j++) {   // [ETERNAL 2.3] sets first..first+n-1; the dynamic offsets belong to the last one (the users bind one dynamic set per call)
                const uint32_t k = e->u[1] + j; mk_obj *s = mk_find(e->a[1 + j], MK_DSET);
                if (!s || k >= 4) { MK_V("dead set / pipeline layout"); continue; }
                if (pl->nset <= k || MK_H(pl->setl[k]) != MK_H(s->set_layout)) { MK_V("set of layout %#llx bound at %u with a pipeline layout of set layout %#llx there", (unsigned long long)MK_H(s->set_layout), k, (unsigned long long)(pl->nset > k ? MK_H(pl->setl[k]) : 0)); continue; }
                const int last = j + 1 == e->u[2];
                if (e->u[0] == VK_PIPELINE_BIND_POINT_COMPUTE) { if (!k) { st.cset = e->a[1 + j]; st.clayout = e->a[0]; st.cndyn = last ? e->n : 0; memcpy(st.cdyn, e->dyn, sizeof st.cdyn); } }
                else {
                    st.gsetk[k] = e->a[1 + j]; st.glayoutk[k] = e->a[0]; st.gndynk[k] = last ? e->n : 0; memcpy(st.gdynk[k], e->dyn, sizeof st.gdynk[k]);
                    if (!k) { st.gset = st.gsetk[0]; st.glayout = st.glayoutk[0]; st.gndyn = st.gndynk[0]; memcpy(st.gdyn, st.gdynk[0], sizeof st.gdyn); }
                }
            }
            break;
        }
        case MK_E_BIND_VB:
            for (uint32_t i = 0; i < e->u[1] && i < 4; i++) if (e->u[0] + i < 16) { st.vb[e->u[0] + i] = e->a[i]; st.vboff[e->u[0] + i] = e->off[i]; mk_use(cbo, e->a[i]); if (!mk_find(e->a[i], MK_BUFFER)) MK_V("dead vertex buffer"); }
            break;
        case MK_E_PUSH: if (e->u[6] & VK_SHADER_STAGE_ALL_GRAPHICS) st.gpush = e->a[0]; break;   // [ETERNAL 3.7]
        case MK_E_BIND_IB: st.ib = e->a[0]; st.iboff = e->off[0]; st.itype = e->u[0]; mk_use(cbo, e->a[0]); if (!mk_find(e->a[0], MK_BUFFER)) MK_V("dead index buffer"); break;
        case MK_E_VIEWPORT: if (e->u[0] || e->u[1] != 1 || !(e->vp.width > 0) || e->vp.height == 0) MK_V("viewport %g x %g", e->vp.width, e->vp.height); st.vp = 1; st.vpv = e->vp; break;
        case MK_E_SCISSOR: if (e->u[0] || e->u[1] != 1 || e->rect.offset.x < 0 || e->rect.offset.y < 0) MK_V("scissor %d,%d", e->rect.offset.x, e->rect.offset.y); st.sc = 1; st.scr = e->rect; break;
        case MK_E_DRAW: case MK_E_DRAW_IDX: {
            if (!st.in || !st.rp) break;
            mk_obj *p = st.gpipe ? mk_find(st.gpipe, MK_PIPE) : NULL;
            if (!p || p->compute) { MK_V("draw without a graphics pipeline"); break; }
            mk_obj *prp = mk_any(MK_H(p->gp.pass));
            if (!prp || !mk_rp_compat(&prp->rp, &st.rp->rp)) MK_V("pipeline built for a render pass incompatible with the open one");
            if (p->gp.subpass != st.sub) MK_V("pipeline of subpass %u drawn in subpass %u", p->gp.subpass, st.sub);   // [P10]
            if (st.rp->rp.has_depth && st.rp->rp.depth.attachment < 12 && p->gp.has_ds && !p->gp.rs.rasterizerDiscardEnable &&
                ((p->gp.ds.depthTestEnable && p->gp.ds.depthWriteEnable) || (p->gp.ds.stencilTestEnable && (p->gp.ds.front.failOp || p->gp.ds.front.passOp || p->gp.ds.front.depthFailOp ||
                 p->gp.ds.back.failOp || p->gp.ds.back.passOp || p->gp.ds.back.depthFailOp)))) {   // [ETERNAL 5.17] the draw writes depth / stencil (a stencil op other than KEEP = 0)
                const int dz = p->gp.ds.depthTestEnable && p->gp.ds.depthWriteEnable;   // [5.8] by aspect
                st.awr[st.rp->rp.depth.attachment] |= mk_ds_aspects ? (uint8_t)((dz ? 1 : 0) | (p->gp.ds.stencilTestEnable && (p->gp.ds.front.failOp || p->gp.ds.front.passOp || p->gp.ds.front.depthFailOp ||
                    p->gp.ds.back.failOp || p->gp.ds.back.passOp || p->gp.ds.back.depthFailOp) ? 2 : 0)) : 1;
                if (st.rp->rp.depth.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) MK_V("draw writes depth / stencil in a read-only depth layout");
            }
            if (!p->gp.rs.rasterizerDiscardEnable) for (uint32_t c = 0; c < st.rp->rp.ncolor && c < p->gp.natt; c++)   // [ETERNAL 5.3а] colour writes (a write mask on: written)
                if (st.rp->rp.color[c].attachment < 12 && p->gp.att[c].colorWriteMask) st.awr[st.rp->rp.color[c].attachment] = 1;
            int dvp = 0, dsc = 0; for (uint32_t i = 0; i < p->gp.ndyn; i++) { dvp |= p->gp.dyn[i] == VK_DYNAMIC_STATE_VIEWPORT; dsc |= p->gp.dyn[i] == VK_DYNAMIC_STATE_SCISSOR; }
            if (dvp && !st.vp) MK_V("draw without a viewport");
            if (dsc && !st.sc) MK_V("draw without a scissor");
            if (st.sc && (st.scr.offset.x < st.area.offset.x || st.scr.offset.y < st.area.offset.y || st.scr.offset.x + st.scr.extent.width > st.area.offset.x + st.area.extent.width ||
                          st.scr.offset.y + st.scr.extent.height > st.area.offset.y + st.area.extent.height)) MK_V("scissor %d,%d %ux%u outside the render area %ux%u", st.scr.offset.x, st.scr.offset.y, st.scr.extent.width, st.scr.extent.height, st.area.extent.width, st.area.extent.height);
            for (uint32_t i = 0; i < p->gp.nbind; i++) { const uint32_t b = p->gp.bind[i].binding; if (b >= 16 || !st.vb[b]) MK_V("vertex binding %u not bound", b); }
            if (e->op == MK_E_DRAW_IDX) {
                mk_obj *ib = st.ib ? mk_find(st.ib, MK_BUFFER) : NULL;
                if (!ib) MK_V("indexed draw without an index buffer");
                else { const uint64_t isz = st.itype == VK_INDEX_TYPE_UINT32 ? 4 : 2; if (st.iboff + ((uint64_t)e->u[2] + e->u[0]) * isz > ib->size) MK_V("indices beyond the index buffer"); }
            }
            for (uint32_t m = 0; m < p->gp.nst && m < 2; m++) {   // [ETERNAL 3.7] a stage declaring push constants: pushed with a layout of the same ranges
                mk_obj *mo = mk_any(MK_H(p->gp.module[m])); if (!mo || !mo->pcvar) continue;
                mk_obj *gl = mk_any(MK_H(p->gp.layout)), *pp = st.gpush ? mk_any(st.gpush) : NULL; int ok = gl && pp && pp->npcr == gl->npcr && !memcmp(pp->pcr, gl->pcr, sizeof gl->pcr[0] * gl->npcr);
                int covered = 0; for (uint32_t k = 0; gl && k < gl->npcr; k++) covered |= (gl->pcr[k].stageFlags & p->gp.stage[m]) != 0;
                if (!covered) MK_V("a stage with push constants (%#x) and no push range of its stage in the pipeline layout", (unsigned)p->gp.stage[m]);
                else if (!ok) MK_V("draw of a stage with push constants: none pushed in this buffer with a layout of the same ranges");
            }
            { mk_obj *gpl = mk_any(MK_H(p->gp.layout)); const uint32_t nsk = gpl ? (gpl->nset < 4 ? gpl->nset : 4) : 1;   // [ETERNAL 2.3] every set of the layout
              for (uint32_t k = 0; k < nsk; k++) mk_v_setk(cbo, &st, st.gsetk[k], MK_H(p->gp.layout), st.glayoutk[k], st.gdynk[k], st.gndynk[k], k); }
            break;
        }
        case MK_E_DISPATCH: {
            mk_obj *p = st.cpipe ? mk_find(st.cpipe, MK_PIPE) : NULL;
            if (!p || !p->compute) { MK_V("dispatch without a compute pipeline"); break; }
            mk_v_set(cbo, &st, st.cset, MK_H(p->cs_layout), st.clayout, st.cdyn, st.cndyn);
            break;
        }
        case MK_E_COPY_IMG_BUF: {   // [stage 5.1 A5]
            mk_obj *im = mk_v_img(cbo, e->a[0]); mk_use(cbo, e->a[1]);
            if (im && (im->gpu_layout != e->l0 || (e->l0 != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && e->l0 != VK_IMAGE_LAYOUT_GENERAL))) MK_V("source layout %d, the image is in %d", (int)e->l0, (int)im->gpu_layout);
            if (!mk_find(e->a[1], MK_BUFFER)) MK_V("dead destination buffer");
            break;
        }
        default: break;
        }
        mk_dmodel(&st, e);   // [stage 5.1 A5] the depth content model (mk_depth_on only)
    }
    if (stp) { stp->qon = st.qon; stp->condon = st.condon; memcpy(stp->fbr, st.fbr, sizeof st.fbr); memcpy(stp->awr, st.awr, sizeof st.awr); }   // [ETERNAL 5.17]
    mk_v_cb = cb_up;
}

#ifdef VKN_MOCK_SHLIB
// ---------------------------------------------------------------- the shader loader of mode 1 (vkn_shlib.h; it took over the translator's doors)
typedef struct mk_bundle { char key[17]; xbg_vkn_stage st; } mk_bundle;
static mk_bundle mk_bundles[64]; static int mk_nbundles;   // (the whole stage-3 suite with test_rt's extensions adds more than 32)
static int mk_xbg_down;                         // vkn_shlib_shader returns -1 (the library not initialised)
static pthread_t mk_main_thread;
static int mk_xbg_calls, mk_xbg_off_main, mk_key_calls, mk_alpha_calls, mk_retype_calls, mk_variant_off_main;
static uint32_t mk_alpha_func; static float mk_alpha_ref; static uint64_t mk_retype_code; static void *mk_variant_xs;
// gate: while mk_gate_on, vkn_shlib_shader for the key mk_gate_key blocks (the worker stays inside the call)
static pthread_mutex_t mk_gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t mk_gate_cv = PTHREAD_COND_INITIALIZER;
static int mk_gate_on, mk_gate_inside; static char mk_gate_key[17];

static MK_U xbg_vkn_stage *mk_bundle_add(const char *key, uint32_t stage) {
    if (mk_nbundles >= (int)(sizeof mk_bundles / sizeof mk_bundles[0])) { fprintf(stderr, "mk_bundle_add: the bundle table is full\n"); abort(); }
    mk_bundle *b = &mk_bundles[mk_nbundles++]; memset(b, 0, sizeof *b);
    memcpy(b->key, key, 16); b->key[16] = 0;
    b->st.stage = stage; b->st.shader = (void *)(uintptr_t)(0x5a000 + 0x100 * mk_nbundles);
    b->st.module = (VkShaderModule)(uintptr_t)(0x6a0000ull + 0x100 * mk_nbundles);
    return &b->st;
}
static MK_U void mk_bind(xbg_vkn_stage *s, uint32_t orig, uint32_t type, uint32_t source, uint32_t slot, uint32_t bytes) {
    xbg_shader_binding *b = &s->bindings[s->binding_count++]; memset(b, 0, sizeof *b);
    b->binding = orig * 6 + s->stage; b->type = type; b->count = 1; b->bytes = bytes; b->source = source; b->slot = slot; b->sampler_slot = 0xffffffffu;
}
int xbg_shader_program_key(const void *control, const void *code, char out_hex17[17]) {
    (void)code; __atomic_add_fetch(&mk_key_calls, 1, __ATOMIC_RELAXED);
    const char *c = (const char *)control;
    if (c[0] == '!') return -1;
    memcpy(out_hex17, c, 16); out_hex17[16] = 0;
    return 0;
}
int vkn_shlib_on(void) { return 1; }
int vkn_shlib_shader(const char *key, const void *control, const void *code, xbg_vkn_stage *out) {
    (void)control; (void)code;
    __atomic_add_fetch(&mk_xbg_calls, 1, __ATOMIC_RELAXED);
    if (pthread_equal(pthread_self(), mk_main_thread)) __atomic_add_fetch(&mk_xbg_off_main, 0, __ATOMIC_RELAXED); else __atomic_add_fetch(&mk_xbg_off_main, 1, __ATOMIC_RELAXED);
    pthread_mutex_lock(&mk_gate_mu);
    if (mk_gate_on && !strcmp(key, mk_gate_key)) { mk_gate_inside = 1; pthread_cond_broadcast(&mk_gate_cv); while (mk_gate_on) pthread_cond_wait(&mk_gate_cv, &mk_gate_mu); mk_gate_inside = 0; }
    pthread_mutex_unlock(&mk_gate_mu);
    if (mk_xbg_down) return -1;
    for (int i = 0; i < mk_nbundles; i++) if (!strcmp(mk_bundles[i].key, key)) { *out = mk_bundles[i].st; return 0; }
    return 1;
}
VkShaderModule vkn_shlib_alpha_module(void *shader, uint32_t func, float ref) {
    mk_alpha_calls++; mk_alpha_func = func; mk_alpha_ref = ref; mk_variant_xs = shader;
    if (!pthread_equal(pthread_self(), mk_main_thread)) mk_variant_off_main++;
    return (VkShaderModule)(uintptr_t)(0x7a00000ull + func);
}
VkShaderModule vkn_shlib_retype_module(void *shader, uint64_t code) {
    mk_retype_calls++; mk_retype_code = code; mk_variant_xs = shader;
    if (!pthread_equal(pthread_self(), mk_main_thread)) mk_variant_off_main++;
    return (VkShaderModule)(uintptr_t)(0x7b00000ull + (code & 0xffff));
}
// [P10 fix 2] the render-scale floats sb._m5[i] at byte 192 + 16 i (std140 float array: stride 16), as xbg_vulkan.cpp writes them (the
// mock wrote them in a row before, which hid the stride bug of the tile pass's check); mk_support_m5_1: the value of _m5[1] (a test sets
// it to something else than 1 to see the tile pass refuse)
static float mk_support_m5_1 = 1.0f;
void xbg_support_defaults(void *bytes1392, float width, float height) {   // the layout of vkn_shader.h's comment (xbg_vulkan.cpp)
    float *f = (float *)bytes1392; memset(bytes1392, 0, 1392);
    f[144 / 4] = 1.0f / width; f[148 / 4] = 1.0f / height; f[160 / 4] = width; f[164 / 4] = height;
    for (int i = 0; i < 73; i++) f[192 / 4 + 4 * i] = i == 1 ? mk_support_m5_1 : 1.0f;
}
#endif   // VKN_MOCK_SHLIB
// ---------------------------------------------------------------- [stage 5.5] the canonical journal (mk_jr_on; test_rt)
typedef struct mk_jr_rec { uint64_t h; uint32_t nev, ndraw; } mk_jr_rec;
static mk_jr_rec *mk_jr; static uint32_t mk_jr_n, mk_jr_cap;
// [rt P6] a value that is a handle of this mock as (kind, number among its kind): a run that makes fewer objects of one kind (descriptor
// sets reused) names the objects of the other kinds the same
static uint64_t mk_jr_hnd(uint64_t v) {
    if (v < MK_BASE || (v - MK_BASE) % MK_STEP) return v;
    const uint64_t i = (v - MK_BASE) / MK_STEP;
    if (i >= mk_nobj) return v;
    const mk_obj *o = mk_obj_tab[i];
    return 0xC0DE000000000000ull | (uint64_t)o->kind << 40 | o->kser;
}
static uint64_t mk_jr_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static uint64_t mk_jr_bytes(uint64_t h, const void *p, uint64_t n) { const uint8_t *b = (const uint8_t *)p; for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull; return h; }
// The last event of op in cb's recording before `to` (BIND_VB: the one that set `binding`); NULL = none.
static const mk_ev *mk_jr_last(VkCommandBuffer cb, uint64_t from, uint64_t to, int op, int binding, int bp) {
    for (uint64_t s = to; s-- > from && s >= mk_ev_base;) {
        const mk_ev *e = mk_ev_at(s);
        if (!e || e->cb != cb || e->op != op) continue;
        if (op == MK_E_BIND_VB && !((uint32_t)binding >= e->u[0] && (uint32_t)binding < e->u[0] + e->u[1])) continue;
        if (op == MK_E_BIND_PIPE && (int)e->u[0] != bp) continue;
        return e;
    }
    return NULL;
}
static uint64_t mk_jr_buf(uint64_t h, uint64_t buf, uint64_t off, uint64_t len) {   // the bytes of a buffer range (clamped), under mk_mu
    mk_obj *o = mk_any(buf);
    if (!o || o->kind != MK_BUFFER || !o->cpu) return mk_jr_mix(h, 0xdead);
    if (off > o->size) return mk_jr_mix(h, 0xbeef);
    if (len > o->size - off) len = o->size - off;
    return mk_jr_bytes(mk_jr_mix(h, len), (const uint8_t *)o->cpu + off, len);
}
static uint64_t mk_jr_draw(VkCommandBuffer cb, const mk_ev *e, int indexed) {
    mk_obj *co = mk_any(MK_H(cb));
    if (!co) return 0;
    const uint64_t from = co->ev_first, to = e->seq;
    const mk_ev *bp = mk_jr_last(cb, from, to, MK_E_BIND_PIPE, 0, (int)VK_PIPELINE_BIND_POINT_GRAPHICS);
    mk_obj *po = bp ? mk_any(bp->a[0]) : NULL;
    uint64_t h = 0x5a5a;
    int64_t vmin = 0, vmax = -1;
    const uint32_t inst = e->u[1], finst = indexed ? e->u[4] : e->u[3];
    if (indexed) {
        const mk_ev *ib = mk_jr_last(cb, from, to, MK_E_BIND_IB, 0, 0);
        if (!ib) return 0xbad1;
        const uint32_t isz = ib->u[0] == (uint32_t)VK_INDEX_TYPE_UINT32 ? 4 : 2;
        mk_obj *bo = mk_any(ib->a[0]);
        const uint64_t at = ib->off[0] + (uint64_t)e->u[2] * isz, n = (uint64_t)e->u[0] * isz;
        if (!bo || !bo->cpu || at + n > bo->size) return 0xbad2;
        const uint8_t *ix = (const uint8_t *)bo->cpu + at;
        h = mk_jr_bytes(h, ix, n);
        int64_t mn = INT64_MAX, mx = -1;
        for (uint32_t i = 0; i < e->u[0]; i++) { uint32_t v = 0; memcpy(&v, ix + (uint64_t)i * isz, isz); if ((int64_t)v < mn) mn = v; if ((int64_t)v > mx) mx = v; }
        if (mx >= 0) { vmin = (int32_t)e->u[3] + mn; vmax = (int32_t)e->u[3] + mx; }
    } else if (e->u[0]) { vmin = e->u[2]; vmax = (int64_t)e->u[2] + e->u[0] - 1; }
    if (po && po->kind == MK_PIPE && !po->compute)
        for (uint32_t i = 0; i < po->gp.nbind; i++) {
            const VkVertexInputBindingDescription *b = &po->gp.bind[i];
            const mk_ev *vb = mk_jr_last(cb, from, to, MK_E_BIND_VB, (int)b->binding, 0);
            h = mk_jr_mix(h, b->binding);
            if (!vb) { h = mk_jr_mix(h, 0xbad3); continue; }
            const uint32_t k = b->binding - vb->u[0];
            const uint64_t buf = vb->a[k], off = vb->off[k];
            if (!b->stride) { h = mk_jr_buf(h, buf, off, 16); continue; }
            if (b->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE) { h = mk_jr_buf(h, buf, off + (uint64_t)finst * b->stride, (uint64_t)inst * b->stride); continue; }
            if (vmax < vmin || vmin < 0) { h = mk_jr_mix(h, 0x7e57); continue; }
            h = mk_jr_buf(h, buf, off + (uint64_t)vmin * b->stride, (uint64_t)(vmax - vmin + 1) * b->stride);
        }
    return h;
}
static int mk_jr_recording(void) {   // under mk_mu: a command buffer that began since the log's start is still recording
    for (uint32_t i = 0; i < mk_nobj; i++) { const mk_obj *o = mk_obj_tab[i]; if (o->kind == MK_CB && o->live && o->cb_state == 1 && o->ev_first >= mk_ev_base) return 1; }
    return 0;
}
static void mk_jr_submit(mk_obj *cbo, VkCommandBuffer cb, const mk_ev *sub) {   // under mk_mu
    uint64_t h = 0x6a09e667f3bcc908ull; uint32_t nev = 0, nd = 0;
    for (uint64_t s = cbo->ev_first; s <= sub->seq; s++) {
        const mk_ev *e = mk_ev_at(s);
        if (!e || e->cb != cb) continue;
        const int op = e->op;
        if (op == MK_E_TIMESTAMP || op == MK_E_RESET_QP || op == MK_E_BIND_VB || op == MK_E_BIND_IB) continue;
        nev++; h = mk_jr_mix(h, (uint64_t)op);
        if (op == MK_E_DRAW || op == MK_E_DRAW_IDX) {   // counts, first instance, the predicate's verdict, the bytes read
            nd++; h = mk_jr_mix(h, e->u[0]); h = mk_jr_mix(h, e->u[1]); h = mk_jr_mix(h, op == MK_E_DRAW_IDX ? e->u[4] : e->u[3]); h = mk_jr_mix(h, e->u[7]); h = mk_jr_mix(h, e->jh);
            continue;
        }
        if (op == MK_E_SUBMIT) { h = mk_jr_mix(h, mk_jr_hnd(e->a[0])); continue; }
        if (op == MK_E_BIND_SETS) {   // [rt P6] the set by what it holds (descriptors in binding order, a dynamic offset added to its descriptor's),
                                      // not by its handle: a set reused / made fresh with the same content, or an offset moved between the
                                      // descriptor and the dynamic offset, reads the same
            mk_obj *so = mk_any(e->a[1]);   // (under mk_mu)
            h = mk_jr_mix(h, e->u[0]); h = mk_jr_mix(h, mk_jr_hnd(e->a[0])); h = mk_jr_mix(h, e->u[1]); h = mk_jr_mix(h, e->u[2]);
            if (!so || so->kind != MK_DSET) { h = mk_jr_mix(h, e->a[1]); for (uint32_t k = 0; k < e->n; k++) h = mk_jr_mix(h, e->dyn[k]); continue; }
            uint8_t used[256]; memset(used, 0, sizeof used); uint32_t kd = 0;
            for (uint32_t c = 0; c < so->ndw && c < 256; c++) {
                uint32_t best = ~0u;
                for (uint32_t j = 0; j < so->ndw && j < 256; j++) if (!used[j] && (best == ~0u || so->dw[j].binding < so->dw[best].binding ||
                    (so->dw[j].binding == so->dw[best].binding && so->dw[j].elem < so->dw[best].elem))) best = j;
                if (best == ~0u) break;
                used[best] = 1; const mk_dw *x = &so->dw[best];
                h = mk_jr_mix(h, (uint64_t)x->binding << 32 | x->elem); h = mk_jr_mix(h, (uint64_t)x->type);
                if (mk_is_buf_desc(x->type)) {
                    uint64_t off = x->off;
                    if (x->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || x->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) off += kd < e->n ? e->dyn[kd++] : 0;
                    h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->buf))); h = mk_jr_mix(h, off); h = mk_jr_mix(h, x->range);
                } else { h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->view))); h = mk_jr_mix(h, mk_jr_hnd(MK_H(x->smp))); h = mk_jr_mix(h, (uint64_t)x->layout); }
            }
            continue;
        }
        for (int i = 0; i < 4; i++) h = mk_jr_mix(h, mk_jr_hnd(e->a[i]));
        for (int i = 0; i < 8; i++) h = mk_jr_mix(h, e->u[i]);
        h = mk_jr_mix(h, (uint64_t)e->l0 << 32 | (uint32_t)e->l1);
        h = mk_jr_bytes(h, &e->r, sizeof e->r); h = mk_jr_bytes(h, &e->rect, sizeof e->rect); h = mk_jr_bytes(h, &e->vp, sizeof e->vp);
        h = mk_jr_mix(h, e->n); h = mk_jr_bytes(h, e->cv, sizeof e->cv); h = mk_jr_bytes(h, e->ca, sizeof e->ca); h = mk_jr_bytes(h, e->cr, sizeof e->cr);
        h = mk_jr_bytes(h, e->dyn, sizeof e->dyn); h = mk_jr_bytes(h, e->off, sizeof e->off); h = mk_jr_bytes(h, e->ic, sizeof e->ic);
        h = mk_jr_bytes(h, e->ib, sizeof e->ib); h = mk_jr_mix(h, (uint64_t)e->filter);
    }
    if (mk_jr_n == mk_jr_cap) { mk_jr_cap = mk_jr_cap ? 2 * mk_jr_cap : 1024; mk_jr = (mk_jr_rec *)realloc(mk_jr, mk_jr_cap * sizeof *mk_jr); }
    if (mk_jr) { mk_jr[mk_jr_n].h = h; mk_jr[mk_jr_n].nev = nev; mk_jr[mk_jr_n].ndraw = nd; mk_jr_n++; }
}
#endif
