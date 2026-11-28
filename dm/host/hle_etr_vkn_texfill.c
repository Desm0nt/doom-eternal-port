// [ETERNAL route B] Package 2.12 (docs/NATIVE_PLAN_2026-11-25.md 3.6, row 2.12): texture fill at DM_VK_NATIVE=1. See hle_etr_vkn_texfill.h.
// main = main.raw of update v983040 (the signals and their decoding live in hle_etr_vkn_tex.c; this file has no game addresses).
//
// Why it exists: package 1.5 makes our VkImage per NVN texture and the heap points at it, the draws of 2.3 sample it, but the texels stay in
// the texture's storage in its pool (where the engine writes them and where the Switch GPU reads them). Phone run С4/1 (fast26): the Bink
// menu video solid green (all-zero Y / Cr / Cb planes), everything after it black.
//
// A fill = one subresource (level, layer; a 3D level with all its slices) copied from the storage into the image:
//   1. the bytes are taken NOW, on the signalling thread (the engine's writes before the signal are complete; what it writes after the
//      signal belongs to the next signal). Default: a snapshot into a staging block (VKN_ARENA_STAGING: host-visible, persistently
//      mapped). Why a snapshot and not the pool's own buffer (decided from the callers, docs/native/ETR-MAP-1.md 6 + plan 3.6 [2.12]):
//        - 13 118 of the 35 901 textures of the С4/1 menu run live in VIRTUAL pools (type 7): their pages are the HLE's memfd aliases,
//          no VkBuffer of ours covers them - the CPU must read them anyway;
//        - the Bink planes (`_binkY/Cr/Cb/A`, two of each) are rewritten by the decoder job every other frame on a thread of its own, so
//          a copy that runs one submit later from the live storage could read the NEXT frame's half-written plane;
//        - the snapshot costs one memcpy of what the engine itself just memcpy'd (TexUpload / TexUpload2 / StreamUpload copy whole
//          levels from file buffers): the same CPU cost again, no GPU-visible race.
//      DM_VK_NATIVE_TEXFILL_SRC=1 reads storage that lies in one of OUR pools (types 0-3, hle_etr_vkn_pool.c) straight from the pool's
//      VkBuffer instead (no CPU copy; the A/B for load time), virtual-pool storage still snapshots.
//   2. the layout: Tegra block-linear storage is de-swizzled - on the GPU by the translator's shader (dm/gfx/vulkan/engine/
//      xbg_deswizzle.comp, xbg_deswizzle_math.h: proven on the phone as the old path's gpudesw) from a device scratch buffer into a second
//      one, then vkCmdCopyBufferToImage; on the CPU (the same address math as dm/gfx/tex/nvn_deswizzle.c, bounded by the storage) into the
//      staging block when the GPU route does not take it (DM_VK_NATIVE_TEXFILL_GPU=0, pitch not a multiple of 4, a level bigger than the
//      scratch, 3-byte texels, a substitute format). LINEAR textures (the Bink planes: R8, pitch layout) are copied as they are with
//      bufferRowLength = the NVN stride (no repacking).
//   3. a format the device lacks (hle_etr_vkn_tex.c substitute()): BC -> the CPU decoder nvn_bcdec (RGBA8 / R8 / RG8 / RGBA16F, exactly the
//      substitute formats); RGB -> RGBA with alpha = one; ASTC substitutes and depth / stencil formats are not filled (counted "format").
//      [2.12 26.11] Not done here: the GPU BC route of DOS2 (dm/gfx/vkn/vkn_bcgpu.c) needs the translator doors of vkn_shlib_bc.cpp, which
//      the Eternal build does not compile (dm/android/CMakeLists.txt globs *.c), and the setup ASTC pack (vkn_astc.c) must choose the image
//      format at creation (image_for in hle_etr_vkn_tex.c). The phone's Turnip samples BC natively: neither matters for С4.
//   4. recording: into the frame PROLOGUE (vkn_mtf_prologue: under the frame queue's lock, from any thread; the next vkQueueSubmit runs it
//      before every context buffer it carries - and before every later submit). The image keeps its ONE resting layout (vkn_rpass.h): it
//      enters it first if it never did (vkn_rp_use, also in the prologue), then whole-image barriers rest -> TRANSFER_DST -> rest around the
//      copy (the mock validator tracks layouts per image; the old path's transitions were whole-image too); an image resting in GENERAL
//      (storage images) is copied in GENERAL between two memory barriers. The scratch buffers are reused in queue order: every GPU-route
//      fill begins with an ALL_COMMANDS barrier (its first scope covers every earlier submission), as vkn_bcgpu's batches.
//   5. staging lifetime: a block is freed when the submit carrying the prologue finished: the serial is read AFTER recording
//      (vkn_mtf_queued() + 1: the first item queued after our recording goes in that submit or a later one, so vkn_mtf_done of it implies
//      ours ran).
// Switches (read once at install, DM_VK_NATIVE=1 only; =0 / =2 never fill):
//   DM_VK_NATIVE_TEXFILL            1 (default) fill; 0 off (as fast26); 2 fill + verify: the first DM_VK_NATIVE_TEXFILL_VERIFY_N (64) fills
//                                   read the subresource back (vkCmdCopyImageToBuffer in the same prologue) and compare it with a CPU
//                                   reference (CPU de-swizzle / decode of the same bytes); a mismatch is a red line (first 16) and counted
//   DM_VK_NATIVE_TEXFILL_GPU        1 (default) GPU de-swizzle where it fits; 0 CPU only
//   DM_VK_NATIVE_TEXFILL_SRC        0 (default) snapshot; 1 our pool's VkBuffer where the storage lies in one
//   DM_VK_NATIVE_TEXFILL_SCRATCH_MB 32: each of the two device scratch buffers of the GPU route (a level above it goes to the CPU)
//   DM_VK_NATIVE_TEXFILL_STAGE_MB   512: staging held by unfinished fills above this is counted "over the cap" (a red line once)
//   DM_VK_NATIVE_TEXFILL_ASTC0      [2.12b] 1 (default): every all-zero 16-byte piece of an ASTC snapshot -> the void extent of transparent
//                                   black (vkn_astc_sanitize; an all-zero ASTC block decodes to the error colour = the magenta of С4/1
//                                   fast27); ASTC never takes the pool-buffer source then; 0 = the bytes as they are
//   DM_VK_NATIVE_TEXFILL_FALLBACK   [2.12b] 1 (default): the 10 s census fills every sampled texture no signal reached (hle_etr_vkn_tex.c
//                                   never_filled) whole from its storage, once a texture (red line, counted); 0 = only report it
// [2.12b 26.11] Phone run С4/1 fast27 (lobby): magenta on the floor / armour / portal = 109 streamed ASTC textures of virtual pools that
// were never filled: every one of the 5338 TexFlushOnly signals was refused as "geometry" because hle_etr_vkn_tex.c read its request's
// +0x18 as a level - it is the BYTES the stream decoder wrote (flushonly_fill there). The geometry skips are now counted by site.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_pool.h"
#include "../gfx/vkn/vkn_astc.h"   // [2.12b] vkn_astc_sanitize
#include "../gfx/tex/nvn_bcdec.h"
#include "../gfx/tex/nvn_deswizzle.h"
#include "../gfx/vulkan/engine/xbg_deswizzle_spv.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_pool.h"
#include "hle_etr_vkn_texfill.h"
// [ghost5 28.11] DM_VK_NATIVE_TEXSUM: ../gfx/nvn/nvn_texsum.c (weak: the host tests link without it; the header is not copied with them)
int dm_texsum_on(int path) __attribute__((weak));
void dm_texsum_fill(int path, const char *what, uint64_t serial, const void *mem, uint64_t size, const void *out, uint64_t nout, unsigned level, unsigned layer) __attribute__((weak));
static int texsum(void) { return dm_texsum_on && dm_texsum_fill && dm_texsum_on(1); }
#include "hle_etr_vkn_bc.h"   // [4.3 27.11] the GPU BC routes (weak)
#include "../gfx/vkn/vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL: modules / compute pipelines under the creation lock (hle_etr_vkn_drv.c; weak)
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak)
int etr_vkn_ghost_tex(int ev, const etr_gw_tex *t, int detail) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
static const char *const k_kind[ETR_TF_KINDS] = {"WriteTexels", "FlushTexels", "TexUpload", "TexUpload2", "StreamUpload", "TexFlushOnly", "FlushMappedRange", "other", "census fallback"};
static const char *const k_geom[ETR_TF_GEOM_N] = {"level", "layer", "LINEAR sub", "LINEAR span", "BL shape", "beyond storage", "CPU"};
const char *etr_vkn_texfill_kind_name(int k) { return k >= 0 && k < ETR_TF_KINDS ? k_kind[k] : "?"; }

static int g_level, g_gpu_on = 1, g_src_pool, g_red_cap, g_astc0 = 1, g_fallback = 1;   // [2.12b] g_astc0 / g_fallback: DM_VK_NATIVE_TEXFILL_ASTC0 / _FALLBACK
static uint64_t g_scratch_want = 32ull << 20, g_stage_cap = 512ull << 20;
static _Atomic int g_verify_left;
int etr_vkn_texfill_level(void) { return g_level; }
int etr_vkn_texfill_fallback(void) { return g_level > 0 && g_fallback; }

// ---------------------------------------------------------------- counters
static _Atomic uint64_t c_fill[ETR_TF_KINDS], c_subres, c_bytes, c_gpu, c_gpu_bytes, c_cpu, c_cpu_bytes, c_linear, c_decoded, c_expanded, c_src_pool;
static _Atomic uint64_t c_noimg, c_lazy, c_fmt, c_ms, c_geom, c_mem, c_rec, c_vok, c_vbad, c_over;
static _Atomic uint64_t c_geomk[ETR_TF_GEOM_N], c_astc_fills, c_astc_zero, c_astc_empty;   // [2.12b]
static _Atomic int g_geom_red;
// [2.12b] a "geometry" skip, by site; the first 8 are red lines naming the texture, the signal and the subresource asked for
static void geom_skip(int site, const etr_tf_tex *t, int kind, unsigned level, unsigned layer) {
    atomic_fetch_add_explicit(&c_geom, 1, RLX); atomic_fetch_add_explicit(&c_geomk[site], 1, RLX);
    if (atomic_fetch_add(&g_geom_red, 1) < 8)
        LOG(RED "[vkn] texfill: skipped (geometry, %s): texture #%llu format %#x %ux%ux%u, %u levels, target %d, %s, storage %.1f KB, pool type %d; asked by %s for level %u layer %u",
            k_geom[site], (unsigned long long)t->serial, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels, t->d.target,
            (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) ? "LINEAR" : "block-linear", t->size / 1024.0, t->ptype, etr_vkn_texfill_kind_name(kind), level, layer);
}
// [2.12b] our image holds the engine's ASTC blocks as they are (no substitute): an all-zero block there decodes to the error colour
static int astc_native(const etr_tf_tex *t) {
    return (t->sub == ETR_TF_SUB_NONE || t->sub == ETR_TF_SUB_USAGE) && t->vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && t->vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
}
unsigned etr_vkn_texfill_astc0(uint8_t *b, uint64_t n) { return b && n >= 16 ? vkn_astc_sanitize(b, n) : 0; }
static _Atomic uint64_t g_stage_live, g_stage_peak;
static _Atomic int g_red_lines;

// ---------------------------------------------------------------- the GPU route's device objects (made at the first GPU fill)
typedef struct { uint32_t src_off, src_end, row_bytes, rows, th, td, dst_off, pitch, segs, total, wide, pad; } tf_push;   // = xbg_deswizzle.comp
_Static_assert(sizeof(tf_push) == 48, "xbg_deswizzle.comp push constants");
static struct {
    int state;   // 0 not tried, 1 ready, -1 refused (CPU route)
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkDescriptorPool dp; VkDescriptorSet set;
    VkBuffer sbuf, dbuf; VkDeviceMemory smem, dmem; uint64_t cap;
} G;
static pthread_mutex_t g_gmu = PTHREAD_MUTEX_INITIALIZER;
static int scratch_buf(const vkn_dev *d, uint64_t n, VkBuffer *b, VkDeviceMemory *m) {
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vkCreateBuffer(d->dev, &bi, NULL, b) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, *b, &mr);
    int t = vkn_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (t < 0) t = vkn_mem_type(mr.memoryTypeBits, 0, 0);
    const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)(t < 0 ? 0 : t)};
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, m) != VK_SUCCESS) { vkDestroyBuffer(d->dev, *b, NULL); *b = VK_NULL_HANDLE; return -1; }
    if (vkBindBufferMemory(d->dev, *b, *m, 0) != VK_SUCCESS) { vkDestroyBuffer(d->dev, *b, NULL); vkFreeMemory(d->dev, *m, NULL); *b = VK_NULL_HANDLE; *m = VK_NULL_HANDLE; return -1; }
    return 0;
}
static void gpu_free_locked(const vkn_dev *d) {
    if (!d) return;
    if (G.pipe) vkDestroyPipeline(d->dev, G.pipe, NULL);
    if (G.pl) vkDestroyPipelineLayout(d->dev, G.pl, NULL);
    if (G.dp) vkDestroyDescriptorPool(d->dev, G.dp, NULL);
    if (G.dsl) vkDestroyDescriptorSetLayout(d->dev, G.dsl, NULL);
    if (G.sbuf) vkDestroyBuffer(d->dev, G.sbuf, NULL);
    if (G.dbuf) vkDestroyBuffer(d->dev, G.dbuf, NULL);
    if (G.smem) vkFreeMemory(d->dev, G.smem, NULL);
    if (G.dmem) vkFreeMemory(d->dev, G.dmem, NULL);
    memset(&G, 0, sizeof G);
}
static int gpu_ready(void) {
    if (__atomic_load_n(&G.state, __ATOMIC_ACQUIRE)) return G.state > 0;
    pthread_mutex_lock(&g_gmu);
    if (!G.state) {
        const vkn_dev *d = vkn_device(); const char *why = NULL;
        if (!d) why = "no device";
        else {
            uint64_t cap = g_scratch_want; if (cap > d->props.limits.maxStorageBufferRange) cap = d->props.limits.maxStorageBufferRange & ~0xffffull;
            if (cap < (1u << 20)) why = "storage buffer range below 1 MB";
            else if (scratch_buf(d, cap, &G.sbuf, &G.smem) || scratch_buf(d, cap, &G.dbuf, &G.dmem)) why = "scratch buffers";
            else {
                G.cap = cap;
                VkDescriptorSetLayoutBinding b[3]; memset(b, 0, sizeof b);
                for (uint32_t i = 0; i < 3; i++) { b[i].binding = i; b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; b[i].descriptorCount = 1; b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; }
                const VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b};
                const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(tf_push)};
                const VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
                const VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
                VkShaderModule mod = VK_NULL_HANDLE;
                const VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof xbg_deswizzle_cs, .pCode = xbg_deswizzle_cs};
                if (vkCreateDescriptorSetLayout(d->dev, &li, NULL, &G.dsl) != VK_SUCCESS) why = "set layout";
                else {
                    const VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &G.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
                    if (vkCreatePipelineLayout(d->dev, &pli, NULL, &G.pl) != VK_SUCCESS) why = "pipeline layout";
                    else if (vkCreateDescriptorPool(d->dev, &pi, NULL, &G.dp) != VK_SUCCESS) why = "descriptor pool";
                    else {
                        const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = G.dp, .descriptorSetCount = 1, .pSetLayouts = &G.dsl};
                        if (vkAllocateDescriptorSets(d->dev, &ai, &G.set) != VK_SUCCESS) why = "descriptor set";
                        else if (vkn_drvw_csm(d->dev, &mi, NULL, &mod) != VK_SUCCESS) why = "shader module";
                        else {
                            const VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = G.pl,
                                .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
                            if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &G.pipe) != VK_SUCCESS) { G.pipe = VK_NULL_HANDLE; why = "compute pipeline"; }
                            vkDestroyShaderModule(d->dev, mod, NULL);
                        }
                    }
                }
                if (!why) {
                    const VkDescriptorBufferInfo bs[3] = {{G.sbuf, 0, cap}, {G.dbuf, 0, cap}, {G.dbuf, 0, cap}};
                    VkWriteDescriptorSet w[3]; memset(w, 0, sizeof w);
                    for (uint32_t i = 0; i < 3; i++) { w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = G.set; w[i].dstBinding = i; w[i].descriptorCount = 1; w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[i].pBufferInfo = &bs[i]; }
                    vkUpdateDescriptorSets(d->dev, 3, w, 0, NULL);
                }
            }
        }
        if (why) { gpu_free_locked(d); LOG(RED "[vkn] texfill: GPU de-swizzle refused (%s): every block-linear fill on the CPU", why); }
        else LOG("[vkn] texfill: GPU de-swizzle ready (xbg_deswizzle.comp, two %.0f MB scratch buffers)", G.cap / 1048576.0);
        __atomic_store_n(&G.state, why ? -1 : 1, __ATOMIC_RELEASE);
    }
    const int ok = G.state > 0;
    pthread_mutex_unlock(&g_gmu);
    return ok;
}

// ---------------------------------------------------------------- staging and the pending list (blocks freed when the GPU finished)
typedef struct tf_ver {
    vkn_block rb; uint64_t rb_at; uint8_t *ref; uint64_t n;   // the read-back block, where its bytes start, the CPU reference
    uint64_t serial; int fmt, route; uint32_t w, h, d, level, layer;
} tf_ver;
typedef struct { uint64_t serial; vkn_block b; tf_ver *v; } tf_pend;
static tf_pend *g_pend; static uint32_t g_phead, g_ptail, g_pcap; static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static int stage_alloc(uint64_t n, uint64_t align, vkn_block *b, uint64_t *at) {   // *at: the first byte at a multiple of align (<= 64) inside b
    if (vkn_block_alloc(VKN_ARENA_STAGING, n + 64, 16, b)) { atomic_fetch_add_explicit(&c_mem, 1, RLX); return -1; }
    const uint64_t a = align ? align : 16; *at = (b->off + a - 1) / a * a - b->off;
    const uint64_t live = atomic_fetch_add_explicit(&g_stage_live, b->size, RLX) + b->size;
    uint64_t pk = atomic_load_explicit(&g_stage_peak, RLX); while (live > pk && !atomic_compare_exchange_weak(&g_stage_peak, &pk, live)) {}
    if (live > g_stage_cap) { atomic_fetch_add_explicit(&c_over, 1, RLX); if (!g_red_cap) { g_red_cap = 1; LOG(RED "[vkn] texfill: staging of unfinished fills %.0f MB, over DM_VK_NATIVE_TEXFILL_STAGE_MB (%.0f MB): frames are not finishing", live / 1048576.0, g_stage_cap / 1048576.0); } }
    return 0;
}
static void stage_free(const vkn_block *b) { if (!b || !b->size) return; atomic_fetch_sub_explicit(&g_stage_live, b->size, RLX); vkn_block_free(b); }
static void pend_push(uint64_t serial, const vkn_block *b, tf_ver *v) {
    pthread_mutex_lock(&g_pmu);
    if (g_ptail - g_phead == g_pcap) {   // grow (a ring kept in order: copy out from the head)
        const uint32_t nc = g_pcap ? g_pcap * 2 : 256; tf_pend *n = malloc(sizeof *n * nc);
        if (!n) { pthread_mutex_unlock(&g_pmu); vkn_mtf_wait(serial, 100000000ull); if (b) stage_free(b); if (v) { stage_free(&v->rb); free(v->ref); free(v); } return; }
        for (uint32_t i = 0; i < g_ptail - g_phead; i++) n[i] = g_pend[(g_phead + i) % g_pcap];
        g_ptail -= g_phead; g_phead = 0; free(g_pend); g_pend = n; g_pcap = nc;
    }
    tf_pend *p = &g_pend[g_ptail++ % g_pcap]; p->serial = serial; if (b) p->b = *b; else memset(&p->b, 0, sizeof p->b); p->v = v;
    pthread_mutex_unlock(&g_pmu);
}
static void verify_check(tf_ver *v) {
    const uint8_t *g = (const uint8_t *)v->rb.cpu + v->rb_at;
    uint64_t i = 0; while (i < v->n && g[i] == v->ref[i]) i++;
    if (i == v->n) { atomic_fetch_add_explicit(&c_vok, 1, RLX); return; }
    atomic_fetch_add_explicit(&c_vbad, 1, RLX);
    if (atomic_fetch_add(&g_red_lines, 1) < 16)
        LOG(RED "[vkn] texfill verify: MISMATCH texture #%llu (format %#x, %ux%ux%u, level %u layer %u, %s route): first byte differing at %llu of %llu (image %02x, storage %02x)",
            (unsigned long long)v->serial, v->fmt, v->w, v->h, v->d, v->level, v->layer, v->route == 1 ? "GPU" : v->route == 2 ? "LINEAR" : "CPU", (unsigned long long)i,
            (unsigned long long)v->n, g[i], v->ref[i]);
}
void etr_vkn_texfill_reap(void) {
    for (;;) {
        pthread_mutex_lock(&g_pmu);
        if (g_phead == g_ptail || !vkn_mtf_done(g_pend[g_phead % g_pcap].serial)) { pthread_mutex_unlock(&g_pmu); return; }
        const tf_pend p = g_pend[g_phead++ % g_pcap];
        pthread_mutex_unlock(&g_pmu);
        stage_free(&p.b);
        if (p.v) { verify_check(p.v); stage_free(&p.v->rb); free(p.v->ref); free(p.v); }
    }
}

// ---------------------------------------------------------------- the CPU pieces
static uint32_t mipd(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }
static uint32_t blkd(uint32_t s, uint32_t b) { return (s + b - 1) / b; }
// level `level`, layer `layer` of block-linear storage `lvl` (= the storage at that subresource's base, n bytes readable) -> rows of
// row_bytes, pitch apart, slice k at k * rows * pitch (= nvn_deswizzle, bounded: bytes beyond n read as zero)
static int desw(const nvn_texdesc *d, unsigned level, unsigned layer, const uint8_t *lvl, uint64_t n, uint8_t *dst, size_t pitch) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb) || pitch < row_bytes) return -1;
    for (uint32_t z = 0; z < slices; z++)
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t *row = dst + ((size_t)z * rows + y) * pitch;
            for (uint32_t x = 0; x < row_bytes; x += 16) {
                const uint32_t k = row_bytes - x < 16 ? row_bytes - x : 16;
                const uint64_t at = nvn_bl_offset(x, y, z, row_bytes, rows, th, td);
                if (at + k <= n) memcpy(row + x, lvl + at, k); else memset(row + x, 0, k);
            }
        }
    return 0;
}
// the value "one" of the alpha channel a 3-component format reads as (Vulkan: missing alpha = 1)
static void alpha_one(VkFormat f, uint8_t *a, unsigned cb) {
    uint32_t v = 1;
    switch (f) {
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: v = 0xff; break; case VK_FORMAT_R8G8B8A8_SNORM: v = 0x7f; break;
        case VK_FORMAT_R16G16B16A16_UNORM: v = 0xffff; break; case VK_FORMAT_R16G16B16A16_SNORM: v = 0x7fff; break; case VK_FORMAT_R16G16B16A16_SFLOAT: v = 0x3c00; break;
        case VK_FORMAT_R32G32B32A32_SFLOAT: v = 0x3f800000u; break;
        default: v = 1; break;
    }
    memcpy(a, &v, cb);   // little endian: the low cb bytes
}
// The subresource as our image's bytes, tight rows (row = ceil(w / bw) * ibpb), slices after each other: from the storage, by the route
// rules of the CPU (de-swizzle or LINEAR rows, then BC decode / RGB expansion). 0 = ok.
typedef struct { uint32_t w, h, d, nbw, nbh, nbpb, ibw, ibh, ibpb, th, td; int linear; uint64_t stride, base, span; } tf_geo;
static int cpu_bytes(const etr_tf_tex *t, const tf_geo *g, unsigned level, unsigned layer, uint8_t *out, unsigned *zero) {   // zero: ASTC blocks replaced
    const uint32_t nrow = blkd(g->w, g->nbw) * g->nbpb, nrows = blkd(g->h, g->nbh);
    const uint64_t raw_n = (uint64_t)nrow * nrows * g->d;
    const int conv = t->sub == ETR_TF_SUB_BC || t->sub == ETR_TF_SUB_RGB;
    uint8_t *raw = conv ? malloc(raw_n ? raw_n : 1) : out;
    if (!raw) return -1;
    int rc = 0;
    if (g->linear) { for (uint32_t y = 0; y < nrows; y++) { const uint64_t at = g->base + (uint64_t)y * g->stride; if (at + nrow <= t->size) memcpy(raw + (uint64_t)y * nrow, t->mem + at, nrow); else memset(raw + (uint64_t)y * nrow, 0, nrow); } }
    else rc = desw(&t->d, level, layer, t->mem + g->base, g->span, raw, nrow);
    if (!rc && t->sub == ETR_TF_SUB_BC) {
        const uint64_t slice_in = (uint64_t)nrow * nrows, slice_out = (uint64_t)g->w * g->h * g->ibpb;
        for (uint32_t z = 0; z < g->d && !rc; z++) rc = nvn_bc_decode((uint32_t)t->d.format, raw + z * slice_in, nrow, g->w, g->h, out + z * slice_out, (size_t)g->w * g->ibpb);
    } else if (!rc && t->sub == ETR_TF_SUB_RGB) {
        const unsigned cb = g->nbpb / 3; const uint64_t texels = (uint64_t)g->w * g->h * g->d;
        uint8_t one[4]; alpha_one(t->vf, one, cb);
        for (uint64_t i = 0; i < texels; i++) { memcpy(out + i * g->ibpb, raw + i * g->nbpb, g->nbpb); memcpy(out + i * g->ibpb + g->nbpb, one, cb); }
    }
    if (conv) free(raw);
    if (!rc && g_astc0 && astc_native(t)) {   // [2.12b]
        const unsigned z = etr_vkn_texfill_astc0(out, (uint64_t)blkd(g->w, g->nbw) * blkd(g->h, g->nbh) * g->d * g->nbpb);
        if (zero) *zero = z;
    }
    return rc;
}

// ---------------------------------------------------------------- recording (inside vkn_mtf_prologue: the frame queue's lock is held)
enum { R_CPU = 0, R_GPU = 1, R_LIN = 2 };
typedef struct {
    VkImage img; uint32_t levels, layers; VkImageLayout rest;
    int route; VkBuffer src; uint64_t src_off, src_n; tf_push push;
    VkBuffer cbuf; VkBufferImageCopy reg;
    VkBuffer rb; uint64_t rb_off;   // verify read-back (VK_NULL_HANDLE = none)
} tf_rec;
static void mbar(VkCommandBuffer cb, VkPipelineStageFlags ss, VkAccessFlags sa, VkPipelineStageFlags ds, VkAccessFlags da) {
    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 1, &b, 0, NULL, 0, NULL);
}
static void ibar(VkCommandBuffer cb, const tf_rec *j, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = j->img,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, j->levels, 0, j->layers}};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}
enum { ANY_READ = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
       ANY_WRITE = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
static void rec_fn(VkCommandBuffer cb, void *arg) {
    const tf_rec *j = arg;
    VkBuffer from = j->cbuf;
    if (j->route == R_GPU) {
        mbar(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkBufferCopy c = {j->src_off, 0, j->src_n};
        vkCmdCopyBuffer(cb, j->src, G.sbuf, 1, &c);
        mbar(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.pl, 0, 1, &G.set, 0, NULL);
        vkCmdPushConstants(cb, G.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j->push, &j->push);
        const uint32_t g = (j->push.total + 63) / 64, gx = !g ? 1 : g < 32768 ? g : 32768, gy = g ? (g + gx - 1) / gx : 0;
        if (gy) vkCmdDispatch(cb, gx, gy, 1);
        mbar(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        from = G.dbuf;
    }
    const int gen = j->rest == VK_IMAGE_LAYOUT_GENERAL;
    const VkImageLayout at = gen ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (gen) mbar(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    else ibar(cb, j, j->rest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ANY_WRITE, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkCmdCopyBufferToImage(cb, from, j->img, at, 1, &j->reg);
    VkImageLayout now = at;
    if (j->rb) {   // verify: the subresource back into host memory, tight rows
        VkBufferImageCopy r = j->reg; r.bufferOffset = j->rb_off; r.bufferRowLength = 0; r.bufferImageHeight = 0;
        if (gen) mbar(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        else { ibar(cb, j, now, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT); now = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; }
        vkCmdCopyImageToBuffer(cb, j->img, now, j->rb, 1, &r);
        mbar(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    }
    if (gen) mbar(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, ANY_READ | ANY_WRITE);
    else ibar(cb, j, now, j->rest, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
}

// ---------------------------------------------------------------- one subresource
static int fill_one(const etr_tf_tex *t, int kind, unsigned level, unsigned layer) {
    vkn_img *im = t->img;
    if (t->sub == ETR_TF_SUB_BC && etr_vkn_bc_fill) {   // [4.3 27.11] the GPU BC routes (ASTC 4x4 / RGBA8 by the GPU decoder); -1 = the CPU decodes below
        uint64_t nb = 0; const int r = etr_vkn_bc_fill(t, level, layer, &nb);
        if (r >= 0) {
            if (r > 0 && texsum()) dm_texsum_fill(1, "filled (GPU BC route)", t->serial, t->mem, t->size, NULL, 0, level, layer);   // [ghost5]
            if (r > 0) { atomic_fetch_add_explicit(&c_fill[kind >= 0 && kind < ETR_TF_KINDS ? kind : ETR_TF_OTHER], 1, RLX); atomic_fetch_add_explicit(&c_subres, 1, RLX); atomic_fetch_add_explicit(&c_bytes, nb, RLX); }
            return r;
        }
    }
    int nbw = 1, nbh = 1; const int nbpb = nvn_fmt_bpb(t->d.format, &nbw, &nbh);
    tf_geo g; memset(&g, 0, sizeof g);
    g.w = mipd(im->d.w, level); g.h = mipd(im->d.h, level); g.d = im->d.type == VK_IMAGE_TYPE_3D ? mipd(im->d.d, level) : 1;
    g.nbw = (uint32_t)nbw; g.nbh = (uint32_t)nbh; g.nbpb = (uint32_t)nbpb; g.ibw = g.nbw; g.ibh = g.nbh; g.ibpb = g.nbpb;
    if (t->sub == ETR_TF_SUB_BC) { uint32_t pf; int bpp; if (!nvn_bc_unpacked((uint32_t)t->d.format, &pf, &bpp)) { atomic_fetch_add_explicit(&c_fmt, 1, RLX); return 0; } g.ibw = g.ibh = 1; g.ibpb = (uint32_t)bpp; }
    else if (t->sub == ETR_TF_SUB_RGB) { if (nbpb % 3 || nbw != 1) { atomic_fetch_add_explicit(&c_fmt, 1, RLX); return 0; } g.ibpb = (uint32_t)nbpb / 3 * 4; }
    g.linear = (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) != 0;
    const uint32_t nrow = blkd(g.w, g.nbw) * g.nbpb, nrows = blkd(g.h, g.nbh);
    if (g.linear) {
        if (level || layer || g.d != 1) { geom_skip(ETR_TF_GEOM_LINSUB, t, kind, level, layer); return 0; }   // (as the old path: one level, one layer)
        const uint32_t al = (t->d.flags & 0x40) ? 128 : 32;
        g.stride = t->d.stride ? t->d.stride : ((uint64_t)nrow + al - 1) / al * al;
        g.base = 0; g.span = g.stride * (nrows - 1) + nrow;
        if (g.stride < nrow || g.span > t->size) { geom_skip(ETR_TF_GEOM_LINSPAN, t, kind, level, layer); return 0; }
    } else {
        uint32_t rb, rows, slices, bpb; uint64_t base; unsigned th, td;
        if (nvn_deswizzle_geom(&t->d, level, layer, &rb, &rows, &slices, &base, &th, &td, &bpb) || rb != nrow || rows != nrows || slices != g.d) { geom_skip(ETR_TF_GEOM_BL, t, kind, level, layer); return 0; }
        const uint64_t lo = nvn_tex_level_offset(&t->d, level), hi = nvn_tex_level_offset(&t->d, level + 1);
        g.base = base; g.span = hi > lo ? hi - lo : 0;
        if (g.base >= t->size || !g.span) { geom_skip(ETR_TF_GEOM_BEYOND, t, kind, level, layer); return 0; }
        if (g.base + g.span > t->size) g.span = t->size - g.base;   // (bytes beyond the storage read as zero)
        g.th = th; g.td = td;
    }
    const uint64_t img_row = (uint64_t)blkd(g.w, g.ibw) * g.ibpb, img_n = img_row * blkd(g.h, g.ibh) * g.d;
    const int plain = t->sub == ETR_TF_SUB_NONE || t->sub == ETR_TF_SUB_USAGE;
    // the source in one of our pools (DM_VK_NATIVE_TEXFILL_SRC=1)
    VkBuffer pbuf = VK_NULL_HANDLE; uint64_t poff = 0;
    const int astc = astc_native(t) && g_astc0;   // [2.12b] ASTC: always a snapshot (its all-zero blocks are replaced there)
    unsigned zero = 0;
    if (g_src_pool && plain && !astc && t->ptype >= 0 && t->ptype <= 3) {
        vkn_pool *p = etr_vkn_pool_of(t->pool);
        if (p && p->buf && t->mem >= p->cpu && t->mem + t->size <= p->cpu + p->size) { pbuf = p->buf; poff = p->buf_off + (uint64_t)(t->mem - p->cpu) + g.base; }
    }
    tf_rec j; memset(&j, 0, sizeof j);
    j.img = im->img; j.levels = im->d.levels; j.layers = im->d.layers; j.rest = vkn_rp_rest(im);
    j.reg.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, level, im->d.type == VK_IMAGE_TYPE_3D ? 0 : layer, 1};
    j.reg.imageExtent = (VkExtent3D){g.w, g.h, g.d};
    vkn_block sb; memset(&sb, 0, sizeof sb); uint64_t sat = 0;
    const uint64_t talign = g.ibpb % 3 ? (g.ibpb > 16 ? 16 : (g.ibpb < 4 ? 4 : g.ibpb)) : 48;   // bufferOffset: a multiple of 4 and of the texel block
    const int gpu_fit = !g.linear && plain && g_gpu_on && (g.nbpb == 1 || g.nbpb == 2 || g.nbpb == 4 || g.nbpb == 8 || g.nbpb == 16) && !(nrow & 3) &&
                        img_n && g.span <= g_scratch_want && img_n <= g_scratch_want && img_n < (1ull << 31);
    if (gpu_fit && gpu_ready() && g.span <= G.cap && img_n <= G.cap) {
        j.route = R_GPU;
        if (pbuf) { j.src = pbuf; j.src_off = poff; atomic_fetch_add_explicit(&c_src_pool, 1, RLX); }
        else {
            if (stage_alloc(g.span, 16, &sb, &sat)) return 0;
            memcpy((uint8_t *)sb.cpu + sat, t->mem + g.base, g.span); j.src = sb.buf; j.src_off = sb.off + sat;
            if (astc) zero = etr_vkn_texfill_astc0((uint8_t *)sb.cpu + sat, g.span);   // (block-linear moves whole 16-byte pieces: a block stays a block)
        }
        j.src_n = g.span;   // (the shader reads 16-byte pieces below src_end; a clamped tail piece reads as zero)
        if (!j.src_n) { stage_free(&sb); geom_skip(ETR_TF_GEOM_BEYOND, t, kind, level, layer); return 0; }
        const uint32_t segs = (nrow + 15) / 16;
        j.push = (tf_push){0, (uint32_t)j.src_n, nrow, nrows, g.th, g.td, 0, nrow, segs, segs * nrows * g.d, !(nrow & 15), 0};
        j.reg.bufferOffset = 0;
        atomic_fetch_add_explicit(&c_gpu, 1, RLX); atomic_fetch_add_explicit(&c_gpu_bytes, img_n, RLX);
    } else if (g.linear && plain && !(g.stride % g.nbpb)) {
        j.route = R_LIN;
        if (pbuf && !(poff % talign)) { j.cbuf = pbuf; j.reg.bufferOffset = poff; atomic_fetch_add_explicit(&c_src_pool, 1, RLX); }
        else {
            if (stage_alloc(g.span, talign, &sb, &sat)) return 0;
            memcpy((uint8_t *)sb.cpu + sat, t->mem + g.base, g.span); j.cbuf = sb.buf; j.reg.bufferOffset = sb.off + sat;
            if (astc) zero = etr_vkn_texfill_astc0((uint8_t *)sb.cpu + sat, g.span);
        }
        j.reg.bufferRowLength = (uint32_t)(g.stride / g.nbpb * g.nbw);
        atomic_fetch_add_explicit(&c_linear, 1, RLX);
    } else {
        j.route = R_CPU;
        if (stage_alloc(img_n, talign, &sb, &sat)) return 0;
        if (cpu_bytes(t, &g, level, layer, (uint8_t *)sb.cpu + sat, &zero)) { stage_free(&sb); geom_skip(ETR_TF_GEOM_CPU, t, kind, level, layer); return 0; }
        j.cbuf = sb.buf; j.reg.bufferOffset = sb.off + sat;
        atomic_fetch_add_explicit(&c_cpu, 1, RLX); atomic_fetch_add_explicit(&c_cpu_bytes, img_n, RLX);
        if (t->sub == ETR_TF_SUB_BC) atomic_fetch_add_explicit(&c_decoded, 1, RLX); else if (t->sub == ETR_TF_SUB_RGB) atomic_fetch_add_explicit(&c_expanded, 1, RLX);
    }
    if (texsum()) dm_texsum_fill(1, j.route == R_CPU ? "filled (CPU copy)" : j.route == R_GPU ? "filled (GPU deswizzle)" : "filled (linear copy)", t->serial, t->mem, t->size,
                                 j.route == R_CPU ? (const uint8_t *)sb.cpu + sat : NULL, j.route == R_CPU ? img_n : 0, level, layer);   // [ghost5] (queued; the bytes: the CPU route's)
    // verify (DM_VK_NATIVE_TEXFILL=2): a read-back and the CPU reference of the same bytes
    tf_ver *v = NULL;
    if (g_level == 2 && atomic_fetch_sub(&g_verify_left, 1) > 0) {
        v = calloc(1, sizeof *v);
        if (v) v->ref = malloc(img_n ? img_n : 1);
        if (!v || !v->ref || stage_alloc(img_n, talign, &v->rb, &v->rb_at) || cpu_bytes(t, &g, level, layer, v->ref, NULL)) {
            if (v) { stage_free(&v->rb); free(v->ref); free(v); }
            v = NULL;
        } else {
            v->n = img_n; v->serial = t->serial; v->fmt = t->d.format; v->route = j.route; v->w = g.w; v->h = g.h; v->d = g.d; v->level = level; v->layer = layer;
            j.rb = v->rb.buf; j.rb_off = v->rb.off + v->rb_at;
        }
    }
    if (vkn_mtf_prologue(rec_fn, &j)) {
        stage_free(&sb); if (v) { stage_free(&v->rb); free(v->ref); free(v); }
        atomic_fetch_add_explicit(&c_rec, 1, RLX); return 0;
    }
    const uint64_t serial = vkn_mtf_queued() + 1;   // AFTER recording (see the header: 5.)
    if (sb.size || v) pend_push(serial, sb.size ? &sb : NULL, v);
    atomic_fetch_add_explicit(&c_fill[kind >= 0 && kind < ETR_TF_KINDS ? kind : ETR_TF_OTHER], 1, RLX);
    atomic_fetch_add_explicit(&c_subres, 1, RLX); atomic_fetch_add_explicit(&c_bytes, img_n, RLX);
    if (astc_native(t)) {   // (zero over every 16-byte piece of what was scanned = the engine never wrote this subresource's storage)
        atomic_fetch_add_explicit(&c_astc_fills, 1, RLX);
        if (zero) atomic_fetch_add_explicit(&c_astc_zero, zero, RLX);
        if (astc && zero && zero == (j.route == R_CPU ? img_n : g.span) / 16) atomic_fetch_add_explicit(&c_astc_empty, 1, RLX);
    }
    return 1;
}

// [С4/1 fast28] hle_etr_vkn_fault.c: an image the GPU wrote is not refilled from its storage by a range signal / the census (weak: tests)
int etr_vkn_fault_refill_refused(const vkn_img *im, int range_or_census) __attribute__((weak));
int etr_vkn_texfill(const etr_tf_tex *t, int kind, unsigned level, unsigned layer0, unsigned nlayers) {
    if (g_level <= 0 || !t) return 0;
    if (etr_vkn_ghost_tex) { const etr_gw_tex g = {t->obj, t->serial, t->mem, t->size, t->d, t->img}; etr_vkn_ghost_tex(ETR_GW_FILL, &g, kind); }   // [fast33] (filled or not)
    if (texsum()) { char w[64]; snprintf(w, sizeof w, "signal %s level %u layers %u+%u", etr_vkn_texfill_kind_name(kind), level, layer0, nlayers);
                    dm_texsum_fill(1, w, t->serial, t->mem, t->size, NULL, 0, level, layer0); }   // [ghost5] (a "filled" line follows unless it is skipped)
    etr_vkn_texfill_reap();
    vkn_img *im = t->img;
    if (!im || t->d.target == NVN_TEXTURE_TARGET_BUFFER) { atomic_fetch_add_explicit(&c_noimg, 1, RLX); return 0; }
    if (!im->bound) { atomic_fetch_add_explicit(&c_lazy, 1, RLX); return 0; }
    if (etr_vkn_fault_refill_refused && etr_vkn_fault_refill_refused(im, kind == ETR_TF_RANGE || kind == ETR_TF_CENSUS)) return 0;   // [С4/1 fast28] FAULTCHECK bit 2
    if (t->d.samples > 1 || im->d.samples != VK_SAMPLE_COUNT_1_BIT) { atomic_fetch_add_explicit(&c_ms, 1, RLX); return 0; }
    if (t->sub == ETR_TF_SUB_ASTC || t->sub == ETR_TF_SUB_DEPTH || vkn_fmt_is_depth(t->vf) || !nvn_fmt_bpb(t->d.format, NULL, NULL) || !t->mem) { atomic_fetch_add_explicit(&c_fmt, 1, RLX); return 0; }
    if (level >= im->d.levels) { geom_skip(ETR_TF_GEOM_LEVEL, t, kind, level, layer0); return 0; }
    if (im->d.type == VK_IMAGE_TYPE_3D) { layer0 = 0; nlayers = 1; }
    if (layer0 >= im->d.layers) { geom_skip(ETR_TF_GEOM_LAYER, t, kind, level, layer0); return 0; }
    if (!nlayers || layer0 + nlayers > im->d.layers) nlayers = im->d.layers - layer0;
    if (vkn_rp_use(im)) { atomic_fetch_add_explicit(&c_lazy, 1, RLX); return 0; }   // (puts it into its resting layout first, in the prologue)
    vkn_img_wseq_bump(im);   // [4.6 27.11] new texels: what the shadow cache's signatures of the draws sampling it read
    int n = 0;
    for (unsigned l = layer0; l < layer0 + nlayers; l++) n += fill_one(t, kind, level, l);
    return n;
}
int etr_vkn_texfill_range(const etr_tf_tex *t, int kind, uint64_t off, uint64_t n) {
    if (g_level <= 0 || !t || !t->img || !n) return 0;
    nvn_texlayout L; nvn_tex_layout(&t->d, &L);
    const unsigned levels = t->d.levels ? (unsigned)t->d.levels : 1, layers = L.layers ? L.layers : 1;
    if ((t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || t->d.target == NVN_TEXTURE_TARGET_BUFFER) return off < L.size ? etr_vkn_texfill(t, kind, 0, 0, 1) : 0;
    int got = 0;
    for (unsigned ly = 0; ly < layers; ly++)
        for (unsigned lv = 0; lv < levels; lv++) {
            const uint64_t lo = (uint64_t)ly * L.layer_size + nvn_tex_level_offset(&t->d, lv), hi = (uint64_t)ly * L.layer_size + nvn_tex_level_offset(&t->d, lv + 1);
            if (lo < off + n && off < hi) got += etr_vkn_texfill(t, kind, lv, ly, 1);
        }
    return got;
}

// ---------------------------------------------------------------- install, census, stats
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
void etr_vkn_texfill_install(void) {
    if (etr_vkn_mode() != 1) { g_level = 0; return; }
    const char *e = getenv("DM_VK_NATIVE_TEXFILL");
    g_level = !e || !*e ? 1 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : !strcmp(e, "2") ? 2 : -1;
    if (g_level < 0) { LOG(RED "[vkn] DM_VK_NATIVE_TEXFILL=%s: not 0 / 1 / 2, using 1", e); g_level = 1; }
    g_gpu_on = env_int("DM_VK_NATIVE_TEXFILL_GPU", 1) != 0;
    g_src_pool = env_int("DM_VK_NATIVE_TEXFILL_SRC", 0) == 1;
    int mb = env_int("DM_VK_NATIVE_TEXFILL_SCRATCH_MB", 32); if (mb < 1) mb = 1; if (mb > 1024) mb = 1024; g_scratch_want = (uint64_t)mb << 20;
    mb = env_int("DM_VK_NATIVE_TEXFILL_STAGE_MB", 512); if (mb < 16) mb = 16; g_stage_cap = (uint64_t)mb << 20;
    atomic_store(&g_verify_left, g_level == 2 ? env_int("DM_VK_NATIVE_TEXFILL_VERIFY_N", 64) : 0);
    g_astc0 = env_int("DM_VK_NATIVE_TEXFILL_ASTC0", 1) != 0; g_fallback = env_int("DM_VK_NATIVE_TEXFILL_FALLBACK", 1) != 0;   // [2.12b]
    LOG("[vkn] texfill (package 2.12): DM_VK_NATIVE_TEXFILL=%d (%s), GPU de-swizzle %s (DM_VK_NATIVE_TEXFILL_GPU), source %s (DM_VK_NATIVE_TEXFILL_SRC), scratch %d MB, staging cap %.0f MB%s; "
        "all-zero ASTC blocks %s (DM_VK_NATIVE_TEXFILL_ASTC0), census fallback %s (DM_VK_NATIVE_TEXFILL_FALLBACK)",
        g_level, !g_level ? "off: the images stay empty, as fast26" : g_level == 2 ? "fill + verify" : "fill", g_gpu_on ? "on" : "off",
        g_src_pool ? "our pool's buffer where the storage lies in one" : "a snapshot of the storage", (int)(g_scratch_want >> 20), g_stage_cap / 1048576.0,
        g_level == 2 ? ", verify read-backs" : "", g_astc0 ? "-> transparent black" : "kept", g_fallback ? "fills never-filled sampled textures from storage" : "off");
}
void etr_vkn_texfill_stats(etr_tf_stats *s) {
    memset(s, 0, sizeof *s);
    for (int k = 0; k < ETR_TF_KINDS; k++) s->fills[k] = atomic_load(&c_fill[k]);
    s->subres = atomic_load(&c_subres); s->bytes = atomic_load(&c_bytes); s->gpu = atomic_load(&c_gpu); s->gpu_bytes = atomic_load(&c_gpu_bytes);
    s->cpu = atomic_load(&c_cpu); s->cpu_bytes = atomic_load(&c_cpu_bytes); s->linear = atomic_load(&c_linear); s->decoded = atomic_load(&c_decoded);
    s->expanded = atomic_load(&c_expanded); s->src_pool = atomic_load(&c_src_pool);
    s->skip_noimg = atomic_load(&c_noimg); s->skip_lazy = atomic_load(&c_lazy); s->skip_fmt = atomic_load(&c_fmt); s->skip_ms = atomic_load(&c_ms);
    s->skip_geom = atomic_load(&c_geom); s->skip_mem = atomic_load(&c_mem); s->skip_rec = atomic_load(&c_rec);
    s->verify_ok = atomic_load(&c_vok); s->verify_bad = atomic_load(&c_vbad); s->staging_live = atomic_load(&g_stage_live); s->staging_peak = atomic_load(&g_stage_peak);
    s->over_cap = atomic_load(&c_over);
    for (int k = 0; k < ETR_TF_GEOM_N; k++) s->geom[k] = atomic_load(&c_geomk[k]);
    s->astc_fills = atomic_load(&c_astc_fills); s->astc_zero = atomic_load(&c_astc_zero); s->astc_empty = atomic_load(&c_astc_empty);
    pthread_mutex_lock(&g_pmu); for (uint32_t i = g_phead; i < g_ptail; i++) if (g_pend[i % g_pcap].v) s->verify_pending++; pthread_mutex_unlock(&g_pmu);
}
void etr_vkn_texfill_census(uint64_t never, const char *never_list) {
    if (g_level <= 0) return;
    etr_vkn_texfill_reap();
    etr_tf_stats s; etr_vkn_texfill_stats(&s);
    char b[512]; int o = 0;
    for (int k = 0; k < ETR_TF_KINDS; k++) if (s.fills[k]) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", k_kind[k], (unsigned long long)s.fills[k]);
    if (!o) snprintf(b, sizeof b, "none");
    char gb[256]; int go = 0; gb[0] = 0;   // [2.12b] geometry skips by site
    for (int k = 0; k < ETR_TF_GEOM_N; k++) if (s.geom[k]) go += snprintf(gb + go, sizeof gb - (size_t)go, "%s%s %llu", go ? ", " : " (", k_geom[k], (unsigned long long)s.geom[k]);
    if (go) snprintf(gb + go, sizeof gb - (size_t)go, ")");
    const int red = never || s.verify_bad || s.skip_rec || s.skip_mem || s.skip_geom;
    LOG("%s[vkn] texfill: subresources filled %llu (%.1f MB) by signal: %s; routes: GPU de-swizzle %llu (%.1f MB), CPU %llu (%.1f MB; BC decoded %llu, RGB expanded %llu), "
        "LINEAR %llu; source = our pool's buffer %llu; ASTC subresources %llu (storage all zero %llu), all-zero 16-byte pieces replaced %llu (GOB padding included); skipped: no image %llu, lazy image %llu, format %llu, multisample %llu, "
        "geometry %llu%s, staging memory %llu, recording %llu; staging held %.1f MB (peak %.1f MB, over the cap %llu); NEVER filled but sampled: %llu%s%s",
        red ? RED : "", (unsigned long long)s.subres, s.bytes / 1048576.0, b, (unsigned long long)s.gpu, s.gpu_bytes / 1048576.0, (unsigned long long)s.cpu,
        s.cpu_bytes / 1048576.0, (unsigned long long)s.decoded, (unsigned long long)s.expanded, (unsigned long long)s.linear, (unsigned long long)s.src_pool,
        (unsigned long long)s.astc_fills, (unsigned long long)s.astc_empty, (unsigned long long)s.astc_zero,
        (unsigned long long)s.skip_noimg, (unsigned long long)s.skip_lazy, (unsigned long long)s.skip_fmt, (unsigned long long)s.skip_ms, (unsigned long long)s.skip_geom, gb,
        (unsigned long long)s.skip_mem, (unsigned long long)s.skip_rec, s.staging_live / 1048576.0, s.staging_peak / 1048576.0, (unsigned long long)s.over_cap,
        (unsigned long long)never, never && never_list && *never_list ? ": " : "", never && never_list ? never_list : "");
    if (g_level == 2)
        LOG("%s[vkn] texfill verify: read back %llu, equal %llu, MISMATCH %llu, still on the GPU %llu", s.verify_bad ? RED : "", (unsigned long long)(s.verify_ok + s.verify_bad),
            (unsigned long long)s.verify_ok, (unsigned long long)s.verify_bad, (unsigned long long)s.verify_pending);
}
void etr_vkn_texfill_reset(void) {
    for (;;) {   // everything pending is finished (the tests wait for the GPU first)
        pthread_mutex_lock(&g_pmu);
        if (g_phead == g_ptail) { pthread_mutex_unlock(&g_pmu); break; }
        const tf_pend p = g_pend[g_phead++ % g_pcap];
        pthread_mutex_unlock(&g_pmu);
        stage_free(&p.b); if (p.v) { stage_free(&p.v->rb); free(p.v->ref); free(p.v); }
    }
    pthread_mutex_lock(&g_gmu); gpu_free_locked(vkn_device()); pthread_mutex_unlock(&g_gmu);
}
#endif
