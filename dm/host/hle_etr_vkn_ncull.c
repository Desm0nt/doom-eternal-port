// [ETERNAL route B] Package 3.15б: our compute triangle culling for the shading pass (the interface, the Switch's meaning and the switches:
// hle_etr_vkn_ncull.h; plan 4.7 "[3.15б 27.11]"). main = main.raw of update v983040.
//
// Per context (one recorder thread each): the pending batch (packets, workgroup map, gathered uniform rows, copied index lists) in CPU
// arrays; at the flush it is copied into the context's chunk of OUR host-visible buffer memory with device addresses (one part per
// command buffer of the context's ring: a part is reused only when its command buffer is begun again, i.e. its GPU work is done - the rule
// of vkn_mtf_begin - or 3 frames after its last use), then: a barrier (every earlier write -> the kernel's reads and writes; the earlier
// indirect / index reads of s0 / s1 -> the kernel's writes), the pipeline, the push constants, vkCmdDispatch over the batch (65535
// workgroups a dispatch), a barrier (the kernel's writes -> indirect command and index reads). Route B's compute cache of the context is
// told (etr_vkn_comp_new_recording: our pipeline was bound in between).
// What a packet needs: the record (s0 + slot * 20) and the run of s1 from record.firstIndex resolvable to a pool buffer with a device
// address (else the packet is LOST: nothing appended, the shading pass draws nothing for it - counted, red; never seen expected: the game
// binds s0 / s1 from one memory pool); the index list resolvable (else a copy into our chunk); the position attribute in a supported
// format of a non-instanced stream whose bound range resolves as one piece, a decompiled VS (hle_etr_vkn_ncull_vs.glsl) - else the packet
// is an IDENTITY packet (every triangle appended untested: correct, no saving; counted by reason).
#ifdef DM_GAME_ETERNAL
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#include "hle.h"
#include "../gfx/vkn/vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL: modules / compute pipelines under the creation lock (hle_etr_vkn_drv.c; weak)
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pso.h"
#include "hle_etr_vkn_ncull.h"
#include "hle_etr_vkn_ctx.h"   // [cull3 28.11] ETR_CTX_REC: every recorder (the chunk recorders too)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- pure
uint32_t etr_vkn_ncull_fmt_code(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R32G32B32_SFLOAT: return ETR_NC_F_RGB32F;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return ETR_NC_F_RGBA32F;
    case VK_FORMAT_R32G32_SFLOAT: return ETR_NC_F_RG32F;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return ETR_NC_F_RGBA16F;
    case VK_FORMAT_R16G16B16A16_SNORM: return ETR_NC_F_RGBA16_SNORM;
    case VK_FORMAT_R16G16B16A16_UNORM: return ETR_NC_F_RGBA16_UNORM;
    case VK_FORMAT_R16G16B16_SFLOAT: return ETR_NC_F_RGB16F;
    case VK_FORMAT_R16G16B16_SNORM: return ETR_NC_F_RGB16_SNORM;
    case VK_FORMAT_R16G16_SFLOAT: return ETR_NC_F_RG16F;
    case VK_FORMAT_R8G8B8A8_UNORM: return ETR_NC_F_RGBA8_UNORM;
    case VK_FORMAT_R8G8B8A8_SNORM: return ETR_NC_F_RGBA8_SNORM;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return ETR_NC_F_A2B10G10R10_UNORM;
    case VK_FORMAT_R16G16B16_UNORM: return ETR_NC_F_RGB16_UNORM;
    default: return ETR_NC_F_NONE;
    }
}
uint32_t etr_vkn_ncull_fmt_bytes(uint32_t f) {   // [fast40] what the kernel's fetch reads (RGB16 reads 6 bytes via ld16)
    switch (f) {
    case ETR_NC_F_RGBA32F: return 16;
    case ETR_NC_F_RGB32F: return 12;
    case ETR_NC_F_RG32F: case ETR_NC_F_RGBA16F: case ETR_NC_F_RGBA16_SNORM: case ETR_NC_F_RGBA16_UNORM: return 8;
    case ETR_NC_F_RGB16F: case ETR_NC_F_RGB16_SNORM: case ETR_NC_F_RGB16_UNORM: return 6;
    case ETR_NC_F_RG16F: case ETR_NC_F_RGBA8_UNORM: case ETR_NC_F_RGBA8_SNORM: case ETR_NC_F_A2B10G10R10_UNORM: return 4;
    default: return 0;
    }
}
int etr_vkn_ncull_word_slot(const uint32_t *slots, int n) {
    for (int i = 0; i < n; i++) if (slots[i] == 0) return 0;   // the Hi-Z probe family binds slots 0 and 1: the word is c3[0].y
    return 1;
}
int etr_vkn_ncull_loader_skip(const char *nat, const char *cull) {
    if (!nat || strcmp(nat, "1")) return 0;   // route B only
    if (!cull || !*cull) return 0;            // [3.15б finish 27.11] unset = 0 (fwd_direct as DM_GAME_PATCH says) until the phone proves a gain
    const long v = strtol(cull, NULL, 0);
    return v == 1 || v == 2;
}
// The GS's tests (CSCULL_2026-11-06.md 1), statement for statement as the kernel (no contraction: the pragmas above)
int etr_vkn_ncull_tests(const int oc[3], const float xy[6], uint32_t word, uint32_t tests) {
    if (!tests) return ETR_NC_T_VISIBLE;
    if ((oc[0] & oc[1] & oc[2] & 127) != 0) return (tests & 1u) ? ETR_NC_T_FRUSTUM : ETR_NC_T_VISIBLE;
    if (((oc[0] | oc[1] | oc[2]) & 64) != 0) return ETR_NC_T_VISIBLE;
    const float x0 = xy[0], y0 = xy[1], x1 = xy[2], y1 = xy[3], x2 = xy[4], y2 = xy[5];
    if ((word & 0x4000u) && (tests & 2u)) {
        const float sgn = (word & 0x8000u) ? 1.0f : -1.0f;
        const float dy1 = y1 - y0, dx2 = x2 - x0; const float m = dy1 * dx2;
        const float dx1 = x1 - x0, dy2 = y2 - y0; const float area = fmaf(dx1, dy2, -m);
        const float signed_area = area * sgn;
        if (signed_area <= 0.0f) return ETR_NC_T_BACK;
    }
    if (tests & 4u) {
        const float ymax = fmaxf(y0, fmaxf(y1, y2)), ymin = fminf(y0, fminf(y1, y2)), xmax = fmaxf(x0, fmaxf(x1, x2)), xmin = fminf(x0, fminf(x1, x2));
        const float ya = ymax + 0.500999987f, yb = ymin + 0.499000013f, xa = xmax + 0.500999987f, xb = xmin + 0.499000013f;
        const float fya = floorf(ya), fyb = floorf(yb), fxa = floorf(xa), fxb = floorf(xb);
        const int none = (fxb == fxa) || (fyb == fya);
        const int guard = (xb != fxb || isnan(xb)) && (xa != fxa || isnan(xa)) && (yb != fyb || isnan(yb)) && (ya != fya || isnan(ya));
        if (none && guard) return ETR_NC_T_SMALL;
    }
    return ETR_NC_T_VISIBLE;
}
int etr_vkn_ncull_near(const float d[6]) {
    const float p = (d[2] - d[0]) * (d[5] - d[1]), q = (d[3] - d[1]) * (d[4] - d[0]);
    if (fabsf(p - q) <= (fabsf(p) + fabsf(q)) * 2e-3f + 1e-30f) return 1;   // a sliver: the area under 0.2 % of its two terms
    const float b[4] = {fmaxf(d[0], fmaxf(d[2], d[4])) + 0.500999987f, fminf(d[0], fminf(d[2], d[4])) + 0.499000013f,
                        fmaxf(d[1], fmaxf(d[3], d[5])) + 0.500999987f, fminf(d[1], fminf(d[3], d[5])) + 0.499000013f};
    for (int i = 0; i < 4; i++) if (fabsf(b[i] - roundf(b[i])) <= fabsf(b[i]) * 4e-6f + 1e-6f) return 1;
    return 0;
}
uint32_t etr_vkn_ncull_covers(const float xy[6], int w, int h, int cull, float sgn) {
    const double x0 = xy[0], y0 = xy[1], x1 = xy[2], y1 = xy[3], x2 = xy[4], y2 = xy[5];
    double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (!(area == area) || area == 0.0) return 0;   // (NaN / degenerate: no fragments)
    if (cull && area * sgn <= 0.0) return 0;
    // edge functions oriented so that the inside is >= 0; top-left rule: an edge's own pixel centres count only for top / left edges
    const double px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
    const double s = area > 0 ? 1.0 : -1.0;
    double xmin = fmin(x0, fmin(x1, x2)), xmax = fmax(x0, fmax(x1, x2)), ymin = fmin(y0, fmin(y1, y2)), ymax = fmax(y0, fmax(y1, y2));
    int ix0 = (int)floor(xmin - 0.5), ix1 = (int)ceil(xmax - 0.5), iy0 = (int)floor(ymin - 0.5), iy1 = (int)ceil(ymax - 0.5);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > w - 1) ix1 = w - 1;
    if (iy1 > h - 1) iy1 = h - 1;
    if (ix1 - ix0 > 4096 || iy1 - iy0 > 4096) return 1;   // (a huge triangle: certainly covers; the tests only ask about culled ones)
    uint32_t n = 0;
    for (int y = iy0; y <= iy1; y++)
        for (int x = ix0; x <= ix1; x++) {
            const double cx = x + 0.5, cy = y + 0.5; int in = 1;
            for (int e = 0; e < 3 && in; e++) {
                const double ax = px[e], ay = py[e], bx = px[(e + 1) % 3], by = py[(e + 1) % 3];
                const double f = ((bx - ax) * (cy - ay) - (by - ay) * (cx - ax)) * s;
                if (f > 0) continue;
                if (f < 0) { in = 0; continue; }
                const double ex = (bx - ax) * s, ey = (by - ay) * s;   // on the edge: top (horizontal, inside below) or left edges own it
                if (!((ey == 0 && ex < 0) || ey > 0)) in = 0;
            }
            n += (uint32_t)in;
        }
    return n;
}
uint32_t etr_vkn_ncull_model_append(uint32_t rec[5], uint16_t *s1, uint32_t s1_slots, const uint16_t *ix, const uint8_t *vis, uint32_t n) {
    uint32_t total = 0;
    for (uint32_t t = 0; t < n; t++) total += vis[t] ? 3u : 0u;
    if (!total) return 0;
    const uint32_t base = rec[0]; rec[0] += total;
    const uint32_t run = rec[2] + base;
    if (!(run <= s1_slots && total <= s1_slots - run)) return 0;
    uint32_t o = run;
    for (uint32_t t = 0; t < n; t++) if (vis[t]) { s1[o] = ix[3 * t]; s1[o + 1] = ix[3 * t + 1]; s1[o + 2] = ix[3 * t + 2]; o += 3; }
    return total;
}
int etr_vkn_ncull_packet_s1(etr_vkn_ncull_packet *p, uint64_t run_dev, uint64_t run_len, uint32_t first, uint64_t s1_bytes) {
    const uint64_t at = (uint64_t)(first & ~1u) * 2;   // the word holding the run's first half
    if (!run_dev || at >= s1_bytes || (run_dev & 3)) return -1;
    uint64_t slots = (at + (run_len < s1_bytes - at ? run_len : s1_bytes - at)) / 2;
    if (slots > 0xffffffffu) slots = 0xffffffffu;
    p->s1 = run_dev - at; p->s1_slots = (uint32_t)slots;
    return 0;
}
// [cull3 28.11] a strip / fan as the triangles the GS saw (Vulkan's order: strip i even (i, i+1, i+2), odd (i+1, i, i+2); fan (i+1, i+2, 0))
static uint32_t ix_get(const void *p, uint32_t isz, uint32_t i) {
    if (isz == 4) { uint32_t v; memcpy(&v, (const uint8_t *)p + 4 * (size_t)i, 4); return v; }
    if (isz == 2) { uint16_t v; memcpy(&v, (const uint8_t *)p + 2 * (size_t)i, 2); return v; }
    return ((const uint8_t *)p)[i];
}
static void ix_put(void *p, uint32_t isz, uint32_t i, uint32_t v) {
    if (isz == 4) memcpy((uint8_t *)p + 4 * (size_t)i, &v, 4);
    else if (isz == 2) { const uint16_t s = (uint16_t)v; memcpy((uint8_t *)p + 2 * (size_t)i, &s, 2); }
    else ((uint8_t *)p)[i] = (uint8_t)v;
}
uint32_t etr_vkn_ncull_assemble(uint32_t prim, int restart, uint32_t rindex, const void *ix, uint32_t isz, uint32_t n, void *out) {
    if ((prim != 5 && prim != 6) || (isz != 1 && isz != 2 && isz != 4) || !ix || !out) return 0;
    const uint32_t rs = rindex & (isz == 4 ? 0xffffffffu : isz == 2 ? 0xffffu : 0xffu);
    uint32_t o = 0, s = 0;   // s: where the current strip / fan starts
    while (s < n) {
        uint32_t e = s;
        while (e < n && !(restart && ix_get(ix, isz, e) == rs)) e++;   // [s, e): one strip / fan
        for (uint32_t i = s; i + 2 < e; i++) {
            const uint32_t k = i - s; uint32_t a, b, c;
            if (prim == 5) { a = k & 1 ? i + 1 : i; b = k & 1 ? i : i + 1; c = i + 2; }
            else { a = i + 1; b = i + 2; c = s; }
            ix_put(out, isz, o++, ix_get(ix, isz, a)); ix_put(out, isz, o++, ix_get(ix, isz, b)); ix_put(out, isz, o++, ix_get(ix, isz, c));
        }
        s = e + 1;
    }
    return o;
}
uint32_t etr_vkn_ncull_stride_word(uint32_t stride, uint64_t vb_bytes, uint32_t off, uint32_t fb) {
    if (!stride || stride > 255 || (stride & 1) || !fb || (off & 1) || (uint64_t)off + fb > vb_bytes) return 0;   // [3.15б finish] 2-byte alignment: the kernel reads unaligned words
    uint64_t nv = (vb_bytes - off - fb) / stride + 1;   // vertices whose fetch stays inside the bound range
    if (nv > 0xffffffu) nv = 0xffffffu;
    return stride | (uint32_t)nv << 8;
}

// ---------------------------------------------------------------- the engine
// weak: a link without route B's pieces (host tests) keeps the pure part
__attribute__((weak)) const vkn_dev *vkn_device(void);
__attribute__((weak)) int vkn_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer);
__attribute__((weak)) VkShaderModule vkn_module_create(const uint32_t *words, size_t n);
__attribute__((weak)) uint64_t vkn_frame(void);
__attribute__((weak)) uint64_t vkn_pool_map_gen(void);
__attribute__((weak)) void vkn_rp_set_after_hook(void (*fn)(VkCommandBuffer cb, uint32_t ctx));
__attribute__((weak)) int etr_vkn_pool_piece(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *len);
__attribute__((weak)) void etr_vkn_comp_new_recording(int ctx);
__attribute__((weak)) int etr_vkn_tricull_records(void);      // hle_etr_vkn_tricull.c: 1 dead (fwd_direct), 0 read, -1 unknown
__attribute__((weak)) uint64_t etr_vkn_frame_presents(void);
extern int dm_vk_bda_vkn __attribute__((weak));              // android/vulkan_present.cpp: bufferDeviceAddress enabled for route B
extern VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *) __attribute__((weak));

static const uint32_t k_spv[] = {
#include "hle_etr_vkn_ncull_comp.inc"
};
enum { CTXN = ETR_CTX_REC, NPART = 6, NCH = 8, CHUNK = 4u << 20, VMAX = 64, WG_MAX = 65535, RSN = 8192 };
static int g_mode = 0, g_inst, g_stats_on, g_every = 16, g_writer = -1, g_tests = 5;   // [cullperf 29.11] tests 5 = frustum + small (back face: the rasteriser's)
static int g_min = 256, g_par = 1, g_bar = 1;   // [cullperf 29.11] DM_VK_NATIVE_CULL_MIN / _PARREC / _BAR
static int g_s1every = 64;   // [cull7 28.11] DM_VK_NATIVE_CULL_S1EVERY
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static VkPipeline g_pipe; static VkPipelineLayout g_pl;
static PFN_vkGetBufferDeviceAddress g_bda;
static uint32_t g_sg_size;
static VkBuffer g_stats_buf; static VkDeviceMemory g_stats_mem; static uint32_t *g_stats_cpu; static uint64_t g_stats_dev; static uint32_t g_stats_last[5];
static _Atomic uint64_t c_pc_hit, c_tested, c_noted, c_tris, c_ident[ETR_NC_I_N], c_lost[ETR_NC_L_N], c_flush[ETR_NC_W_N], c_disp, c_wg, c_skip0, c_rec_nz, c_rec_odd,
    c_idx_copy, c_idx_copy_b, c_flush_ns, c_chunks, c_chunk_fail, c_parts, c_v_pk, c_v_tris, c_v_mis, c_v_edge, c_v_cover, c_v_frust,
    c_v_skip, c_lost_told[ETR_NC_L_N], c_s1_short, c_s1_beyond, c_multi, c_v_list, c_v_list_pk, c_v_list_skip, c_topo, g_s1_short_told, g_topo_told,   // [3.15б fix 27.11] the last six
    c_rec_bv, c_rec_bi, c_ctx_out, c_asm, c_asm_tris, c_wide, c_wide_told, c_v_id;   // [cull3 28.11] record words 3 / 4 non-zero at the note, recorders past the table, strips / fans assembled, u32 lists past 16 bits, identity packets list-checked
static _Atomic uint32_t g_v_logged;
static _Atomic uint64_t c_sh_direct, c_cf, c_cf_disp, c_pw_pk, c_pw_t, c_pw_fr, c_pw_fr_t, c_pw_all, c_pw_all_t;   // [cullperf 29.11] chunk flushes; whole-packet potential (CULL=2)
// [cull4 28.11] the safety latch (DM_VK_NATIVE_CULL_SAFE): records the shading pass read that nothing wrote -> the six sites draw full lists
static int g_safe = 1;
static _Atomic int g_full;
static _Atomic uint64_t g_full_fid, c_site, c_full_draws, c_full_at, c_l_unfed, c_l_gapf;
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
static uint64_t nc_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *cpu; uint64_t dev, used; } chunk;
typedef struct {   // a sampled packet of mode 2: its inputs as the CPU saw them at draw time, its bits in a chunk
    uint32_t tris, kind, fmt, word, w, h; float vp[4]; const uint32_t *bits;
    uint16_t *ix; int32_t *vi; uint8_t *pos; float *k; uint32_t nk;
    // [3.15б fix 27.11] the list check: the record and the s1 window from the record's firstIndex AS THE SHADING DRAW READS THEM (the record's
    // piece, s1's BASE piece + firstIndex), copied by the GPU right after the kernel; verify looks for every triangle the kernel kept there
    VkBuffer rbuf, sbuf; uint64_t roff, soff, savail; uint32_t first, pki, lhalves; const uint32_t *lrec; const uint16_t *lwin;
} vpk;
// [cull6 28.11] CULL=2: a sampled shading draw of a kernel record - the record's words as the CPU saw them at the draw, and (snap) the
// 20 bytes as the GPU left them after the shading pass (copied right after its render pass ends; checked when the part is reused)
// [cull7 28.11] + (s1w) a sampled slot's s1 window: the memory at s1 + 2 x (firstIndex & ~1) copied after the pass (sb, so, sl: its pool piece),
// bdev = the device address the draw's index binding reads there, mdev = that memory's; probe = the cull6 record check is on for it
typedef struct { uint64_t ind; uint32_t fi, cnt; VkBuffer rb; uint64_t ro; const uint32_t *snap;
                 int probe, s1w; uint32_t slot, wn; VkBuffer sb; uint64_t so, sl, bdev, mdev, frame; const uint16_t *win; } sprb;
// [cull7 28.11] a sampled slot's record as the kernel fed it this batch (pending until the flush): the pre-pass list on the CPU at the note
// (triangle keys sorted, the first indices raw), the pieces the GPU copies right after the kernel (record, s1 window, the pre-pass list)
typedef struct { uint64_t rec, frame, kdev; uint32_t slot, first, nidx, isz, pn, multi; VkBuffer rb, sb, pb; uint64_t ro, so, sl, po;
                 uint64_t *keys; uint32_t nkeys; uint16_t *raw; uint32_t nraw; } kq;
// [cullperf 29.11] the per-packet counters of a recorder, written by its own thread only (a relaxed load + store, no shared cache line
// bounced between the P3 chunk threads); the census and etr_vkn_ncull_stat add them over the recorders
enum { H_NOTED, H_TRIS, H_TESTED, H_NOTE_NS, H_PCHIT, H_SMALL, H_SMALL_T, H_B0, H_BT0 = H_B0 + 5, H_N = H_BT0 + 5 };
#define HI(c, k, v) atomic_store_explicit(&(c)->h[k], atomic_load_explicit(&(c)->h[k], RLX) + (uint64_t)(v), RLX)
typedef struct { VkCommandBuffer cb; uint64_t last_frame; chunk ch[NCH]; int nch; vpk *v; uint32_t nv, cap_v; sprb *pr; uint32_t npr, cap_pr; } part;
typedef struct {
    VkCommandBuffer cb; uint64_t serial; int pi;   // the open recording, its part
    part p[NPART]; int np;
    etr_vkn_ncull_packet *pk; uint32_t npk, cap_pk;
    uint32_t *wg; uint32_t nwg, cap_wg;            // (packet, first triangle) pairs
    float *k; uint32_t nk, cap_k;                  // rows (4 floats each)
    uint8_t *ic; uint64_t nic, cap_ic;             // copied index lists (16-byte aligned pieces)
    uint32_t *icref; uint32_t nicref, cap_icref;   // packets whose idx is an offset into ic
    vpk *v; uint32_t nv, cap_v;                    // this batch's sampled packets
    uint64_t vtick;
    struct { uint64_t lo, hi, dev; } pc[4]; uint32_t pc_next;   // [3.15б finish] the last pool pieces found (s0, s1, the vertex / index pools)
    uint64_t shc_s0, shc_s1;                       // [3.15б finish] the record / list ranges told to the shadow cache this recording
    uint64_t s1_addr, s1_size, s1_dev, s1_len;     // [3.15б fix 27.11] s1 from its BASE (what the shading draw binds): device address, contiguous bytes
    struct { uint64_t rec, serial; } *rs;          // [3.15б fix 27.11] the records this recording's packets fed (open addressing, stamped by serial)
    sprb *q; uint32_t nq, cap_q; uint64_t ptick;   // [cull6 28.11] this recording's sampled shading draws not copied yet (the pass is open)
    kq *kq; uint32_t nkq, cap_kq;                  // [cull7 28.11] this batch's sampled records (the kernel's snapshot at the flush)
    _Atomic uint64_t h[H_N];                       // [cullperf 29.11]
} nctx;
static nctx g_c[CTXN];

static int grow(void **p, uint32_t *cap, uint32_t need, size_t el) {
    if (need <= *cap) return 0;
    uint32_t c = *cap ? *cap : 256; while (c < need) c *= 2;
    void *n = realloc(*p, (size_t)c * el); if (!n) return -1;
    *p = n; *cap = c; return 0;
}
static uint64_t dev_of(VkBuffer b) {   // device address of a buffer (a few distinct pool buffers: a small cache, valid for one pool map generation)
    static __thread struct { VkBuffer b; uint64_t a, gen; } cache[32];
    const uint32_t h = (uint32_t)(((uint64_t)(uintptr_t)b >> 4) * 0x9e3779b97f4a7c15ull >> 59);
    const uint64_t gen = vkn_pool_map_gen ? vkn_pool_map_gen() : 0;
    if (cache[h].b == b && cache[h].a && cache[h].gen == gen) return cache[h].a;
    const vkn_dev *d = vkn_device ? vkn_device() : NULL;
    if (!d || !g_bda || !b) return 0;
    VkBufferDeviceAddressInfo bi = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b};
    const uint64_t a = g_bda(d->dev, &bi);
    cache[h].b = b; cache[h].a = a; cache[h].gen = gen; return a;
}
static uint64_t dev_piece(uint64_t cpu, uint64_t n, uint64_t *len) {   // [cpu, cpu + n) in one pool buffer piece -> its device address (0 = none)
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0, l = 0;
    if (!cpu || !etr_vkn_pool_piece || etr_vkn_pool_piece((const void *)(uintptr_t)cpu, n ? n : 1, &b, &off, &l) < 0 || l < n) return 0;
    const uint64_t a = dev_of(b);
    if (len) *len = l;
    return a ? a + off : 0;
}
// [3.15б fix 27.11] [cpu, cpu + len) in one pool buffer piece, len <= n the contiguous part (dev_piece wants all n bytes): its device address
static uint64_t dev_run(uint64_t cpu, uint64_t n, uint64_t *len) {
    VkBuffer b = VK_NULL_HANDLE; uint64_t off = 0, l = 0;
    *len = 0;
    if (!cpu || !n || !etr_vkn_pool_piece || etr_vkn_pool_piece((const void *)(uintptr_t)cpu, n, &b, &off, &l) < 0 || !l) return 0;
    const uint64_t a = dev_of(b);
    if (!a) return 0;
    *len = l < n ? l : n;
    return a + off;
}
// [3.15б finish 27.11] the same through the context's last pieces (s0 / s1 / the vertex and index pools repeat packet after packet: the pool
// search and the device-address query once per piece and recording; a piece is [cpu, cpu + len) = [dev, dev + len), one buffer)
static uint64_t dev_piece_c(nctx *c, uint64_t cpu, uint64_t n, uint64_t *len) {
    if (!cpu) return 0;
    const uint64_t need = n ? n : 1;
    for (int i = 0; i < 4; i++)
        if (c->pc[i].hi && cpu >= c->pc[i].lo && cpu + need <= c->pc[i].hi) {
            HI(c, H_PCHIT, 1);
            if (len) *len = c->pc[i].hi - cpu;
            return c->pc[i].dev + (cpu - c->pc[i].lo);
        }
    uint64_t l = 0;
    const uint64_t d = dev_piece(cpu, n, &l);
    if (d && l >= need) { const uint32_t k = c->pc_next++ & 3u; c->pc[k].lo = cpu; c->pc[k].hi = cpu + l; c->pc[k].dev = d; }
    if (len) *len = l;
    return d;
}
static int buf_make(uint64_t size, VkBuffer *buf, VkDeviceMemory *mem, uint8_t **cpu, uint64_t *dev) {
    const vkn_dev *d = vkn_device ? vkn_device() : NULL;
    if (!d || !vkn_mem_type) return -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(d->dev, &bi, NULL, buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, *buf, &mr);
    const int t = vkn_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateFlagsInfo fl = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl, mr.size, (uint32_t)t};
    void *p = NULL;
    if (t < 0 || vkAllocateMemory(d->dev, &ai, NULL, mem) != VK_SUCCESS) { vkDestroyBuffer(d->dev, *buf, NULL); return -1; }
    if (vkBindBufferMemory(d->dev, *buf, *mem, 0) != VK_SUCCESS || vkMapMemory(d->dev, *mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        vkDestroyBuffer(d->dev, *buf, NULL); vkFreeMemory(d->dev, *mem, NULL); return -1;
    }
    *cpu = (uint8_t *)p; *dev = dev_of(*buf);
    return *dev ? 0 : -1;
}

static void hook_after(VkCommandBuffer cb, uint32_t ctx);
static void init_once(void) {
    g_writer = 0;
    const vkn_dev *d = vkn_device ? vkn_device() : NULL;
    const int recs = etr_vkn_tricull_records ? etr_vkn_tricull_records() : -1;
    const char *why = NULL;
    if (!g_mode) why = "DM_VK_NATIVE_CULL=0";
    else if (recs != 0) why = recs == 1 ? "fwd_direct is applied (DM_VK_NATIVE_CULL=0 at load, or the loader kept it): nothing reads the records" : "the six sites are unknown words (another build)";
    else if (!d) why = "no device";
    else if (!(&dm_vk_bda_vkn && dm_vk_bda_vkn > 0)) why = "the device has no bufferDeviceAddress (android/vulkan_present.cpp did not enable it)";
    else if (!vkn_rp_set_after_hook || !etr_vkn_pool_piece || !vkn_module_create || !vkn_mem_type) why = "a link without route B's pass / pool layer";
    if (!why) {
        g_bda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddress");
        if (!g_bda) g_bda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(d->dev, "vkGetBufferDeviceAddressKHR");
        if (!g_bda) why = "no vkGetBufferDeviceAddress entry";
    }
    if (!why) {
        VkPhysicalDeviceSubgroupProperties sp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sp};
        const VkSubgroupFeatureFlags ops = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
        if (d->props.apiVersion < VK_API_VERSION_1_1 || !vkGetPhysicalDeviceProperties2) why = "no Vulkan 1.1 (subgroup properties)";
        else {
            vkGetPhysicalDeviceProperties2(d->phys, &p2); g_sg_size = sp.subgroupSize;
            if (!(sp.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) || (sp.supportedOperations & ops) != ops || sp.subgroupSize < 1 || sp.subgroupSize > 128) why = "no subgroup ballot in compute";
        }
    }
    const uint64_t t0 = nc_now();
    if (!why) {
        const VkShaderModule m = vkn_module_create(k_spv, sizeof k_spv / 4);
        const VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(etr_vkn_ncull_push)};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
        if (!m || vkCreatePipelineLayout(d->dev, &li, NULL, &g_pl) != VK_SUCCESS) why = "shader module / pipeline layout refused";
        else {
            VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL};
            ci.layout = g_pl;
            if (vkn_drvw_ccp(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe) != VK_SUCCESS) { g_pipe = VK_NULL_HANDLE; why = "compute pipeline refused"; }
        }
        if (m) vkDestroyShaderModule(d->dev, m, NULL);
    }
    if (!why && buf_make(64, &g_stats_buf, &g_stats_mem, (uint8_t **)&g_stats_cpu, &g_stats_dev)) why = "no host-visible memory with device addresses";
    if (why) {
        LOG("%s[vkn] ncull [3.15б]: DM_VK_NATIVE_CULL=%d: no compute cull - %s; %s", g_mode ? RED : "", g_mode, why,
            recs == 0 ? "the culling geometry stage STAYS in the pre-pass pipelines and writes the records itself (exact, slower)" : "the shading pass draws the full lists (fwd_direct)");
        return;
    }
    memset(g_stats_cpu, 0, 64);
    vkn_rp_set_after_hook(hook_after);
    g_writer = 1;
    LOG("[vkn] ncull [3.15б]: DM_VK_NATIVE_CULL=%d: compute cull ready in %.1f ms (%zu SPIR-V words, %d decompiled pre-pass vertex shader(s), subgroup size %u, kernel "
        "counters %s, verify every %d); fwd_direct not applied: the shading pass draws the game's own indirect records, which the kernel writes",
        g_mode, (double)(nc_now() - t0) / 1e6, sizeof k_spv / 4, etr_vkn_ncull_vs_kinds(), g_sg_size, g_stats_on || g_mode == 2 ? "on" : "off", g_every);
}
void etr_vkn_ncull_install(void) {
    if (g_inst) return;
    g_inst = 1;
    g_mode = env_int("DM_VK_NATIVE_CULL", 0); if (g_mode < 0 || g_mode > 2) g_mode = 0;   // [3.15б finish 27.11] default 0 until the phone proves a gain
    g_tests = env_int("DM_VK_NATIVE_CULL_TESTS", 5) & 7;   // [cullperf 29.11] default 5: no back-face test (=7 the GS's three)
    g_min = env_int("DM_VK_NATIVE_CULL_MIN", 256); if (g_min < 0) g_min = 0;   // [cullperf 29.11] packets below MIN triangles: not culled, shading draws them directly
    g_par = env_int("DM_VK_NATIVE_CULL_PARREC", 1) > 0;   // [cullperf 29.11] P3 splits the pre-pass with the cull on (one dispatch in the tail)
    g_bar = env_int("DM_VK_NATIVE_CULL_BAR", 1) > 0;      // [cullperf 29.11] the barrier before the kernel without the pre-pass's attachment writes (=0: ALL_COMMANDS)   // [3.15б finish] 1 frustum, 2 back face, 4 small; 0 = the kernel copies every list (its cost alone)
    g_stats_on = env_int("DM_VK_NATIVE_CULL_STATS", 0) > 0;
    g_every = env_int("DM_VK_NATIVE_CULL_EVERY", 16); if (g_every < 1) g_every = 1;
    g_s1every = env_int("DM_VK_NATIVE_CULL_S1EVERY", 64); if (g_s1every < 1) g_s1every = 1;   // [cull7 28.11] CULL=2: 1 slot in N gets the s1 window check
    g_safe = env_int("DM_VK_NATIVE_CULL_SAFE", 1) > 0;   // [cull4 28.11] default on: never-written records turn the six sites to full lists (=0: report only)
    LOG("[vkn] ncull [3.15б]: DM_VK_NATIVE_CULL=%d (%s); [cullperf] tests %d (_TESTS: 1 frustum 2 back 4 small), packets from %d triangles (_MIN; smaller: direct "
        "shading), P3 pre-pass split %s (_PARREC), kernel barrier %s (_BAR)", g_mode, g_mode == 0 ? "off: fwd_direct as DM_GAME_PATCH says" : g_mode == 2 ? "compute cull + verify" : "compute cull",
        g_tests, g_min, g_par ? "on" : "off", g_bar ? "narrow" : "ALL_COMMANDS");
}
int etr_vkn_ncull_mode(void) { return g_mode; }
int etr_vkn_ncull_noting(void) { return g_writer > 0; }   // [5.15ж 1.12] what _note / _gs_fed check first (the draw skips nc_fill without it)
int etr_vkn_ncull_writer(void) {
    if (!g_inst || !g_mode) return 0;
    pthread_once(&g_once, init_once);
    return g_writer > 0;
}

// ---- parts: the chunks of one command buffer of the context's ring
static void verify_part(part *pt);
static _Atomic uint64_t c_p_seen, c_p_copied, c_p_same, c_p_changed, c_p_zero, c_p_zero_ch, c_p_odd, c_p_undone, c_p_nopass, c_p_nopiece, c_p_cpu_nz;   // [cull6 28.11]
static _Atomic uint32_t g_p_told;
static void kq_drop(nctx *c);   // [cull7 28.11]
static void part_reset(part *pt) { for (int k = 0; k < pt->nch; k++) pt->ch[k].used = 0; verify_part(pt); }
static void new_recording(nctx *c, VkCommandBuffer cb, uint64_t serial) {
    if (c->npk) {   // (never expected: every pass end dispatches; a batch of a recording that ended without one is lost)
        atomic_fetch_add_explicit(&c_lost[ETR_NC_L_ROOM], c->npk, RLX);
        if (!atomic_exchange_explicit(&c_lost_told[ETR_NC_L_ROOM], 1, RLX)) LOG(RED "[vkn] ncull [3.15б]: %u packets of a recording that ended without a dispatch: LOST (counted)", c->npk);
        for (uint32_t i = 0; i < c->nv; i++) { free(c->v[i].ix); free(c->v[i].vi); free(c->v[i].pos); free(c->v[i].k); }
    }
    if (c->nq) { atomic_fetch_add_explicit(&c_p_nopass, c->nq, RLX); c->nq = 0; }   // [cull6] sampled draws of a recording whose pass never ended here
    kq_drop(c);   // [cull7] (a batch without a dispatch)
    c->cb = cb; c->serial = serial; c->npk = c->nwg = c->nk = 0; c->nic = 0; c->nicref = 0; c->nv = 0;
    memset(c->pc, 0, sizeof c->pc); c->pc_next = 0; c->shc_s0 = c->shc_s1 = 0; c->s1_addr = c->s1_size = c->s1_dev = c->s1_len = 0;
    const uint64_t fr = vkn_frame ? vkn_frame() : 0;
    int pi = -1;
    for (int i = 0; i < c->np; i++) if (c->p[i].cb == cb) { pi = i; break; }   // begun again: its GPU work is done
    if (pi < 0) for (int i = 0; i < c->np; i++) if (c->p[i].last_frame + 3 <= fr) { pi = i; break; }
    if (pi < 0 && c->np < NPART) { pi = c->np++; memset(&c->p[pi], 0, sizeof c->p[pi]); atomic_fetch_add_explicit(&c_parts, 1, RLX); }
    if (pi < 0) { pi = 0; for (int i = 1; i < c->np; i++) if (c->p[i].last_frame < c->p[pi].last_frame) pi = i; }   // (the oldest)
    c->pi = pi; c->p[pi].cb = cb; c->p[pi].last_frame = fr;
    part_reset(&c->p[pi]);
}
static __thread VkBuffer t_pa_buf; static __thread uint64_t t_pa_off;   // [3.15б fix 27.11] the last part_alloc's chunk buffer and offset
static int part_alloc(part *pt, uint64_t n, uint8_t **cpu, uint64_t *dev) {   // n bytes, 16-aligned, in one chunk of the part
    n = (n + 15) & ~15ull;
    if (n > CHUNK) return -1;
    for (int k = 0; k < pt->nch; k++)
        if (pt->ch[k].used + n <= CHUNK) { *cpu = pt->ch[k].cpu + pt->ch[k].used; *dev = pt->ch[k].dev + pt->ch[k].used; t_pa_buf = pt->ch[k].buf; t_pa_off = pt->ch[k].used; pt->ch[k].used += n; return 0; }
    if (pt->nch >= NCH) return -1;
    chunk *h = &pt->ch[pt->nch];
    if (buf_make(CHUNK, &h->buf, &h->mem, &h->cpu, &h->dev)) { atomic_fetch_add_explicit(&c_chunk_fail, 1, RLX); return -1; }
    pt->nch++; atomic_fetch_add_explicit(&c_chunks, 1, RLX);
    h->used = n; *cpu = h->cpu; *dev = h->dev; t_pa_buf = h->buf; t_pa_off = 0; return 0;
}

// ---- [3.15б fix 27.11] s1 as the shading draw reads it
// The view of a record's list: buffer b and offset off such that b at off + 2 x first holds s1 + 2 x first, and len contiguous bytes from
// s1 + 2 x (first & ~1). 0 = ok; -1 = no piece, or its offset is below 2 x (first & ~1) (cannot be bound with the record's firstIndex).
static int s1_view(uint64_t s1, uint64_t s1n, uint32_t first, VkBuffer *b, uint64_t *off, uint64_t *len) {
    const uint64_t at = (uint64_t)(first & ~1u) * 2;
    VkBuffer bb = VK_NULL_HANDLE; uint64_t o = 0, l = 0;
    if (!s1 || at >= s1n || !etr_vkn_pool_piece || etr_vkn_pool_piece((const void *)(uintptr_t)(s1 + at), s1n - at, &bb, &o, &l) < 0 || !l || o < at) return -1;
    *b = bb; *off = o - at; *len = l; return 0;
}
// the (s0, s1) bindings the notes saw (the draw path asks by its index buffer and record): written under a lock, s0 published last
enum { NREG = 32 };
static struct { _Atomic uint64_t s0; uint64_t s0n, s1, s1n; _Atomic int whole; } g_reg[NREG];   // whole: s1 in one piece from its base (the usual binding is right)
static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_draw_ib, c_draw_ib_moved, c_draw_ib_bad;
static void reg_note(const etr_vkn_ncull_in *in, int whole) {
    for (int i = 0; i < NREG; i++) {
        const uint64_t a = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!a) break;
        if (a == in->s0.addr && g_reg[i].s0n == in->s0.size && g_reg[i].s1 == in->s1.addr && g_reg[i].s1n == in->s1.size) { atomic_store_explicit(&g_reg[i].whole, whole, RLX); return; }
    }
    pthread_mutex_lock(&g_reg_mu);
    int i = 0;
    for (; i < NREG; i++) {
        const uint64_t a = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!a) break;
        if (a == in->s0.addr && g_reg[i].s0n == in->s0.size && g_reg[i].s1 == in->s1.addr && g_reg[i].s1n == in->s1.size) break;
    }
    if (i < NREG && !atomic_load_explicit(&g_reg[i].s0, memory_order_acquire)) {
        g_reg[i].s0n = in->s0.size; g_reg[i].s1 = in->s1.addr; g_reg[i].s1n = in->s1.size; atomic_store_explicit(&g_reg[i].whole, whole, RLX);
        atomic_store_explicit(&g_reg[i].s0, in->s0.addr, memory_order_release);
    } else if (i < NREG) atomic_store_explicit(&g_reg[i].whole, whole, RLX);
    pthread_mutex_unlock(&g_reg_mu);
}
// The draw path (hle_etr_vkn_draw.c, an indirect draw): 1 = ib is the s1 of records the kernel writes and ind one of them - bind (*buf, *off),
// the record's view (the same pieces the kernel's runs use); 0 = not such a draw (the usual resolution); -1 = such a draw whose view cannot be
// bound (its packets were lost: count 0)
int etr_vkn_ncull_draw_ib(uint64_t ib, uint64_t ind, VkBuffer *buf, uint64_t *off) {
    if (g_writer <= 0 || !ib || !ind) return 0;
    for (int i = 0; i < NREG; i++) {
        const uint64_t a = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!a) return 0;
        if (ind < a || ind + 20 > a + g_reg[i].s0n || ib != g_reg[i].s1) continue;
        atomic_fetch_add_explicit(&c_draw_ib, 1, RLX);
        if (atomic_load_explicit(&g_reg[i].whole, RLX)) return 0;   // (s1 in one piece: the usual binding at its base is the view of every record)
        uint32_t first; memcpy(&first, (const void *)(uintptr_t)(ind + 8), 4);   // (the CPU wrote it: the kernel adds to word 0 only)
        uint64_t len = 0;
        if (s1_view(ib, g_reg[i].s1n, first, buf, off, &len)) { atomic_fetch_add_explicit(&c_draw_ib_bad, 1, RLX); return -1; }
        VkBuffer b0 = VK_NULL_HANDLE; uint64_t o0 = 0, l0 = 0;
        if (etr_vkn_pool_piece((const void *)(uintptr_t)ib, 2, &b0, &o0, &l0) < 0 || b0 != *buf || o0 != *off) atomic_fetch_add_explicit(&c_draw_ib_moved, 1, RLX);
        return 1;
    }
    return 0;
}

// ---- [cull3 28.11] the record ledger (hle_etr_vkn_ncull.h etr_vkn_ncull_ind_read): per frame (presents so far, 8 kept), per registered
// (s0, s1) pair (the first LREG of g_reg), per slot: written by the kernel (a packet noted) / by a culling GS that stayed; the reads of the
// shading pass logged (reg, slot, firstIndex as the CPU wrote it). A frame is checked when its ledger entry is taken again 8 frames later.
// [cull4 28.11] + the reads our shading loop made of records outside every fed pair at the time (addresses; resolved at the check).
enum { LF = 8, LREG = 4, LW = 16384 / 32, RLOG = 16384, LTOLD = 6, ULOG = 2048 };
typedef struct { _Atomic uint64_t fid; _Atomic uint32_t w[LREG][LW], g[LREG][LW]; _Atomic uint32_t rn; _Atomic uint64_t rl[RLOG]; _Atomic uint32_t un; _Atomic uint64_t ul[ULOG]; } ledger;
static ledger g_led[LF];
static pthread_mutex_t g_led_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_l_frames, c_l_reads, c_l_kern, c_l_gs, c_l_never, c_l_skew, c_l_full, c_l_other_ib, c_l_other, c_l_ind, c_l_twice;
static _Atomic uint32_t g_l_told, g_l_ib_told;
static uint64_t led_now(void) { return (etr_vkn_frame_presents ? etr_vkn_frame_presents() : vkn_frame ? vkn_frame() : 0) + 1; }   // (0 = an empty entry)
static int led_bit(const _Atomic uint32_t *b, uint32_t slot) { return (int)(atomic_load_explicit(&b[slot >> 5], RLX) >> (slot & 31) & 1u); }
static ledger *led_peek(uint64_t fid) { ledger *l = &g_led[fid % LF]; return atomic_load_explicit(&l->fid, memory_order_acquire) == fid ? l : NULL; }
static int reg_of(uint64_t a) {   // [cull4] the registered pair whose s0 holds record a (any of NREG), -1 = none
    for (int i = 0; i < NREG; i++) {
        const uint64_t s = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!s) return -1;
        if (a >= s && a + 20 <= s + g_reg[i].s0n) return i;
    }
    return -1;
}
static _Atomic uint32_t g_u_told;
static void led_check(ledger *l, uint64_t fid) {   // (under g_led_mu) the reads of frame fid against its writes
    uint32_t n = atomic_load_explicit(&l->rn, RLX); if (n > RLOG) { atomic_fetch_add_explicit(&c_l_full, n - RLOG, RLX); n = RLOG; }
    const ledger *pv = led_peek(fid - 1), *nx = led_peek(fid + 1);
    uint32_t gaps = 0;   // [cull4] reads nothing wrote this frame nor a neighbouring one
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t e = atomic_load_explicit(&l->rl[i], RLX);
        const uint32_t reg = (uint32_t)(e >> 14 & 3u), slot = (uint32_t)(e & 16383u), first = (uint32_t)(e >> 32);
        atomic_fetch_add_explicit(&c_l_reads, 1, RLX);
        if (led_bit(l->w[reg], slot)) { atomic_fetch_add_explicit(&c_l_kern, 1, RLX); continue; }
        if (led_bit(l->g[reg], slot)) { atomic_fetch_add_explicit(&c_l_gs, 1, RLX); continue; }
        atomic_fetch_add_explicit(&c_l_never, 1, RLX);
        const int skew = (pv && (led_bit(pv->w[reg], slot) || led_bit(pv->g[reg], slot))) || (nx && (led_bit(nx->w[reg], slot) || led_bit(nx->g[reg], slot)));
        if (skew) atomic_fetch_add_explicit(&c_l_skew, 1, RLX); else gaps++;
        if ((g_mode == 2 || atomic_load_explicit(&g_l_told, RLX) == 0) && atomic_fetch_add_explicit(&g_l_told, 1, RLX) < LTOLD)
            LOG(RED "[vkn] ncull ledger [cull3]: frame %llu: the shading pass read record slot %u of s0 %#llx (firstIndex %u) that NOTHING wrote this frame "
                "(no kernel packet, no culling GS%s): its count is the CPU's 0 - the surface is drawn as depth only (white)", (unsigned long long)(fid - 1), slot,
                (unsigned long long)atomic_load_explicit(&g_reg[reg].s0, RLX), first, skew ? "; written in a neighbouring frame" : "");
    }
    // [cull4 28.11] our shading loop's reads of records outside every fed pair when read: a pair fed later that frame is checked as above,
    // one still outside every pair was never fed by any pre-pass packet / culling GS (a pre-pass path that does not reach the note)
    uint32_t u = atomic_load_explicit(&l->un, RLX); if (u > ULOG) { atomic_fetch_add_explicit(&c_l_full, u - ULOG, RLX); u = ULOG; }
    for (uint32_t i = 0; i < u; i++) {
        const uint64_t a = atomic_load_explicit(&l->ul[i], RLX);
        const int reg = reg_of(a);
        if (reg >= LREG) continue;   // (a pair past the ledger's four: not checked, as ind_read)
        atomic_fetch_add_explicit(&c_l_reads, 1, RLX);
        if (reg >= 0) {
            const uint64_t s = atomic_load_explicit(&g_reg[reg].s0, RLX);
            if ((a - s) % 20 == 0) {
                const uint32_t slot = (uint32_t)((a - s) / 20);
                if (led_bit(l->w[reg], slot)) { atomic_fetch_add_explicit(&c_l_kern, 1, RLX); continue; }
                if (led_bit(l->g[reg], slot)) { atomic_fetch_add_explicit(&c_l_gs, 1, RLX); continue; }
            }
        }
        atomic_fetch_add_explicit(&c_l_never, 1, RLX); atomic_fetch_add_explicit(&c_l_unfed, 1, RLX); gaps++;
        if ((g_mode == 2 || atomic_load_explicit(&g_u_told, RLX) == 0) && atomic_fetch_add_explicit(&g_u_told, 1, RLX) < LTOLD)
            LOG(RED "[vkn] ncull ledger [cull4]: frame %llu: our shading loop read record %#llx that NO pre-pass packet / culling GS fed (%s): a pre-pass draw "
                "that never reached the note - its count is the CPU's 0 (white)", (unsigned long long)(fid - 1), (unsigned long long)a,
                reg >= 0 ? "its pair is known, this slot was not written that frame" : "no fed pair holds it");
    }
    atomic_fetch_add_explicit(&c_l_frames, 1, RLX);
    if (gaps) {
        const uint64_t gf = atomic_fetch_add_explicit(&c_l_gapf, 1, RLX) + 1;
        if (g_mode == 1 && g_safe && gf >= 3 && !atomic_exchange_explicit(&g_full, 1, RLX)) {
            atomic_store_explicit(&g_full_fid, fid - 1, RLX);
            LOG(RED "[vkn] ncull [cull4]: DM_VK_NATIVE_CULL=1: records the shading pass read were NEVER WRITTEN in %llu checked frames (the last: frame %llu, %u reads): "
                "DM_VK_NATIVE_CULL_SAFE=1 - RB_DrawModelSurfaces' six sites draw the FULL lists from now on (fwd_direct's form: exact, the cull's saving lost; "
                "the kernel and the ledger keep running)", (unsigned long long)gf, (unsigned long long)(fid - 1), gaps);
        }
    }
}
static ledger *led_get(uint64_t fid) {   // frame fid's entry; the frame it held before is checked and the entry cleared
    ledger *l = &g_led[fid % LF];
    if (atomic_load_explicit(&l->fid, memory_order_acquire) == fid) return l;
    pthread_mutex_lock(&g_led_mu);
    const uint64_t old = atomic_load_explicit(&l->fid, RLX);
    if (old != fid) {
        if (old && old < fid) led_check(l, old);
        if (old > fid) { pthread_mutex_unlock(&g_led_mu); return NULL; }   // (a thread 8 frames behind: not logged)
        for (int r = 0; r < LREG; r++) for (int k = 0; k < LW; k++) { atomic_store_explicit(&l->w[r][k], 0, RLX); atomic_store_explicit(&l->g[r][k], 0, RLX); }
        atomic_store_explicit(&l->rn, 0, RLX); atomic_store_explicit(&l->un, 0, RLX);
        atomic_store_explicit(&l->fid, fid, memory_order_release);
    }
    pthread_mutex_unlock(&g_led_mu);
    return l;
}
static int reg_find(uint64_t s0, uint64_t s0n, uint64_t s1, uint64_t s1n) {
    for (int i = 0; i < NREG; i++) {
        const uint64_t a = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!a) return -1;
        if (a == s0 && g_reg[i].s0n == s0n && g_reg[i].s1 == s1 && g_reg[i].s1n == s1n) return i;
    }
    return -1;
}
static void led_write(int gs, const etr_vkn_ncull_in *in, uint32_t slot) {
    const int reg = reg_find(in->s0.addr, in->s0.size, in->s1.addr, in->s1.size);
    if (reg < 0 || reg >= LREG || slot >= 16384) return;
    ledger *l = led_get(led_now());
    if (!l) return;
    const uint32_t old = atomic_fetch_or_explicit(gs ? &l->g[reg][slot >> 5] : &l->w[reg][slot >> 5], 1u << (slot & 31), RLX);
    if (old >> (slot & 31) & 1u) atomic_fetch_add_explicit(&c_l_twice, 1, RLX);   // a record fed by more than one draw this frame (s1 holds room for one full list)
}
void etr_vkn_ncull_gs_fed(const etr_vkn_ncull_in *in) {
    if (g_writer <= 0 || !in || !in->word || !in->s0.addr || !in->s1.addr) return;
    if (reg_find(in->s0.addr, in->s0.size, in->s1.addr, in->s1.size) < 0) {   // [cull4] a pair only culling GSs feed: known too (its binding untouched: whole)
        pthread_mutex_lock(&g_reg_mu);
        int i = 0;
        for (; i < NREG && atomic_load_explicit(&g_reg[i].s0, memory_order_acquire); i++) {}
        if (i < NREG && reg_find(in->s0.addr, in->s0.size, in->s1.addr, in->s1.size) < 0) {
            g_reg[i].s0n = in->s0.size; g_reg[i].s1 = in->s1.addr; g_reg[i].s1n = in->s1.size; atomic_store_explicit(&g_reg[i].whole, 1, RLX);
            atomic_store_explicit(&g_reg[i].s0, in->s0.addr, memory_order_release);
        }
        pthread_mutex_unlock(&g_reg_mu);
    }
    led_write(1, in, in->word & 16383u);
}
// [cull4 28.11] our shading loop's W_DrawInd: its records against the fed pairs, the latch's answer
int etr_vkn_ncull_site(uint64_t ind0, int32_t n) {
    if (g_writer <= 0 || n <= 0) return 0;   // (no kernel: the records are the culling GSs' or fwd_direct's)
    atomic_fetch_add_explicit(&c_site, (uint64_t)n, RLX);
    if (atomic_load_explicit(&g_full, RLX)) { atomic_fetch_add_explicit(&c_full_draws, (uint64_t)n, RLX); return 1; }
    ledger *l = NULL;
    for (int32_t i = 0; i < n; i++) {
        const uint64_t a = ind0 + 20u * (uint64_t)(uint32_t)i;
        if (reg_of(a) >= 0) continue;   // (a fed pair: the indirect draw itself logs the read, ind_read)
        if (!l && !(l = led_get(led_now()))) return 0;
        const uint32_t k = atomic_fetch_add_explicit(&l->un, 1, RLX);
        if (k < ULOG) atomic_store_explicit(&l->ul[k], a, RLX);
    }
    return 0;
}
int etr_vkn_ncull_full_on(void) { return atomic_load_explicit(&g_full, RLX); }
int etr_vkn_ncull_full_at(uint64_t ind) {
    if (!atomic_load_explicit(&g_full, RLX) || reg_of(ind) < 0) return 0;
    atomic_fetch_add_explicit(&c_full_at, 1, RLX);
    return 1;
}
void etr_vkn_ncull_ind_read(uint64_t ib, uint32_t isz, uint64_t ind) {
    if (g_writer <= 0 || !ind) return;
    atomic_fetch_add_explicit(&c_l_ind, 1, RLX);
    for (int i = 0; i < NREG; i++) {
        const uint64_t a = atomic_load_explicit(&g_reg[i].s0, memory_order_acquire);
        if (!a) break;
        if (ind < a || ind + 20 > a + g_reg[i].s0n) continue;
        if (ib != g_reg[i].s1 || isz != 2) {   // our records, read with another index list: the compacted list is u16 at s1
            atomic_fetch_add_explicit(&c_l_other_ib, 1, RLX);
            if (!atomic_exchange_explicit(&g_l_ib_told, 1, RLX))
                LOG(RED "[vkn] ncull ledger [cull3]: an indirect draw reads record slot %llu of s0 %#llx with index buffer %#llx (%u bytes an index), not the compacted "
                    "u16 list s1 %#llx: it draws other indices (counted)", (unsigned long long)((ind - a) / 20), (unsigned long long)a, (unsigned long long)ib, isz,
                    (unsigned long long)g_reg[i].s1);
            return;
        }
        if (i >= LREG || (ind - a) % 20) return;
        ledger *l = led_get(led_now());
        if (!l) return;
        uint32_t first = 0; memcpy(&first, (const void *)(uintptr_t)(ind + 8), 4);
        const uint32_t k = atomic_fetch_add_explicit(&l->rn, 1, RLX);
        if (k < RLOG) atomic_store_explicit(&l->rl[k], (uint64_t)((ind - a) / 20) | (uint64_t)i << 14 | (uint64_t)first << 32, RLX);
        return;
    }
    atomic_fetch_add_explicit(&c_l_other, 1, RLX);
}
// ---- [cull5 28.11] CULL=2: which pre-pass packet fed each record (per registered pair < LREG, per slot), against the surface that draws it
// [cull6 28.11] The phone (fast38b r9): 90 % of the checked shading draws found their record "fed in another frame" while the ledger had
// every read written in its own frame. Cause (the check's, not the picture's): the engine keeps TWO record buffers (0x7882650, the number in
// 0x7882660: frame N uses s0[N & 1] - two registered pairs) and records the pre-pass (context 5) and OPAQUE (7) on different threads at once;
// at CULL=2 a note costs ~2 us (8 ms a frame), so OPAQUE's draws are mostly RECORDED before the pre-pass draw that feeds the same record -
// the slot's last feed then is frame N-2's (the other buffer had N-1). On the GPU both are in one vkQueueSubmit, 5 before 7: the kernel runs
// first, the record is this frame's. The check now pairs a read recorded before its feed with the feed that follows it in the same frame
// (resolved at that note), a read after its feed as before; only a read no feed of its own frame meets is "fed in another frame".
typedef struct {
    uint64_t fid, ib, vb, vbn; uint32_t count, isz;                          // the last feed (frame, its list, its position stream)
    uint64_t rfid, rib, rvb[8]; uint32_t rcount, rssz, rnvb;                 // [cull6] a read recorded before its frame's feed (pending; rfid 0 = none)
} srcrec;
static srcrec *g_src;   // LREG x 16384, made at the first CULL=2 note
static pthread_mutex_t g_src_mu[64];   // (striped by slot: the note's and the shading's threads)
static _Atomic int g_src_mu_ok;
static _Atomic uint64_t c_s_chk, c_s_addr, c_s_content, c_s_other, c_s_vb_yes, c_s_vb_no, c_s_nosrc, c_s_old, c_s_unread, c_s_tick, c_s_later, c_s_twice;
static _Atomic uint32_t g_s_told;
int etr_vkn_pool_known(const void *cpu, uint64_t n) __attribute__((weak));
static pthread_mutex_t *src_mu(uint32_t slot) {
    if (!atomic_load_explicit(&g_src_mu_ok, memory_order_acquire)) {
        pthread_mutex_lock(&g_reg_mu);
        if (!atomic_load_explicit(&g_src_mu_ok, RLX)) { for (int i = 0; i < 64; i++) pthread_mutex_init(&g_src_mu[i], NULL); atomic_store_explicit(&g_src_mu_ok, 1, memory_order_release); }
        pthread_mutex_unlock(&g_reg_mu);
    }
    return &g_src_mu[slot & 63];
}
// the surface (its list ib / count / NVN index size ssz, its vertex ranges vb: nvb x {address, bytes}) against the feed of its record
static void src_cmp(const srcrec *s, uint32_t slot, uint64_t s0, uint64_t ib, uint32_t count, uint32_t ssz, const uint64_t *vb, int nvb) {
    int same = 0, how = 0;
    if (s->ib == ib && s->count == count) { same = 1; how = 1; }
    else if (s->count == count && count && ib && s->ib && s->isz &&
             (!etr_vkn_pool_known || (etr_vkn_pool_known((const void *)(uintptr_t)ib, (uint64_t)count * ssz) && etr_vkn_pool_known((const void *)(uintptr_t)s->ib, (uint64_t)count * s->isz)))) {
        same = etr_vkn_ncull_same_list((const void *)(uintptr_t)s->ib, s->isz, (const void *)(uintptr_t)ib, ssz, count < (3u << 16) ? count : (3u << 16));
        how = 2;
    } else if (s->count == count && count) { atomic_fetch_add_explicit(&c_s_unread, 1, RLX); how = 3; }
    if (same) atomic_fetch_add_explicit(how == 1 ? &c_s_addr : &c_s_content, 1, RLX);
    else if (how != 3) {
        atomic_fetch_add_explicit(&c_s_other, 1, RLX);
        if (atomic_fetch_add_explicit(&g_s_told, 1, RLX) < 6)
            LOG(RED "[vkn] ncull surfaces [cull5]: record slot %u of s0 %#llx is drawn by a surface whose own list is %#llx (%u indices, %u bytes each), but the "
                "pre-pass packet that fed it read %#llx (%u indices, %u bytes each): the kernel's indices of ANOTHER surface are drawn with this surface's vertices",
                slot, (unsigned long long)s0, (unsigned long long)ib, count, ssz, (unsigned long long)s->ib, s->count, s->isz);
    }
    int vb_in = 0;
    for (int k = 0; k < nvb; k++) { const uint64_t a = vb[2 * k], n = vb[2 * k + 1]; if (s->vb >= a && s->vb < a + (n ? n : 1)) { vb_in = 1; break; } }
    atomic_fetch_add_explicit(vb_in ? &c_s_vb_yes : &c_s_vb_no, 1, RLX);
}
static void src_note(const etr_vkn_ncull_in *in, uint32_t slot) {
    if (g_mode != 2 || slot >= 16384) return;
    const int reg = reg_find(in->s0.addr, in->s0.size, in->s1.addr, in->s1.size);
    if (reg < 0 || reg >= LREG) return;
    if (!g_src) {
        pthread_mutex_lock(&g_reg_mu);
        if (!g_src) g_src = calloc((size_t)LREG * 16384, sizeof *g_src);
        pthread_mutex_unlock(&g_reg_mu);
        if (!g_src) return;
    }
    pthread_mutex_t *mu = src_mu(slot);
    pthread_mutex_lock(mu);
    srcrec *s = &g_src[(size_t)reg * 16384 + slot];
    const uint64_t now = led_now();
    s->ib = in->ib; s->isz = in->isz; s->count = in->count; s->vb = in->vb.addr; s->vbn = in->vb.size; s->fid = now;
    if (s->rfid) {   // [cull6] a read recorded before this feed: its own frame's (this or the previous present) is checked now, an older one was fed elsewhere
        if (s->rfid == now || s->rfid + 1 == now) { atomic_fetch_add_explicit(&c_s_later, 1, RLX); src_cmp(s, slot, in->s0.addr, s->rib, s->rcount, s->rssz, s->rvb, (int)s->rnvb); }
        else atomic_fetch_add_explicit(&c_s_old, 1, RLX);
        s->rfid = 0;
    }
    pthread_mutex_unlock(mu);
}
static void src_age(void) {   // [cull6] pending reads whose frame passed without a feed: fed in another frame (census / host tests)
    if (!g_src) return;
    const uint64_t now = led_now();
    for (uint32_t slot = 0; slot < 16384; slot++) {
        pthread_mutex_t *mu = src_mu(slot);
        pthread_mutex_lock(mu);
        for (int reg = 0; reg < LREG; reg++) { srcrec *s = &g_src[(size_t)reg * 16384 + slot]; if (s->rfid && s->rfid + 1 < now) { atomic_fetch_add_explicit(s->fid ? &c_s_old : &c_s_nosrc, 1, RLX); s->rfid = 0; } }
        pthread_mutex_unlock(mu);
    }
}
int etr_vkn_ncull_same_list(const void *pib, uint32_t pisz, const void *sib, uint32_t sisz, uint32_t n) {
    const uint8_t *p = (const uint8_t *)pib, *q = (const uint8_t *)sib;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = 0, b = 0;
        memcpy(&a, p + (size_t)i * pisz, pisz); memcpy(&b, q + (size_t)i * sisz, sisz);
        if ((a & 0xffffu) != (b & 0xffffu)) return 0;
    }
    return 1;
}
void etr_vkn_ncull_surf(uint64_t ind, uint64_t ib, uint32_t count, int nvn_itype, const uint8_t *vb16, int nvb) {
    if (g_mode != 2 || g_writer <= 0 || !ind) return;
    if (atomic_fetch_add_explicit(&c_s_tick, 1, RLX) % (uint64_t)(g_every > 0 ? g_every : 1)) return;
    const int reg = reg_of(ind);
    if (reg < 0) return;   // (not a record of a fed pair: the ledger counts those)
    const uint64_t s0 = atomic_load_explicit(&g_reg[reg].s0, memory_order_acquire);
    if (reg >= LREG || (ind - s0) % 20) return;
    atomic_fetch_add_explicit(&c_s_chk, 1, RLX);
    const uint32_t slot = (uint32_t)((ind - s0) / 20);
    if (!g_src || slot >= 16384) { atomic_fetch_add_explicit(&c_s_nosrc, 1, RLX); return; }
    const uint32_t ssz = nvn_itype == 2 ? 4u : nvn_itype == 0 ? 1u : 2u;
    uint64_t vb[8] = {0}; const int nv = nvb < 0 || !vb16 ? 0 : nvb > 4 ? 4 : nvb;
    for (int k = 0; k < nv; k++) { memcpy(&vb[2 * k], vb16 + 16 * k, 8); memcpy(&vb[2 * k + 1], vb16 + 16 * k + 8, 8); }
    pthread_mutex_t *mu = src_mu(slot);
    pthread_mutex_lock(mu);
    srcrec *s = &g_src[(size_t)reg * 16384 + slot];
    const uint64_t fid = s->fid, now = led_now();
    if (fid && (fid == now || fid + 1 == now)) src_cmp(s, slot, s0, ib, count, ssz, vb, nv);   // fed before this read, in its frame
    else {   // [cull6] not fed yet this frame (OPAQUE recorded ahead of the pre-pass): the feed that follows is its own, checked at that note
        if (s->rfid) atomic_fetch_add_explicit(s->rfid + 1 >= now ? &c_s_twice : fid ? &c_s_old : &c_s_nosrc, 1, RLX);   // (an earlier read still pending)
        s->rfid = now; s->rib = ib; s->rcount = count; s->rssz = ssz; s->rnvb = (uint32_t)nv; memcpy(s->rvb, vb, sizeof vb);
    }
    pthread_mutex_unlock(mu);
}
void etr_vkn_ncull_ledger_flush(void) {   // host tests: every logged frame checked now
    if (g_mode == 2) src_age();   // [cull6]
    pthread_mutex_lock(&g_led_mu);
    uint64_t f[LF]; for (int i = 0; i < LF; i++) f[i] = atomic_load_explicit(&g_led[i].fid, RLX);
    for (int k = 0; k < LF; k++) {   // oldest first (the skew test looks at the neighbours)
        int b = -1; for (int i = 0; i < LF; i++) if (f[i] && (b < 0 || f[i] < f[b])) b = i;
        if (b < 0) break;
        led_check(&g_led[b], f[b]); f[b] = 0;
    }
    for (int i = 0; i < LF; i++) { atomic_store_explicit(&g_led[i].fid, 0, RLX); atomic_store_explicit(&g_led[i].rn, 0, RLX); }
    pthread_mutex_unlock(&g_led_mu);
}

// ---- the note
static void lost(int why, const etr_vkn_ncull_in *in, uint32_t slot) {
    atomic_fetch_add_explicit(&c_lost[why], 1, RLX);
    static const char *const k_why[ETR_NC_L_N] = {"the record has no device address", "the run of s1 has no device address", "the index list cannot be read", "no room for the batch"};
    if (!atomic_exchange_explicit(&c_lost_told[why], 1, RLX))
        LOG(RED "[vkn] ncull [3.15б]: a pre-pass packet is LOST (%s): slot %u, s0 %#llx+%llu, s1 %#llx+%llu, %u indices - the shading pass draws nothing for it this frame (counted)",
            k_why[why], slot, (unsigned long long)in->s0.addr, (unsigned long long)in->s0.size, (unsigned long long)in->s1.addr, (unsigned long long)in->s1.size, in->count);
}
void etr_vkn_shc_gpu_wrote(uint64_t addr, uint64_t n) __attribute__((weak));   // [4.6 27.11] hle_etr_vkn_shcache.c: game memory the GPU writes
void etr_vkn_shc_gpu_wrote_k(uint64_t addr, uint64_t n, int kind) __attribute__((weak));   // [Р10 3.12] + who (5 = our cull)
static void vsk_count(uint64_t key);
static _Atomic uint32_t g_fmt_told[4];
static void note_fmt(uint32_t nvn) {   // [3.15б finish] a position format the kernel does not fetch: named once (up to four)
    for (int i = 0; i < 4; i++) {
        uint32_t z = 0;
        if (atomic_load_explicit(&g_fmt_told[i], RLX) == nvn + 1) return;
        if (atomic_compare_exchange_strong(&g_fmt_told[i], &z, nvn + 1)) { LOG(RED "[vkn] ncull [3.15б]: position format NVN %#x (Vulkan %d) is not fetched by the kernel: its packets are identity (counted)", nvn, (int)vkn_pso_vk_vertex_format(nvn)); return; }
    }
}
// ---- [cull7 28.11] DM_VK_NATIVE_CULL=2: the s1 window check (records are intact - cull6 CHANGED 0 - yet CULL=1/2 shows white)
// A sampled slot (slot % DM_VK_NATIVE_CULL_S1EVERY, default 64: the same slots on both sides) gets three snapshots:
//  K - at the kernel's flush (right after the dispatch, the pre-pass context): the record, the s1 window from 2 x (firstIndex & ~1) (S1W
//      indices) and the pre-pass list's first S1W indices as the GPU reads them (its pool piece); on the CPU at the note: the pre-pass list
//      (triangle keys, the first indices raw). Kept in a global ring of KN entries (own memory: the shading side pairs with it later).
//  S - at the shading draw of that record (draw_body, after the index buffer is resolved): the device address its index binding reads at
//      the window; right after its pass the GPU copies the record and the window (the memory at s1 + 2 x (firstIndex & ~1)).
// When the shading part is reused (its GPU work done), S is paired with the K of the same record and frame (+-1: OPAQUE is recorded ahead
// of the pre-pass) and compared: record words, the binding (drawn address = the kernel's), the window (changed between kernel and shading),
// the drawn triangles against the pre-pass list (a triangle the pre-pass did not draw = other vertices = EQUAL fails), count past the list.
// Census "ncull s1 check/10s [cull7]".
enum { S1W = 2048, KN = 1024, KE = 32 + 2 * S1W + 4 * S1W };
typedef struct { uint64_t rec, gen, frame, kdev, mdev; uint32_t slot, first, nidx, isz, pn, wn, multi, self; uint64_t *keys; uint32_t nkeys; uint16_t *raw; uint32_t nraw; } kent;
static kent g_ke[KN]; static uint64_t g_kgen; static pthread_mutex_t g_k_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *cpu; uint64_t dev; int st; } g_kr;   // st: 0 not made, 1 ok, -1 failed
static _Atomic uint64_t c_k_taken, c_k_lost, c_k_kelse, c_k_fk, c_k_fk_d, c_k_pg, c_k_self, c_k_undone;
static _Atomic uint64_t c_w_seen, c_w_nowin, c_w_pair, c_w_nok, c_w_undone, c_w_recdiff, c_w_bound, c_w_changed, c_w_chg_ix, c_w_fs, c_w_fs_t, c_w_over, c_w_cut, c_w_exact, c_w_perm, c_w_ok;
static _Atomic uint32_t g_w_told;
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags sa, VkPipelineStageFlags dst, VkAccessFlags da);
static int key_cmp(const void *a, const void *b);
static uint64_t tkey(const uint16_t *w) { return (uint64_t)w[0] | (uint64_t)w[1] << 16 | (uint64_t)w[2] << 32; }
static int key_in(const uint64_t *k, uint32_t n, uint64_t x) { return n && bsearch(&x, k, n, 8, key_cmp) != NULL; }
static void kq_drop(nctx *c) { for (uint32_t i = 0; i < c->nkq; i++) { free(c->kq[i].keys); free(c->kq[i].raw); } if (c->nkq) atomic_fetch_add_explicit(&c_k_lost, c->nkq, RLX); c->nkq = 0; }
// the note (mode 2, a sampled slot): kdev = the device address the kernel's run of this record starts from (p.s1 + 2 x (first & ~1))
static void kq_add(nctx *c, const etr_vkn_ncull_in *in, uint64_t rec, uint32_t slot, uint32_t first, uint64_t kdev) {
    const uint32_t n = in->count / 3 * 3, isz = in->isz;
    if (!n || n > (3u << 20)) return;
    kq *k = NULL;
    for (uint32_t i = 0; i < c->nkq; i++) if (c->kq[i].rec == rec) { k = &c->kq[i]; break; }
    const uint8_t *src = (const uint8_t *)(uintptr_t)in->ib;
    if (k) {   // another draw of the batch fed the record too: its triangles join the set
        uint64_t *nk = realloc(k->keys, (size_t)(k->nkeys + n / 3) * 8); if (!nk) return;
        k->keys = nk;
        for (uint32_t t = 0; t < n / 3; t++) { uint16_t w[3]; for (int j = 0; j < 3; j++) w[j] = (uint16_t)ix_get(src, isz, 3 * t + (uint32_t)j); k->keys[k->nkeys++] = tkey(w); }
        qsort(k->keys, k->nkeys, 8, key_cmp); k->nidx += n; k->multi = 1;
        return;
    }
    if (grow((void **)&c->kq, &c->cap_kq, c->nkq + 1, sizeof(kq))) return;
    k = &c->kq[c->nkq]; memset(k, 0, sizeof *k);
    k->rec = rec; k->frame = led_now(); k->slot = slot; k->first = first; k->kdev = kdev; k->nidx = n; k->isz = isz;
    VkBuffer b = VK_NULL_HANDLE; uint64_t o = 0, l = 0;
    if (etr_vkn_pool_piece((const void *)(uintptr_t)rec, 20, &b, &o, &l) < 0 || l < 20) return;
    k->rb = b; k->ro = o;
    const uint64_t at = (uint64_t)(first & ~1u) * 2;
    if (at >= in->s1.size) return;
    const uint64_t want = in->s1.size - at < 2ull * S1W ? in->s1.size - at : 2ull * S1W;
    b = VK_NULL_HANDLE; o = l = 0;
    if (etr_vkn_pool_piece((const void *)(uintptr_t)(in->s1.addr + at), want, &b, &o, &l) < 0 || l < 4) return;
    k->sb = b; k->so = o; k->sl = (l < want ? l : want) & ~1ull;
    const uint32_t pn = n < S1W ? n : S1W;
    b = VK_NULL_HANDLE; o = l = 0;
    if (etr_vkn_pool_piece(src, (uint64_t)pn * isz, &b, &o, &l) >= 0 && l >= (uint64_t)pn * isz) { k->pb = b; k->po = o; k->pn = pn; }
    k->keys = malloc((size_t)(n / 3) * 8); k->raw = malloc((size_t)pn * 2);
    if (!k->keys || !k->raw) { free(k->keys); free(k->raw); return; }
    for (uint32_t t = 0; t < n / 3; t++) { uint16_t w[3]; for (int j = 0; j < 3; j++) w[j] = (uint16_t)ix_get(src, isz, 3 * t + (uint32_t)j); k->keys[t] = tkey(w); }
    k->nkeys = n / 3; qsort(k->keys, k->nkeys, 8, key_cmp);
    for (uint32_t i = 0; i < pn; i++) k->raw[i] = (uint16_t)ix_get(src, isz, i);
    k->nraw = pn;
    c->nkq++;
}
static const uint32_t *k_rec(const kent *e) { return (const uint32_t *)(g_kr.cpu + (size_t)(e - g_ke) * KE); }
static const uint16_t *k_win(const kent *e) { return (const uint16_t *)(g_kr.cpu + (size_t)(e - g_ke) * KE + 32); }
static const uint8_t *k_pre(const kent *e) { return g_kr.cpu + (size_t)(e - g_ke) * KE + 32 + 2 * S1W; }
static void k_self(kent *e) {   // (under g_k_mu, the GPU done) the kernel's side alone
    e->self = 1; atomic_fetch_add_explicit(&c_k_self, 1, RLX);
    const uint32_t *r = k_rec(e);
    if (r[0] == 0xffffffffu && r[2] == 0xffffffffu) { atomic_fetch_add_explicit(&c_k_undone, 1, RLX); return; }
    if (e->kdev != e->mdev) atomic_fetch_add_explicit(&c_k_kelse, 1, RLX);
    const uint32_t lo = e->first & 1u, cnt = r[0];
    uint32_t n = e->wn > lo ? e->wn - lo : 0; if (cnt < n) n = cnt; n -= n % 3;
    const uint16_t *w = k_win(e); uint32_t fk = 0, f1 = 0;
    for (uint32_t t = 0; t < n / 3; t++) if (!key_in(e->keys, e->nkeys, tkey(w + lo + 3 * t))) { if (!fk) f1 = t; fk++; }
    if (fk) {
        atomic_fetch_add_explicit(&c_k_fk_d, 1, RLX); atomic_fetch_add_explicit(&c_k_fk, fk, RLX);
        if (atomic_fetch_add_explicit(&g_w_told, 1, RLX) < 8)
            LOG(RED "[vkn] ncull s1 check [cull7]: record %#llx (slot %u, firstIndex %u, count %u): right after the kernel %u of its triangles are NOT triangles of the "
                "pre-pass list that fed it (first: #%u = %u %u %u) - the kernel's window holds other indices", (unsigned long long)e->rec, e->slot, e->first, cnt, fk, f1,
                w[lo + 3 * f1], w[lo + 3 * f1 + 1], w[lo + 3 * f1 + 2]);
    }
    const uint8_t *pg = k_pre(e); const uint32_t m = e->pn < e->nraw ? e->pn : e->nraw;
    for (uint32_t i = 0; i < m; i++) if ((uint16_t)ix_get(pg, e->isz, i) != e->raw[i]) { atomic_fetch_add_explicit(&c_k_pg, 1, RLX); break; }
}
static void k_free(kent *e) { if (e->gen && !e->self) k_self(e); free(e->keys); free(e->raw); memset(e, 0, sizeof *e); }
// the flush, right after the kernel's barrier: the K copies of this batch's sampled records
static void k_flush(nctx *c, VkCommandBuffer cb) {
    pthread_mutex_lock(&g_k_mu);
    if (!g_kr.st) g_kr.st = buf_make((uint64_t)KN * KE, &g_kr.buf, &g_kr.mem, &g_kr.cpu, &g_kr.dev) ? -1 : 1;
    if (g_kr.st < 0) { pthread_mutex_unlock(&g_k_mu); kq_drop(c); return; }
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    for (uint32_t i = 0; i < c->nkq; i++) {
        kq *k = &c->kq[i];
        if (!k->rb || !k->sb || !k->keys) { free(k->keys); free(k->raw); atomic_fetch_add_explicit(&c_k_lost, 1, RLX); continue; }
        const uint32_t idx = (uint32_t)(g_kgen % KN); kent *e = &g_ke[idx];
        k_free(e);
        e->rec = k->rec; e->gen = ++g_kgen; e->frame = k->frame; e->kdev = k->kdev; e->mdev = dev_of(k->sb) + k->so; e->slot = k->slot; e->first = k->first;
        e->nidx = k->nidx; e->isz = k->isz; e->pn = k->pn; e->wn = (uint32_t)(k->sl / 2); e->multi = k->multi;
        e->keys = k->keys; e->nkeys = k->nkeys; e->raw = k->raw; e->nraw = k->nraw;
        const uint64_t base = (uint64_t)idx * KE;
        memset(g_kr.cpu + base, 0xff, KE);   // (a copy the GPU has not made reads as all ones)
        const VkBufferCopy r0 = {k->ro, base, 20}, r1 = {k->so, base + 32, k->sl}, r2 = {k->po, base + 32 + 2 * S1W, (uint64_t)k->pn * k->isz};
        vkCmdCopyBuffer(cb, k->rb, g_kr.buf, 1, &r0);
        if (k->sl) vkCmdCopyBuffer(cb, k->sb, g_kr.buf, 1, &r1);
        if (k->pn) vkCmdCopyBuffer(cb, k->pb, g_kr.buf, 1, &r2);
        atomic_fetch_add_explicit(&c_k_taken, 1, RLX);
    }
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    pthread_mutex_unlock(&g_k_mu);
    c->nkq = 0;   // (the keys belong to the ring now)
}
// the shading side (its part's GPU work done): q against the K of its record and frame
static void w_check(const sprb *q) {
    if (!q->win || !q->snap) { atomic_fetch_add_explicit(&c_w_nowin, 1, RLX); return; }
    pthread_mutex_lock(&g_k_mu);
    kent *e = NULL; int64_t bd = 3;
    for (int i = 0; i < KN; i++) {
        kent *x = &g_ke[i];
        if (!x->gen || x->rec != q->ind) continue;
        const int64_t d = (int64_t)(x->frame - q->frame), ad = d < 0 ? -d : d;
        if (ad <= 1 && (ad < bd || (ad == bd && e && x->frame > e->frame))) { e = x; bd = ad; }
    }
    if (!e) { pthread_mutex_unlock(&g_k_mu); atomic_fetch_add_explicit(&c_w_nok, 1, RLX); return; }
    if (!e->self) k_self(e);
    const uint32_t *kr = k_rec(e), *sr = q->snap;
    if ((kr[0] == 0xffffffffu && kr[2] == 0xffffffffu) || (sr[0] == 0xffffffffu && sr[2] == 0xffffffffu)) { pthread_mutex_unlock(&g_k_mu); atomic_fetch_add_explicit(&c_w_undone, 1, RLX); return; }
    atomic_fetch_add_explicit(&c_w_pair, 1, RLX);
    int bad = 0;
    if (kr[0] != sr[0] || kr[2] != sr[2]) {
        atomic_fetch_add_explicit(&c_w_recdiff, 1, RLX);
        if (atomic_fetch_add_explicit(&g_w_told, 1, RLX) < 8)
            LOG(RED "[vkn] ncull s1 check [cull7]: record %#llx (slot %u): {%u, %u, %u} right after the kernel, {%u, %u, %u} after the shading pass (frames %llu / %llu)",
                (unsigned long long)q->ind, q->slot, kr[0], kr[1], kr[2], sr[0], sr[1], sr[2], (unsigned long long)e->frame, (unsigned long long)q->frame);
        pthread_mutex_unlock(&g_k_mu); return;
    }
    if (q->bdev != e->kdev) {
        bad = 1; atomic_fetch_add_explicit(&c_w_bound, 1, RLX);
        if (atomic_fetch_add_explicit(&g_w_told, 1, RLX) < 8)
            LOG(RED "[vkn] ncull s1 check [cull7]: record %#llx (slot %u, firstIndex %u): the shading draw's index binding reads the window at device address %#llx, the kernel "
                "wrote it at %#llx (the memory at s1 + 2 x firstIndex: %#llx) - the draw reads another piece", (unsigned long long)q->ind, q->slot, sr[2],
                (unsigned long long)q->bdev, (unsigned long long)e->kdev, (unsigned long long)q->mdev);
    }
    const uint32_t lo = sr[2] & 1u, cnt = sr[0], wn = e->wn < q->wn ? e->wn : q->wn;
    uint32_t n = cnt;
    if (lo + n > wn) { atomic_fetch_add_explicit(&c_w_cut, 1, RLX); n = wn > lo ? wn - lo : 0; n -= n % 3; }
    const uint16_t *kw = k_win(e) + lo, *sw = q->win + lo;
    uint32_t nd = 0, d1 = 0;
    for (uint32_t i = 0; i < n; i++) if (kw[i] != sw[i]) { if (!nd) d1 = i; nd++; }
    if (nd) {
        bad = 1; atomic_fetch_add_explicit(&c_w_changed, 1, RLX); atomic_fetch_add_explicit(&c_w_chg_ix, nd, RLX);
        if (atomic_fetch_add_explicit(&g_w_told, 1, RLX) < 8)
            LOG(RED "[vkn] ncull s1 check [cull7]: record %#llx (slot %u, firstIndex %u, count %u): s1 CHANGED between the kernel and the end of the shading pass - %u of %u "
                "indices differ (first: #%u, %u after the kernel, %u after the shading)", (unsigned long long)q->ind, q->slot, sr[2], cnt, nd, n, d1, kw[d1], sw[d1]);
    }
    uint32_t fs = 0, f1 = 0;
    for (uint32_t t = 0; t < n / 3; t++) if (!key_in(e->keys, e->nkeys, tkey(sw + 3 * t))) { if (!fs) f1 = t; fs++; }
    if (fs) {
        bad = 1; atomic_fetch_add_explicit(&c_w_fs, 1, RLX); atomic_fetch_add_explicit(&c_w_fs_t, fs, RLX);
        if (atomic_fetch_add_explicit(&g_w_told, 1, RLX) < 8)
            LOG(RED "[vkn] ncull s1 check [cull7]: record %#llx (slot %u, firstIndex %u, count %u): the shading draw reads %u triangle(s) the pre-pass did NOT draw (first: #%u = "
                "%u %u %u; the pre-pass list %u indices) - other vertices, other depth: EQUAL fails", (unsigned long long)q->ind, q->slot, sr[2], cnt, fs, f1, sw[3 * f1],
                sw[3 * f1 + 1], sw[3 * f1 + 2], e->nidx);
    }
    if (cnt > e->nidx) { bad = 1; atomic_fetch_add_explicit(&c_w_over, 1, RLX); }
    if (cnt == e->nidx && !e->multi && n) {   // every triangle kept: the list itself, perhaps in another order (the subgroups' runs)
        const uint32_t m = n < e->nraw ? n : e->nraw;
        atomic_fetch_add_explicit(memcmp(sw, e->raw, (size_t)m * 2) ? &c_w_perm : &c_w_exact, 1, RLX);
    }
    if (!bad) atomic_fetch_add_explicit(&c_w_ok, 1, RLX);
    pthread_mutex_unlock(&g_k_mu);
}
static void s1_census(void) {
    const uint64_t kf = atomic_load(&c_k_fk_d), ke = atomic_load(&c_k_kelse), b = atomic_load(&c_w_bound), ch = atomic_load(&c_w_changed), fs = atomic_load(&c_w_fs),
                   ov = atomic_load(&c_w_over), rd = atomic_load(&c_w_recdiff);
    LOG("%s[vkn] ncull s1 check/10s [cull7]: since start (slots 1 in %d, windows of %d indices) kernel snapshots %llu (lost %llu, copy not done %llu): kernel writes elsewhere than "
        "s1's piece %llu, kernel's triangles NOT of the pre-pass list %llu (in %llu records), pre-pass list on the GPU not as at the note %llu; shading draws sampled %llu, paired %llu "
        "(no kernel snapshot %llu, window not copied %llu, copy not done %llu): record differs %llu, BOUND ELSEWHERE %llu, s1 CHANGED between kernel and shading %llu (%llu "
        "indices), drawn triangles NOT of the pre-pass list %llu (%llu triangles), count past the pre-pass list %llu, window cut %llu; all kept: the list in order %llu, in "
        "another order %llu; clean %llu", kf || ke || b || ch || fs || ov || rd ? RED : "", g_s1every, S1W, (unsigned long long)atomic_load(&c_k_taken),
        (unsigned long long)atomic_load(&c_k_lost), (unsigned long long)atomic_load(&c_k_undone), (unsigned long long)ke, (unsigned long long)atomic_load(&c_k_fk),
        (unsigned long long)kf, (unsigned long long)atomic_load(&c_k_pg), (unsigned long long)atomic_load(&c_w_seen), (unsigned long long)atomic_load(&c_w_pair),
        (unsigned long long)atomic_load(&c_w_nok), (unsigned long long)atomic_load(&c_w_nowin), (unsigned long long)atomic_load(&c_w_undone), (unsigned long long)rd,
        (unsigned long long)b, (unsigned long long)ch, (unsigned long long)atomic_load(&c_w_chg_ix), (unsigned long long)fs, (unsigned long long)atomic_load(&c_w_fs_t),
        (unsigned long long)ov, (unsigned long long)atomic_load(&c_w_cut), (unsigned long long)atomic_load(&c_w_exact), (unsigned long long)atomic_load(&c_w_perm),
        (unsigned long long)atomic_load(&c_w_ok));
}
void etr_vkn_ncull_note(int ctx, VkCommandBuffer cb, uint64_t serial, const etr_vkn_ncull_in *in0) {
    if (g_writer <= 0 || !in0) return;
    if (ctx < 0 || ctx >= CTXN) { atomic_fetch_add_explicit(&c_ctx_out, 1, RLX); return; }   // [cull3 28.11] (counted: its record would stay unwritten)
    const etr_vkn_ncull_in *in = in0;
    const uint64_t t0 = nc_now();
    nctx *c = &g_c[ctx];
    if (c->cb != cb || c->serial != serial) new_recording(c, cb, serial);
    if (!in->word) { atomic_fetch_add_explicit(&c_skip0, 1, RLX); return; }   // the GS passes the triangles through, appends nothing
    // [cull3 28.11] a strip / fan: the GS saw its assembled triangles and appended them - here the list is assembled on the CPU (a copied
    // index list) and goes as an identity packet: the record gets its full count, as the shading pass expects (was: left unwritten = white)
    etr_vkn_ncull_in asm_in; static __thread uint8_t *t_asm; static __thread uint32_t t_asm_cap;
    if (in->not_list && (in->prim == 5 || in->prim == 6) && in->count >= 3 && (in->isz == 1 || in->isz == 2 || in->isz == 4) && in->ib && in->count <= (1u << 22)) {
        const uint32_t need = in->count * 3 * in->isz;
        if (need > t_asm_cap) { uint8_t *nb = realloc(t_asm, need); if (nb) { t_asm = nb; t_asm_cap = need; } }
        const uint32_t na = need <= t_asm_cap ? etr_vkn_ncull_assemble(in->prim, (int)in->restart, in->rindex, (const void *)(uintptr_t)in->ib, in->isz, in->count, t_asm) : 0;
        asm_in = *in; asm_in.not_list = 0; asm_in.ib = (uint64_t)(uintptr_t)t_asm; asm_in.count = na; asm_in.vs_key = 0; asm_in.vs_kind1 = 0;   // (vs_key 0: identity, the list is copied)
        in = &asm_in;
        atomic_fetch_add_explicit(&c_asm, 1, RLX); atomic_fetch_add_explicit(&c_asm_tris, na / 3, RLX);
    }
    const uint32_t slot = in->word & 16383u, tris = in->count / 3;
    if (in->not_list) {   // [3.15б fix 27.11] points / lines: no triangles for the GS (the record stays unwritten), counted, red
        atomic_fetch_add_explicit(&c_topo, 1, RLX);
        if (!atomic_exchange_explicit(&g_topo_told, 1, RLX)) LOG(RED "[vkn] ncull [3.15б]: a pre-pass draw of slot %u is not a triangle list: not culled, its record stays unwritten (counted)", slot);
        return;
    }
    if (!tris || !in->s0.addr || !in->s1.addr || (uint64_t)slot * 20 + 20 > in->s0.size || (in->isz != 1 && in->isz != 2 && in->isz != 4)) { atomic_fetch_add_explicit(&c_skip0, 1, RLX); return; }
    HI(c, H_NOTED, 1); HI(c, H_TRIS, tris);
    { const int b = tris < 64 ? 0 : tris < 256 ? 1 : tris < 1024 ? 2 : tris < 4096 ? 3 : 4; HI(c, H_B0 + b, 1); HI(c, H_BT0 + b, tris); }   // [cullperf] sizes
    if (etr_vkn_shc_gpu_wrote) {   // [4.6] the kernel writes the records and s1: the shadow cache never trusts them ([3.15б finish] whole ranges, once a recording)
        if (c->shc_s0 != in->s0.addr) { if (etr_vkn_shc_gpu_wrote_k) etr_vkn_shc_gpu_wrote_k(in->s0.addr, in->s0.size, 5); else etr_vkn_shc_gpu_wrote(in->s0.addr, in->s0.size); c->shc_s0 = in->s0.addr; }
        if (c->shc_s1 != in->s1.addr) { if (etr_vkn_shc_gpu_wrote_k) etr_vkn_shc_gpu_wrote_k(in->s1.addr, in->s1.size, 5); else etr_vkn_shc_gpu_wrote(in->s1.addr, in->s1.size); c->shc_s1 = in->s1.addr; }
    }
    etr_vkn_ncull_packet p; memset(&p, 0, sizeof p);
    p.tri_count = tris; p.cull_word = in->word; p.flags = in->isz == 4 ? 2u : in->isz == 2 ? 1u : 0u;   // [3.15б fix 27.11] 0 = u8 (the draw's own size, no longer read as u16)
    // the record and the run of s1 (the game's words: indexCount as the CPU sees it now - the game resets it; firstIndex)
    const uint64_t rec = in->s0.addr + (uint64_t)slot * 20;
    uint32_t rw[3]; memcpy(rw, (const void *)(uintptr_t)rec, 12);
    if (rw[0]) atomic_fetch_add_explicit(&c_rec_nz, 1, RLX);
    if (rw[1] != 1) atomic_fetch_add_explicit(&c_rec_odd, 1, RLX);
    { uint32_t w34[2]; memcpy(w34, (const void *)(uintptr_t)(rec + 12), 8); if (w34[0]) atomic_fetch_add_explicit(&c_rec_bv, 1, RLX); if (w34[1]) atomic_fetch_add_explicit(&c_rec_bi, 1, RLX); }   // [cull3]
    if (!(p.rec = dev_piece_c(c, rec, 20, NULL))) { lost(ETR_NC_L_REC, in, slot); return; }
    if (c->rs || (c->rs = calloc(RSN, sizeof *c->rs))) {   // [3.15б fix 27.11] census: a record fed by more than one draw of this recording (the case that lost its runs)
        uint32_t h = (uint32_t)((rec >> 2) * 0x9e3779b97f4a7c15ull >> 51) & (RSN - 1);
        for (int k = 0; k < 16; k++, h = (h + 1) & (RSN - 1)) {
            if (c->rs[h].serial != serial + 1) { c->rs[h].rec = rec; c->rs[h].serial = serial + 1; break; }
            if (c->rs[h].rec == rec) { atomic_fetch_add_explicit(&c_multi, 1, RLX); break; }
        }
    }
    // [3.15б fix 27.11] s1 as the shading draw reads it. RB_DrawElementsIndirect_A binds the index buffer at s1 and the record's firstIndex counts
    // from there; the kernel's runs of one record start at firstIndex and go on contiguously (every packet of the record after the earlier ones'
    // kept indices). Before, the piece was looked up at the run start for THIS packet's size only: the second packet of a record found
    // s1_slots too small, its indices were counted in the record but never stored - the shading pass drew stale / zero indices there (the
    // phone's white holes: whole objects of several pre-pass draws). Now: the record's view (s1_view: the piece from the record's start as far
    // as it is contiguous, = what etr_vkn_ncull_draw_ib binds for the draw), s1_slots to its end. A record whose view cannot be bound
    // (its piece offset below 2 x firstIndex) is lost (counted, red), so the draw finds count 0 rather than other memory.
    if (c->s1_addr != in->s1.addr || c->s1_size != in->s1.size) {
        c->s1_addr = in->s1.addr; c->s1_size = in->s1.size; c->s1_dev = dev_run(in->s1.addr, in->s1.size, &c->s1_len);
        reg_note(in, c->s1_dev && c->s1_len == in->s1.size);
        if (c->s1_dev && c->s1_len < in->s1.size) atomic_fetch_add_explicit(&c_s1_short, 1, RLX);   // (records past the base piece: views of their own)
    }
    const uint64_t at = (uint64_t)(rw[2] & ~1u) * 2;
    uint64_t vdev = 0, vlen = 0;
    if (c->s1_dev && c->s1_len == in->s1.size) { vdev = c->s1_dev; vlen = at < c->s1_len ? c->s1_len - at : 0; }   // (s1 in one piece: the base's view)
    else {
        VkBuffer vb = VK_NULL_HANDLE; uint64_t voff = 0;
        if (!s1_view(in->s1.addr, in->s1.size, rw[2], &vb, &voff, &vlen)) { const uint64_t d = dev_of(vb); vdev = d ? d + voff : 0; }
        else if (at < in->s1.size) {
            atomic_fetch_add_explicit(&c_s1_beyond, 1, RLX);
            if (!atomic_exchange_explicit(&g_s1_short_told, 1, RLX))
                LOG(RED "[vkn] ncull [3.15б]: s1 %#llx+%#llx, firstIndex %u: the record's run sits in a piece the shading draw cannot bind at s1 (offset below "
                    "2 x firstIndex): the record is lost (count 0) - counted as \"unreachable\"", (unsigned long long)in->s1.addr, (unsigned long long)in->s1.size, rw[2]);
        }
    }
    if (!vdev || !vlen || etr_vkn_ncull_packet_s1(&p, vdev + at, vlen, rw[2], in->s1.size)) { lost(ETR_NC_L_S1, in, slot); return; }
    led_write(0, in, slot);   // [cull3 28.11] the ledger: this frame's record has a writer
    if (g_mode == 2 && in == in0 && slot % (uint32_t)g_s1every == 0) kq_add(c, in, rec, slot, rw[2], vdev + at);   // [cull7 28.11] the s1 window check
    if (g_mode == 2 && in == in0) src_note(in, slot);   // [cull5 28.11] which list fed it (a strip / fan assembled here: not the surface's own list, not checked)
    if (g_mode == 2 && in->isz == 4) {   // [cull3 28.11] the compacted list is u16 (the GS stores VertexIndex & 0xffff): a u32 list past 16 bits loses its high bits
        const uint8_t *src = (const uint8_t *)(uintptr_t)in->ib; uint32_t mx = 0;
        for (uint32_t i = 0; i < tris * 3; i++) { uint32_t x; memcpy(&x, src + 4 * (size_t)i, 4); if (x > mx) mx = x; }
        if (mx > 0xffffu) {
            atomic_fetch_add_explicit(&c_wide, 1, RLX);
            if (!atomic_exchange_explicit(&c_wide_told, 1, RLX)) LOG(RED "[vkn] ncull [cull3]: slot %u: a u32 index list with index %u > 65535 - the u16 list the shading reads cannot hold it (the Switch's GS cuts it the same way; counted)", slot, mx);
        }
    }
    // the index list: its pool piece, or a copy into our chunk (an offset into the batch's copies until the flush)
    const uint64_t ib_bytes = (uint64_t)tris * 3 * in->isz;
    int copied = 0;
    if (!(p.idx = dev_piece_c(c, in->ib, ib_bytes, NULL))) {
        const uint64_t o = (c->nic + 15) & ~15ull;
        if (o + ib_bytes > 0xffffffffu) { lost(ETR_NC_L_ROOM, in, slot); return; }
        if (o + ib_bytes > c->cap_ic) { uint64_t cap = c->cap_ic ? c->cap_ic : 65536; while (cap < o + ib_bytes) cap *= 2; uint8_t *nb = realloc(c->ic, cap); if (!nb) { lost(ETR_NC_L_ROOM, in, slot); return; } c->ic = nb; c->cap_ic = cap; }
        memcpy(c->ic + o, (const void *)(uintptr_t)in->ib, ib_bytes); c->nic = o + ib_bytes; p.idx = o; copied = 1;
        atomic_fetch_add_explicit(&c_idx_copy, 1, RLX); atomic_fetch_add_explicit(&c_idx_copy_b, ib_bytes, RLX);
    }
    // the vertex shader, its position attribute, its rows: anything missing makes an identity packet
    int kind = in->vs_kind1 ? (int)in->vs_kind1 - 1 : etr_vkn_ncull_vs_kind(in->vs_key); uint32_t fmt = 0;   // [5.15ж] (the draw's program knows it)
    if (!kind) { atomic_fetch_add_explicit(&c_ident[ETR_NC_I_VS], 1, RLX); vsk_count(in->vs_key); }
    if (kind && in->divisor) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_INST], 1, RLX); }
    if (kind) {
        fmt = etr_vkn_ncull_fmt_code(vkn_pso_vk_vertex_format(in->nvn_fmt));
        const uint32_t sw = fmt ? etr_vkn_ncull_stride_word(in->stride, in->vb.size, in->attr_offset, etr_vkn_ncull_fmt_bytes(fmt)) : 0;
        if (!fmt) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_FMT], 1, RLX); note_fmt(in->nvn_fmt); }
        else if (!sw) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_STRIDE], 1, RLX); }
        else if (!in->rows || (int)in->nrows != etr_vkn_ncull_vs_rows(kind, NULL)) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_ROWS], 1, RLX); }
        else if (!(p.vtx = dev_piece_c(c, in->vb.addr, in->vb.size, NULL))) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_VTX], 1, RLX); }
        else { p.vtx += in->attr_offset; p.stride = sw; }
    }
    if (kind) {   // [3.15б finish 27.11] the constant block: the VS's affine leaves measured now + the epilogue's rows
        const int nb = etr_vkn_ncull_block_rows(kind);
        if (nb <= 0 || nb > 64 || grow((void **)&c->k, &c->cap_k, c->nk + (uint32_t)nb * 4, sizeof(float))) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_ROWS], 1, RLX); }
        else if (etr_vkn_ncull_block(kind, in->rows, c->k + c->nk) != nb) { kind = 0; atomic_fetch_add_explicit(&c_ident[ETR_NC_I_AFFINE], 1, RLX); }
        else { p.consts = (uint64_t)c->nk * 4; c->nk += (uint32_t)nb * 4; p.flags |= (uint32_t)etr_vkn_ncull_vs_ek(kind) << 4 | fmt << 8 | (uint32_t)nb << 16; }
    }
    if (!kind) p.vtx = 0, p.stride = 0;
    else HI(c, H_TESTED, 1);
    // mode 2: a sampled packet's inputs as the CPU sees them now
    if (g_mode == 2 && (c->vtick++ % (uint64_t)g_every) == 0 && tris <= 65536 && !grow((void **)&c->v, &c->cap_v, c->nv + 1, sizeof(vpk))) {   // [cull3] identity packets too (the list check only)
        vpk *v = &c->v[c->nv]; memset(v, 0, sizeof *v);
        const uint32_t n = tris * 3, sw = p.stride & 255u, nvx = p.stride >> 8;
        v->tris = tris; v->kind = (uint32_t)kind; v->fmt = fmt; v->word = in->word; v->w = in->screen_w; v->h = in->screen_h; memcpy(v->vp, in->vp, sizeof v->vp);
        const uint32_t nk = kind ? in->nrows : 0;   // [cull3] (identity: no rows, no positions)
        v->ix = malloc((size_t)n * 2); v->vi = malloc((size_t)n * 4); v->pos = calloc((size_t)n, 16); v->k = malloc((size_t)(nk ? nk : 1) * 16); v->nk = nk;
        int ok = v->ix && v->vi && v->pos && v->k;
        uint32_t bad_x = 0;
        const uint8_t *src = (const uint8_t *)(uintptr_t)in->ib, *vb = (const uint8_t *)(uintptr_t)(in->vb.addr + in->attr_offset);
        for (uint32_t i = 0; i < n && ok; i++) {
            uint32_t x; if (in->isz == 4) memcpy(&x, src + 4 * i, 4); else if (in->isz == 2) { uint16_t s; memcpy(&s, src + 2 * i, 2); x = s; } else x = src[i];
            v->vi[i] = (int32_t)x; v->ix[i] = (uint16_t)x;
            if (!kind) continue;
            if (x >= nvx) { bad_x = x; ok = 0; } else memcpy(v->pos + (size_t)i * 16, vb + (uint64_t)x * sw, etr_vkn_ncull_fmt_bytes(fmt));
        }
        if (ok) {   // [3.15б fix 27.11] the record's piece and s1's base piece (the shading draw's view), for the list check
            VkBuffer b = VK_NULL_HANDLE; uint64_t o = 0, l = 0;
            v->first = rw[2];
            if (etr_vkn_pool_piece((const void *)(uintptr_t)rec, 20, &b, &o, &l) >= 0 && l >= 20) { v->rbuf = b; v->roff = o; }
            b = VK_NULL_HANDLE; o = l = 0;
            if (!s1_view(in->s1.addr, in->s1.size, rw[2], &b, &o, &l)) { v->sbuf = b; v->soff = o + at; v->savail = l; }   // (the draw's view of the record)
        }
        if (ok) { if (nk) memcpy(v->k, in->rows, (size_t)nk * 16); p.verify = 1; c->nv++; if (!kind) atomic_fetch_add_explicit(&c_v_id, 1, RLX); }   // (p.verify: set to the bits' address at the flush)
        else {
            static _Atomic uint32_t vskip_told;
            if (!atomic_fetch_add_explicit(&vskip_told, 1, RLX))
                LOG(RED "[vkn] ncull verify: skipped sampled packet (alloc %d, bad_x %u >= nvx %u, stride %u, vb_size %llu, attr_off %u, fmt %u, fmt_bytes %u, kind %d)",
                    v->ix && v->vi && v->pos && v->k, bad_x, nvx, sw, (unsigned long long)in->vb.size, in->attr_offset, fmt, etr_vkn_ncull_fmt_bytes(fmt), kind);
            free(v->ix); free(v->vi); free(v->pos); free(v->k); atomic_fetch_add_explicit(&c_v_skip, 1, RLX);
        }
    }
    const uint32_t nw = (tris + ETR_NC_WG - 1) / ETR_NC_WG;
    if (grow((void **)&c->pk, &c->cap_pk, c->npk + 1, sizeof p) || grow((void **)&c->wg, &c->cap_wg, c->nwg * 2 + nw * 2, 4) ||
        (copied && grow((void **)&c->icref, &c->cap_icref, c->nicref + 1, 4))) { lost(ETR_NC_L_ROOM, in, slot); return; }
    if (copied) c->icref[c->nicref++] = c->npk;
    const uint32_t pi = c->npk; c->pk[c->npk++] = p;
    for (uint32_t t = 0; t < tris; t += ETR_NC_WG) { c->wg[c->nwg * 2] = pi; c->wg[c->nwg * 2 + 1] = t; c->nwg++; }
    HI(c, H_NOTE_NS, nc_now() - t0);
}
int etr_vkn_ncull_pending(int ctx) { return ctx >= 0 && ctx < CTXN && g_c[ctx].npk != 0; }

// ---- the flush (outside a render pass)
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags sa, VkPipelineStageFlags dst, VkAccessFlags da) {
    const VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, sa, da};
    vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
// [3.15б fix 27.11] mode 2, after the kernel: for each sampled packet, its record and the s1 window from the record's firstIndex through the
// pieces the shading draw binds (the record's piece; the record's s1 view, etr_vkn_ncull_draw_ib), copied into the part. The window holds the runs of this
// batch's packets of the same record (3 x their triangles); a record other batches fed as well (a longer list) is skipped by the check.
static void list_copies(nctx *c, part *pt, uint32_t from, VkCommandBuffer cb) {
    int any = 0;
    for (uint32_t i = from; i < pt->nv; i++) {
        vpk *v = &pt->v[i];
        if (!v->rbuf || !v->sbuf || v->pki >= c->npk) continue;
        uint64_t sum = 0; const uint64_t rd = c->pk[v->pki].rec;
        for (uint32_t j = 0; j < c->npk; j++) if (c->pk[j].rec == rd) sum += c->pk[j].tri_count;
        const uint64_t halves = (v->first & 1u) + 3 * sum;
        uint64_t bytes = (halves * 2 + 3) & ~3ull;
        if (bytes > v->savail) bytes = v->savail & ~3ull;   // (past the view's piece the draw reads other memory: the check finds those triangles missing)
        uint8_t *cpu; uint64_t dev;
        if (!bytes || part_alloc(pt, 32 + bytes, &cpu, &dev)) continue;
        if (!any) { barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT); any = 1; }
        const VkBufferCopy r0 = {v->roff, t_pa_off, 20}, r1 = {v->soff, t_pa_off + 32, bytes};
        vkCmdCopyBuffer(cb, v->rbuf, t_pa_buf, 1, &r0);
        vkCmdCopyBuffer(cb, v->sbuf, t_pa_buf, 1, &r1);
        v->lrec = (const uint32_t *)cpu; v->lwin = (const uint16_t *)(cpu + 32); v->lhalves = (uint32_t)(bytes / 2);
        atomic_fetch_add_explicit(&c_v_list_pk, 1, RLX);
    }
    if (any) barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
}
static int key_cmp(const void *a, const void *b) { const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
// the list check of one sampled packet (its GPU work done): every triangle the kernel kept is in the record's list as the shading draw reads it
static void list_check(const vpk *v) {
    if (!v->lrec || !v->lwin) return;
    const uint32_t cnt = v->lrec[0], lo = v->first & 1u;
    const int past = v->lhalves * 2ull + 4 > v->savail;   // (the window ends at the view's piece)
    if (cnt % 3 || (lo + cnt > v->lhalves && !past)) { atomic_fetch_add_explicit(&c_v_list_skip, 1, RLX); return; }   // other batches fed the record too
    const uint32_t n = cnt / 3;
    uint64_t *keys = n ? malloc((size_t)n * 8) : NULL; uint32_t nk = 0;
    if (n && !keys) return;
    for (uint32_t t = 0; t < n; t++) {
        const uint32_t h = lo + 3 * t; if (h + 2 >= v->lhalves) break;   // (past the window: not where the draw reads them)
        keys[nk++] = (uint64_t)v->lwin[h] | (uint64_t)v->lwin[h + 1] << 16 | (uint64_t)v->lwin[h + 2] << 32;
    }
    if (nk > 1) qsort(keys, nk, 8, key_cmp);
    uint32_t miss = 0, first_miss = 0;
    for (uint32_t t = 0; t < v->tris; t++) {
        if (!(v->bits[t >> 5] >> (t & 31) & 1u)) continue;
        const uint64_t k = (uint64_t)v->ix[3 * t] | (uint64_t)v->ix[3 * t + 1] << 16 | (uint64_t)v->ix[3 * t + 2] << 32;
        if (!nk || !bsearch(&k, keys, nk, 8, key_cmp)) { if (!miss) first_miss = t; miss++; }
    }
    free(keys);
    if (miss) {
        atomic_fetch_add_explicit(&c_v_list, miss, RLX);
        if (atomic_fetch_add_explicit(&g_v_logged, 1, RLX) < 8)
            LOG(RED "[vkn] ncull verify [3.15б]: %u triangle(s) the kernel kept (first: %u of %u, word %#x) are NOT in the record's list as the shading draw reads it "
                "(record count %u, firstIndex %u, window %u indices%s): the shading pass loses them", miss, first_miss, v->tris, v->word, cnt, v->first, v->lhalves - lo,
                past ? ", cut at the end of its piece" : "");
    }
}
// [cullperf 29.11] one batch into cb: bars bit 0 = the barrier before + the pipeline bind, bit 1 = the barrier after (a run of chunk batches
// in one tail buffer shares them); rctx = the recorder that owns cb (route B's compute cache). 1 = dispatched, 0 = no room (lost, counted).
static int flush_batch(nctx *c, int rctx, VkCommandBuffer cb, int why, int bars);
void etr_vkn_ncull_flush(int ctx, VkCommandBuffer cb, int why) {
    if (ctx < 0 || ctx >= CTXN || !cb) return;
    nctx *c = &g_c[ctx];
    if (!c->npk) return;
    if (c->cb != cb) { c->npk = c->nwg = c->nk = 0; c->nic = 0; c->nicref = 0; c->nv = 0; kq_drop(c); return; }   // (never: the batch belongs to this recording)
    flush_batch(c, ctx, cb, why, 3);
}
__attribute__((weak)) void vkn_mprof_dispatch_(uint32_t ctx, VkCommandBuffer cb, uint64_t key);   // [cullperf] the kernel as its own compute group of PROF
extern int vkn_mprof_on __attribute__((weak));
enum { NC_PROF_KEY = 0xc011c011u };   // (PROF lines: "compute cs=00000000c011c011")
static void post_barrier(VkCommandBuffer cb);
static int flush_batch(nctx *c, int rctx, VkCommandBuffer cb, int why, int bars) {
    const uint64_t t0 = nc_now();
    part *pt = &c->p[c->pi];
    const uint64_t kb = (uint64_t)c->nk * 4, pb = (uint64_t)c->npk * sizeof(etr_vkn_ncull_packet), wb = (uint64_t)c->nwg * 8;
    uint8_t *kc = NULL, *pc_ = NULL, *wc = NULL, *icc = NULL; uint64_t kd = 0, pd = 0, wd = 0, icd = 0;
    uint32_t vbytes = 0; for (uint32_t i = 0; i < c->nv; i++) vbytes += ((c->v[i].tris + 31) / 32) * 4;
    uint8_t *vc = NULL; uint64_t vd = 0; uint32_t vfrom = 0xffffffffu;
    if ((kb && part_alloc(pt, kb, &kc, &kd)) || part_alloc(pt, pb, &pc_, &pd) || part_alloc(pt, wb, &wc, &wd) || (c->nic && part_alloc(pt, c->nic, &icc, &icd)) ||
        (vbytes && part_alloc(pt, vbytes, &vc, &vd))) {
        atomic_fetch_add_explicit(&c_lost[ETR_NC_L_ROOM], c->npk, RLX);
        if (!atomic_exchange_explicit(&c_lost_told[ETR_NC_L_ROOM], 1, RLX)) LOG(RED "[vkn] ncull [3.15б]: no room for a batch of %u packets (%u workgroups): LOST (counted)", c->npk, c->nwg);
        c->npk = c->nwg = c->nk = 0; c->nic = 0; c->nicref = 0; for (uint32_t i = 0; i < c->nv; i++) { free(c->v[i].ix); free(c->v[i].vi); free(c->v[i].pos); free(c->v[i].k); } c->nv = 0;
        kq_drop(c); return 0;
    }
    for (uint32_t i = 0; i < c->npk; i++) if ((c->pk[i].flags >> 4) & 15u) c->pk[i].consts += kd;
    for (uint32_t i = 0; i < c->nicref; i++) c->pk[c->icref[i]].idx += icd;
    if (c->nic) memcpy(icc, c->ic, c->nic);
    if (vbytes) {   // mode 2: the sampled packets' bits, zeroed; the part keeps the inputs until its next reuse (the GPU is done then)
        memset(vc, 0, vbytes);
        uint32_t o = 0, vi = 0;
        for (uint32_t i = 0; i < c->npk && vi < c->nv; i++)
            if (c->pk[i].verify) { c->pk[i].verify = vd + o; c->v[vi].bits = (const uint32_t *)(vc + o); c->v[vi].pki = i; o += ((c->v[vi].tris + 31) / 32) * 4; vi++; }
        vfrom = pt->nv;
        if (!grow((void **)&pt->v, &pt->cap_v, pt->nv + c->nv, sizeof(vpk))) { memcpy(pt->v + pt->nv, c->v, sizeof(vpk) * c->nv); pt->nv += c->nv; }
        else for (uint32_t i = 0; i < c->nv; i++) { free(c->v[i].ix); free(c->v[i].vi); free(c->v[i].pos); free(c->v[i].k); }
        c->nv = 0;
    }
    if (kb) memcpy(kc, c->k, kb);
    memcpy(pc_, c->pk, pb); memcpy(wc, c->wg, wb);
    // every earlier write (vertex data a compute pass made, the game's records via the host) -> the kernel; the earlier readers of s0 / s1
    // (the previous frame's indirect shading draws) before the kernel's stores
    // [cullperf 29.11] =1 (DM_VK_NATIVE_CULL_BAR): the writers the kernel can read are compute / transfer / the host (vertex data, records);
    // the readers it must follow are the indirect / index / compute reads of s0 / s1 - not the pre-pass's depth writes (ALL_COMMANDS with
    // MEMORY_WRITE made the driver flush the depth / colour caches of the pass that just ended: the tile GPU's cost)
    if ((bars & 1) && g_bar)
        barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    else if (bars & 1)
        barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    if (bars & 1) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe);
    const int st = g_stats_on || g_mode == 2;
    for (uint32_t at = 0; at < c->nwg; at += WG_MAX) {
        const uint32_t n = c->nwg - at < WG_MAX ? c->nwg - at : WG_MAX;
        const etr_vkn_ncull_push pu = {pd, wd + (uint64_t)at * 8, st ? g_stats_dev : 0, (uint32_t)g_tests, 0};
        vkCmdPushConstants(cb, g_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pu, &pu);
        if (&vkn_mprof_on && vkn_mprof_on && vkn_mprof_dispatch_) vkn_mprof_dispatch_((uint32_t)rctx, cb, NC_PROF_KEY);   // [cullperf] PROF: the kernel's own GPU time
        vkCmdDispatch(cb, n, 1, 1); atomic_fetch_add_explicit(&c_disp, 1, RLX);
    }
    if (bars & 2) post_barrier(cb);
    if (vfrom != 0xffffffffu) list_copies(c, pt, vfrom, cb);   // [3.15б fix 27.11] mode 2: what the shading draws will read
    if (c->nkq) k_flush(c, cb);   // [cull7 28.11] the sampled records and s1 windows right after the kernel
    if (etr_vkn_comp_new_recording) etr_vkn_comp_new_recording(rctx);   // our pipeline was bound: route B's compute binds again
    atomic_fetch_add_explicit(&c_flush[why >= 0 && why < ETR_NC_W_N ? why : 0], 1, RLX); atomic_fetch_add_explicit(&c_wg, c->nwg, RLX);
    c->npk = c->nwg = c->nk = 0; c->nic = 0; c->nicref = 0;
    pt->last_frame = vkn_frame ? vkn_frame() : 0;
    atomic_fetch_add_explicit(&c_flush_ns, nc_now() - t0, RLX);
    return 1;
}
static void post_barrier(VkCommandBuffer cb) {   // the kernel's writes -> the indirect commands, the index reads, the vis fold's compute copies
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
}
// [cull6 28.11] CULL=2: the records the shading pass drew, as the GPU left them - copied right after the pass that drew them (outside it)
static void probe_copies(nctx *c, VkCommandBuffer cb) {
    if (c->cb != cb) { atomic_fetch_add_explicit(&c_p_nopass, c->nq, RLX); c->nq = 0; return; }
    part *pt = &c->p[c->pi];
    if (grow((void **)&pt->pr, &pt->cap_pr, pt->npr + c->nq, sizeof(sprb))) { atomic_fetch_add_explicit(&c_p_nopass, c->nq, RLX); c->nq = 0; return; }
    // the kernel's stores (an earlier context of the submit, or this one) and the draws' indirect reads -> the copies
    barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    for (uint32_t i = 0; i < c->nq; i++) {
        sprb *q = &c->q[i]; uint8_t *cpu; uint64_t dev;
        if (part_alloc(pt, 32, &cpu, &dev)) { atomic_fetch_add_explicit(&c_p_nopass, 1, RLX); continue; }
        memset(cpu, 0xff, 32);   // (a copy the GPU has not made yet reads as all ones: "not done", never a false change)
        const VkBufferCopy r = {q->ro, t_pa_off, 20};
        vkCmdCopyBuffer(cb, q->rb, t_pa_buf, 1, &r);
        q->snap = (const uint32_t *)cpu;
        if (q->s1w && q->sl && !part_alloc(pt, 2ull * S1W, &cpu, &dev)) {   // [cull7 28.11] the s1 window as the GPU left it after the pass
            memset(cpu, 0xff, 2ull * S1W);
            const VkBufferCopy rw = {q->so, t_pa_off, q->sl};
            vkCmdCopyBuffer(cb, q->sb, t_pa_buf, 1, &rw);
            q->win = (const uint16_t *)cpu; q->wn = (uint32_t)(q->sl / 2);
        }
        pt->pr[pt->npr++] = *q;
        if (q->probe) atomic_fetch_add_explicit(&c_p_copied, 1, RLX);
    }
    barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    c->nq = 0;
}
void etr_vkn_ncull_shade_probe(int ctx, VkCommandBuffer cb, uint64_t serial, uint64_t ind, uint64_t ib, VkBuffer ibuf, uint64_t ioff) {
    if (g_mode != 2 || g_writer <= 0 || !ind || !cb || ctx < 0 || ctx >= CTXN) return;
    const int reg = reg_of(ind);
    const uint64_t s0 = reg < 0 ? 0 : atomic_load_explicit(&g_reg[reg].s0, memory_order_acquire);
    if (reg < 0 || (ind - s0) % 20) return;
    nctx *c = &g_c[ctx];
    if (c->cb != cb || c->serial != serial) new_recording(c, cb, serial);
    const uint32_t slot = (uint32_t)((ind - s0) / 20);
    const int probe = c->ptick++ % (uint64_t)(g_every > 0 ? g_every : 1) == 0, s1w = ib && ibuf && slot % (uint32_t)g_s1every == 0;   // [cull7] the s1 window: its own slots
    if (!probe && !s1w) return;
    VkBuffer b = VK_NULL_HANDLE; uint64_t o = 0, l = 0;
    if (!etr_vkn_pool_piece || etr_vkn_pool_piece((const void *)(uintptr_t)ind, 20, &b, &o, &l) < 0 || l < 20) { if (probe) atomic_fetch_add_explicit(&c_p_nopiece, 1, RLX); return; }
    if (grow((void **)&c->q, &c->cap_q, c->nq + 1, sizeof(sprb))) return;
    sprb *q = &c->q[c->nq++]; memset(q, 0, sizeof *q);
    q->ind = ind; memcpy(&q->cnt, (const void *)(uintptr_t)ind, 4); memcpy(&q->fi, (const void *)(uintptr_t)(ind + 8), 4); q->rb = b; q->ro = o;
    q->probe = probe; q->slot = slot;
    if (probe) {
        atomic_fetch_add_explicit(&c_p_seen, 1, RLX);
        if (q->cnt) atomic_fetch_add_explicit(&c_p_cpu_nz, 1, RLX);   // (this frame's kernel has not run yet: a count here is an earlier GPU use's, written after the CPU's reset)
    }
    if (s1w) {   // [cull7 28.11] the address the draw's binding reads at the window, and the memory there (s1 + 2 x (firstIndex & ~1)): copied after the pass
        const uint64_t at = (uint64_t)(q->fi & ~1u) * 2, s1n = g_reg[reg].s1n;
        atomic_fetch_add_explicit(&c_w_seen, 1, RLX);
        q->s1w = 1; q->frame = led_now(); q->bdev = dev_of(ibuf) + ioff + at;
        VkBuffer sb = VK_NULL_HANDLE; uint64_t so = 0, sl = 0;
        const uint64_t want = at < s1n ? (s1n - at < 2ull * S1W ? s1n - at : 2ull * S1W) : 0;
        if (want >= 4 && etr_vkn_pool_piece((const void *)(uintptr_t)(ib + at), want, &sb, &so, &sl) >= 0 && sl >= 4) {
            q->sb = sb; q->so = so; q->sl = (sl < want ? sl : want) & ~1ull; q->mdev = dev_of(sb) + so;
        }
    }
}
static void probe_check(part *pt) {   // (the part's GPU work is done)
    for (uint32_t i = 0; i < pt->npr; i++) {
        const sprb *q = &pt->pr[i]; const uint32_t *w = q->snap;
        if (q->s1w) w_check(q);   // [cull7 28.11]
        if (!w || !q->probe) continue;
        if (w[0] == 0xffffffffu && w[2] == 0xffffffffu) { atomic_fetch_add_explicit(&c_p_undone, 1, RLX); continue; }
        const int ch = w[2] != q->fi;
        atomic_fetch_add_explicit(ch ? &c_p_changed : &c_p_same, 1, RLX);
        if (!w[0]) atomic_fetch_add_explicit(ch ? &c_p_zero_ch : &c_p_zero, 1, RLX);
        if (w[1] != 1) atomic_fetch_add_explicit(&c_p_odd, 1, RLX);
        if (ch && atomic_fetch_add_explicit(&g_p_told, 1, RLX) < 6)
            LOG(RED "[vkn] ncull drawn records [cull6]: record %#llx: firstIndex %u when the shading draw was recorded, but the GPU left {%u, %u, %u} after the shading pass - "
                "the CPU rewrote the record (the engine's ring of two record buffers reused) before the GPU drew it: the draw reads another frame's record",
                (unsigned long long)q->ind, q->fi, w[0], w[1], w[2]);
    }
    pt->npr = 0;
}
static void hook_after(VkCommandBuffer cb, uint32_t ctx) {   // vkn_rpass: right after vkCmdEndRenderPass of this context
    // [cullperf 29.11] a P3 chunk recorder of the pre-pass keeps its batch: the parent dispatches every chunk's after the split, in its tail
    // (one barrier pair for the pass, no compute between the chunks' render passes); mode 2 too (the same placement is verified)
    const int defer = g_par && ctx >= ETR_CTX_CHUNK0 && ctx < ETR_CTX_CHUNK0 + ETR_PR_KMAX;
    if (ctx < CTXN && g_c[ctx].npk && !defer) etr_vkn_ncull_flush((int)ctx, cb, ETR_NC_W_PASS);
    if (ctx < CTXN && g_c[ctx].nq) probe_copies(&g_c[ctx], cb);   // [cull6 28.11]
}
int etr_vkn_ncull_par(void) { return g_par; }
int etr_vkn_ncull_small(int ctx, uint32_t count) {
    if (!g_mode || !g_min || count >= 3u * (uint32_t)g_min) return 0;
    if (ctx >= 0 && ctx < CTXN) { nctx *c = &g_c[ctx]; HI(c, H_SMALL, 1); HI(c, H_SMALL_T, count / 3); }
    else { static __thread uint32_t t_n; if (++t_n == 64) { atomic_fetch_add_explicit(&c_sh_direct, 64, RLX); t_n = 0; } }   // (the shading side: sampled into one counter)
    return 1;
}
int etr_vkn_ncull_small_run(const uint8_t *geo, int32_t n) {   // the shading loop's run of n surfaces (0x148 bytes each, index count at +0xc4)
    if (!g_mode || !g_min || !geo) return 0;
    for (int32_t i = 0; i < n; i++) { uint32_t c; memcpy(&c, geo + 0x148 * (size_t)i + 0xc4, 4); if (etr_vkn_ncull_small(-1, c)) return 1; }
    return 0;
}
int etr_vkn_ncull_chunks_flush(int parent, const uint32_t *chunk_ctx, uint32_t n, VkCommandBuffer tail_cb) {
    if (g_writer <= 0 || !tail_cb || !chunk_ctx || parent < 0 || parent >= CTXN) return 0;
    int idx[ETR_PR_KMAX]; uint32_t m = 0;
    for (uint32_t k = 0; k < n && m < ETR_PR_KMAX; k++) {
        const int i = (int)chunk_ctx[k];
        if (i >= 0 && i < CTXN && g_c[i].npk) idx[m++] = i;
    }
    int done = 0, open = 0;
    for (uint32_t k = 0; k < m; k++) {
        // mode 2: every batch with its own barrier pair (its copies of the sampled records / windows follow its kernel); mode 1: one pair for the
        // run. A batch's memory is its chunk recorder's part (reused when that buffer is begun again: after the same submission as the tail)
        const int last = k + 1 == m, bars = g_mode == 2 ? 3 : (open ? 0 : 1) | (last ? 2 : 0);
        if (flush_batch(&g_c[idx[k]], parent, tail_cb, ETR_NC_W_PASS, bars)) { done++; open = g_mode != 2; }
        else if (last && open) post_barrier(tail_cb);   // (the run's last batch found no room: the run still gets its closing barrier)
    }
    if (m) { atomic_fetch_add_explicit(&c_cf, 1, RLX); atomic_fetch_add_explicit(&c_cf_disp, (uint64_t)done, RLX); }
    return done;
}

// ---- mode 2: the sampled packets of a part whose GPU work is done
static void verify_part(part *pt) {
    probe_check(pt);   // [cull6 28.11]
    for (uint32_t i = 0; i < pt->nv; i++) {
        vpk *v = &pt->v[i];
        if (v->bits) {
            atomic_fetch_add_explicit(&c_v_pk, 1, RLX); atomic_fetch_add_explicit(&c_v_tris, v->tris, RLX);
            list_check(v);   // [3.15б fix 27.11]
            if (!v->kind) {   // [cull3 28.11] an identity packet: the kernel keeps every triangle (the list check above is its test)
                uint32_t drop = 0; for (uint32_t t = 0; t < v->tris; t++) drop += !(v->bits[t >> 5] >> (t & 31) & 1u);
                if (drop) atomic_fetch_add_explicit(&c_v_mis, drop, RLX);
            }
            uint32_t n_fr = 0, n_cul = 0;   // [cullperf 29.11] the whole-packet potential: triangles of this packet out by frustum / culled by any test
            for (uint32_t t = 0; v->kind && t < v->tris; t++) {
                float a[3][4]; int vi[3];
                for (int k = 0; k < 3; k++) { etr_vkn_ncull_ref_fetch(v->pos + (size_t)(t * 3 + k) * 16, v->fmt, a[k]); vi[k] = v->vi[t * 3 + k]; }
                etr_vkn_ncull_dbg d; const int cls = etr_vkn_ncull_ref_classify((int)v->kind, v->k, a, vi, v->word, (uint32_t)g_tests, &d);   // [cullperf] the tests the kernel ran (DM_VK_NATIVE_CULL_TESTS)
                const int gpu = (int)(v->bits[t >> 5] >> (t & 31) & 1u);
                n_fr += cls == ETR_NC_T_FRUSTUM; n_cul += cls != ETR_NC_T_VISIBLE;
                if (gpu != (cls == ETR_NC_T_VISIBLE)) {
                    if (etr_vkn_ncull_near(d.xy)) atomic_fetch_add_explicit(&c_v_edge, 1, RLX);
                    else {
                        atomic_fetch_add_explicit(&c_v_mis, 1, RLX);
                        if (atomic_fetch_add_explicit(&g_v_logged, 1, RLX) < 8)
                            LOG(RED "[vkn] ncull verify [3.15б]: triangle %u of %u (word %#x): kernel %s, reference %s (class %d), out-codes %#x %#x %#x, screen (%.3f %.3f) (%.3f %.3f) (%.3f %.3f)",
                                t, v->tris, v->word, gpu ? "visible" : "culled", cls == ETR_NC_T_VISIBLE ? "visible" : "culled", cls, d.oc[0] & 127, d.oc[1] & 127, d.oc[2] & 127,
                                (double)d.xy[0], (double)d.xy[1], (double)d.xy[2], (double)d.xy[3], (double)d.xy[4], (double)d.xy[5]);
                    }
                }
                if (gpu || !(v->vp[2] != 0.0f && v->vp[3] != 0.0f)) continue;
                // a culled triangle must cover no pixel centre of the draw's viewport: the reference VS's clip-space positions, rasterised
                // independently of the screen position the GS's tests use
                int behind = 0; float sx[6];
                for (int k = 0; k < 3; k++) {
                    const float w = d.pos[k][3]; if (!(w > 0.0f)) { behind = 1; break; }
                    sx[2 * k] = v->vp[0] + (d.pos[k][0] / w * 0.5f + 0.5f) * v->vp[2]; sx[2 * k + 1] = v->vp[1] + (d.pos[k][1] / w * 0.5f + 0.5f) * v->vp[3];
                }
                if (cls == ETR_NC_T_FRUSTUM) {   // all three outside one plane of Vulkan's clip volume as well
                    int out = 0;
                    for (int pl = 0; pl < 6 && !out; pl++) {
                        int all = 1;
                        for (int k = 0; k < 3 && all; k++) {
                            const float *q = d.pos[k];
                            const int o = pl == 0 ? q[0] < -q[3] : pl == 1 ? q[0] > q[3] : pl == 2 ? q[1] < -q[3] : pl == 3 ? q[1] > q[3] : pl == 4 ? q[2] < 0.0f : q[2] > q[3];
                            all = o;
                        }
                        out = all;
                    }
                    if (!out) atomic_fetch_add_explicit(&c_v_frust, 1, RLX);
                } else if (cls == ETR_NC_T_SMALL && !behind) {
                    const int W = v->w ? (int)v->w : 4096, H = v->h ? (int)v->h : 4096;
                    if (etr_vkn_ncull_covers(sx, W, H, 0, 1.0f) && !etr_vkn_ncull_near(d.xy)) {
                        atomic_fetch_add_explicit(&c_v_cover, 1, RLX);
                        if (atomic_fetch_add_explicit(&g_v_logged, 1, RLX) < 8)
                            LOG(RED "[vkn] ncull verify [3.15б]: a triangle culled as small covers a pixel centre of the viewport (%.1f %.1f %.1f %.1f): screen (%.2f %.2f) (%.2f %.2f) (%.2f %.2f), "
                                "the GS's (%.2f %.2f) (%.2f %.2f) (%.2f %.2f)", (double)v->vp[0], (double)v->vp[1], (double)v->vp[2], (double)v->vp[3], (double)sx[0], (double)sx[1],
                                (double)sx[2], (double)sx[3], (double)sx[4], (double)sx[5], (double)d.xy[0], (double)d.xy[1], (double)d.xy[2], (double)d.xy[3], (double)d.xy[4], (double)d.xy[5]);
                    }
                }
            }
            if (v->kind && v->tris) {
                atomic_fetch_add_explicit(&c_pw_pk, 1, RLX); atomic_fetch_add_explicit(&c_pw_t, v->tris, RLX);
                if (n_fr == v->tris) { atomic_fetch_add_explicit(&c_pw_fr, 1, RLX); atomic_fetch_add_explicit(&c_pw_fr_t, v->tris, RLX); }
                if (n_cul == v->tris) { atomic_fetch_add_explicit(&c_pw_all, 1, RLX); atomic_fetch_add_explicit(&c_pw_all_t, v->tris, RLX); }
            }
        }
        free(v->ix); free(v->vi); free(v->pos); free(v->k);
    }
    pt->nv = 0;
}

// ---- census
static uint64_t hsum(int k) { uint64_t n = 0; for (int i = 0; i < CTXN; i++) n += atomic_load_explicit(&g_c[i].h[k], RLX); return n; }   // [cullperf]
static uint64_t ident_sum(void) { uint64_t n = 0; for (int i = 0; i < ETR_NC_I_N; i++) n += atomic_load(&c_ident[i]); return n; }
// [3.15б finish] the vertex shaders the kernel does not know, by packets (the first 32 keys seen; the census names the top ones)
enum { NVSK = 32 };
static _Atomic uint64_t g_vsk_key[NVSK], g_vsk_n[NVSK];
static void vsk_count(uint64_t key) {
    for (int i = 0; i < NVSK; i++) {
        uint64_t k = atomic_load_explicit(&g_vsk_key[i], RLX);
        if (k == key) { atomic_fetch_add_explicit(&g_vsk_n[i], 1, RLX); return; }
        if (!k) {
            uint64_t z = 0;
            if (atomic_compare_exchange_strong(&g_vsk_key[i], &z, key) || z == key) { atomic_fetch_add_explicit(&g_vsk_n[i], 1, RLX); return; }
        }
    }
}
static void census_ident(double f) {
    static uint64_t l_n[NVSK], l_i[ETR_NC_I_N], l_t;
    uint64_t di[ETR_NC_I_N]; for (int i = 0; i < ETR_NC_I_N; i++) { const uint64_t v = atomic_load(&c_ident[i]); di[i] = v - l_i[i]; l_i[i] = v; }
    const uint64_t t = hsum(H_TESTED), dt = t - l_t; l_t = t;
    char top[512]; int o = 0; top[0] = 0;
    uint64_t dn[NVSK]; for (int i = 0; i < NVSK; i++) { const uint64_t v = atomic_load(&g_vsk_n[i]); dn[i] = v - l_n[i]; l_n[i] = v; }
    for (int r = 0; r < 6; r++) {
        int b = -1; for (int i = 0; i < NVSK; i++) if (dn[i] && (b < 0 || dn[i] > dn[b])) b = i;
        if (b < 0) break;
        o += snprintf(top + o, sizeof top - (size_t)o, "%s%016llx %.1f", r ? ", " : "", (unsigned long long)atomic_load(&g_vsk_key[b]), (double)dn[b] / f); dn[b] = 0;
        if (o >= (int)sizeof top) break;
    }
    LOG("[vkn] ncull kinds/10s [3.15б finish]: a frame: tested packets %.1f, identity %.1f by reason: VS not decompiled %.1f, position format %.1f, stride / offset %.1f, "
        "rows %.1f, probes disagree %.1f, instanced %.1f, vertex buffer %.1f; the VS not decompiled, packets a frame: %s; decompiled kinds %d (epilogues of the kernel: 3)",
        (double)dt / f, (double)(di[0] + di[1] + di[2] + di[3] + di[4] + di[5] + di[6]) / f, (double)di[ETR_NC_I_VS] / f, (double)di[ETR_NC_I_FMT] / f, (double)di[ETR_NC_I_STRIDE] / f,
        (double)di[ETR_NC_I_ROWS] / f, (double)di[ETR_NC_I_AFFINE] / f, (double)di[ETR_NC_I_INST] / f, (double)di[ETR_NC_I_VTX] / f, top[0] ? top : "none", etr_vkn_ncull_vs_kinds());
}
void etr_vkn_ncull_census(void) {
    if (!g_inst || !g_mode) return;
    static uint64_t l_pres, l[16];
    const uint64_t pres = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, fr = pres > l_pres ? pres - l_pres : 0; l_pres = pres;
    const double f = fr ? (double)fr : 1.0;
    uint64_t v[16] = {hsum(H_NOTED), hsum(H_TRIS), atomic_load(&c_disp), atomic_load(&c_wg), atomic_load(&c_flush[0]), atomic_load(&c_flush[1]), atomic_load(&c_flush[2]),
                      hsum(H_NOTE_NS), atomic_load(&c_flush_ns), ident_sum(),
                      atomic_load(&c_lost[0]) + atomic_load(&c_lost[1]) + atomic_load(&c_lost[2]) + atomic_load(&c_lost[3]), atomic_load(&c_idx_copy), atomic_load(&c_rec_nz), atomic_load(&c_skip0), 0, 0};
    uint64_t d[16]; for (int i = 0; i < 14; i++) { d[i] = v[i] - l[i]; l[i] = v[i]; }
    uint32_t s[5] = {0}, ds[5] = {0};
    if (g_stats_cpu) for (int i = 0; i < 5; i++) { s[i] = __atomic_load_n(&g_stats_cpu[i], __ATOMIC_RELAXED); ds[i] = s[i] - g_stats_last[i]; g_stats_last[i] = s[i]; }
    if (g_writer <= 0) {
        LOG("%s[vkn] ncull/10s [3.15б] (DM_VK_NATIVE_CULL=%d): no compute cull on this device (see the install line): the geometry stage writes the records", g_mode ? RED : "", g_mode);
        return;
    }
    LOG("%s[vkn] ncull/10s [3.15б] (DM_VK_NATIVE_CULL=%d): a frame: packets %.1f (%.3f M triangles in), dispatches %.2f (after a pass %.2f, before an indirect draw %.2f, at the end %.2f), "
        "workgroups %.0f; kernel counters %s: in %.3f M, kept %.3f M (%.1f %%), culled frustum %.3f M, back %.3f M, small %.3f M; identity packets %.1f (vs %llu, format %llu, "
        "instanced %llu, vertices %llu since start), LOST %.1f (record %llu, s1 %llu, indices %llu, room %llu since start), index lists copied %.1f, records non-zero at the "
        "note %.1f, word 0 %.1f; CPU %.0f ns a packet, %.1f us a dispatch batch, %.2f ms a frame; parts %llu, chunks %llu (failed %llu)",
        d[10] ? RED : "", g_mode, (double)d[0] / f, (double)d[1] / f / 1e6, (double)d[2] / f, (double)d[4] / f, (double)d[5] / f, (double)d[6] / f, (double)d[3] / f,
        g_stats_on || g_mode == 2 ? "on" : "off", ds[0] / f / 1e6, ds[1] / f / 1e6, ds[0] ? 100.0 * ds[1] / ds[0] : 0.0, ds[2] / f / 1e6, ds[3] / f / 1e6, ds[4] / f / 1e6,
        (double)d[9] / f, (unsigned long long)atomic_load(&c_ident[0]), (unsigned long long)atomic_load(&c_ident[1]), (unsigned long long)atomic_load(&c_ident[2]),
        (unsigned long long)atomic_load(&c_ident[3]), (double)d[10] / f, (unsigned long long)atomic_load(&c_lost[0]), (unsigned long long)atomic_load(&c_lost[1]),
        (unsigned long long)atomic_load(&c_lost[2]), (unsigned long long)atomic_load(&c_lost[3]), (double)d[11] / f, (double)d[12] / f, (double)d[13] / f,
        d[0] ? (double)d[7] / (double)d[0] : 0.0, (d[4] + d[5] + d[6]) ? (double)d[8] / 1e3 / (double)(d[4] + d[5] + d[6]) : 0.0, (double)(d[7] + d[8]) / 1e6 / f,
        (unsigned long long)atomic_load(&c_parts), (unsigned long long)atomic_load(&c_chunks), (unsigned long long)atomic_load(&c_chunk_fail));
    census_ident(f);
    {   // [cullperf 29.11] what the cull costs and where its packets are
        static uint64_t lh[H_N], l_cf, l_cfd, l_sd;
        uint64_t h[H_N], dh[H_N]; for (int k = 0; k < H_N; k++) { h[k] = hsum(k); dh[k] = h[k] - lh[k]; lh[k] = h[k]; }
        const uint64_t cf = atomic_load(&c_cf), cfd = atomic_load(&c_cf_disp), sd = atomic_load(&c_sh_direct);
        const uint64_t dcf = cf - l_cf, dcfd = cfd - l_cfd, dsd = sd - l_sd; l_cf = cf; l_cfd = cfd; l_sd = sd;
        const double tt = (double)(dh[H_BT0] + dh[H_BT0 + 1] + dh[H_BT0 + 2] + dh[H_BT0 + 3] + dh[H_BT0 + 4]);
        char hb[320]; int o = 0; static const char *const kb[5] = {"<64", "64-255", "256-1023", "1024-4095", ">=4096"};
        for (int b = 0; b < 5; b++) o += snprintf(hb + o, sizeof hb - (size_t)o, "%s%s %.0f (%.0f %% of the triangles)", b ? ", " : "", kb[b], (double)dh[H_B0 + b] / f, tt > 0 ? 100.0 * (double)dh[H_BT0 + b] / tt : 0.0);
        const uint64_t pk = atomic_load(&c_pw_pk), pt = atomic_load(&c_pw_t);
        LOG("[vkn] ncull cost/10s [cullperf] (tests %d, _MIN %d, _PARREC %d, _BAR %d): a frame: packets below _MIN not culled %.1f (%.3f M triangles; their shading draws direct, sampled "
            "%.0f), noted %.1f by size (triangles): %s; note %.0f ns a packet; pre-pass chunk batches dispatched in the tail %.2f (%.2f tails); since start, CULL=2 sampled packets "
            "%llu (%llu triangles): ALL triangles out of the frustum %llu (%.1f %% of the packets, %.1f %% of their triangles), all culled by any test %llu (%.1f %%, %.1f %%) - "
            "the most a whole-packet cull could save", g_tests, g_min, g_par, g_bar, (double)dh[H_SMALL] / f, (double)dh[H_SMALL_T] / f / 1e6, (double)dsd / f, (double)dh[H_NOTED] / f, hb,
            dh[H_NOTED] ? (double)dh[H_NOTE_NS] / (double)dh[H_NOTED] : 0.0, (double)dcfd / f, (double)dcf / f, (unsigned long long)pk, (unsigned long long)pt,
            (unsigned long long)atomic_load(&c_pw_fr), pk ? 100.0 * (double)atomic_load(&c_pw_fr) / (double)pk : 0.0, pt ? 100.0 * (double)atomic_load(&c_pw_fr_t) / (double)pt : 0.0,
            (unsigned long long)atomic_load(&c_pw_all), pk ? 100.0 * (double)atomic_load(&c_pw_all) / (double)pk : 0.0, pt ? 100.0 * (double)atomic_load(&c_pw_all_t) / (double)pt : 0.0);
    }
    {   // [3.15б fix 27.11]
        static uint64_t l_multi; const uint64_t mu = atomic_load(&c_multi), dmu = mu - l_multi; l_multi = mu;
        const uint64_t sh = atomic_load(&c_s1_short), be = atomic_load(&c_s1_beyond), tp = atomic_load(&c_topo), di = atomic_load(&c_draw_ib), dm = atomic_load(&c_draw_ib_moved),
                       db = atomic_load(&c_draw_ib_bad);
        LOG("%s[vkn] ncull lists/10s [3.15б fix]: packets a frame into a record an earlier draw of the recording already fed %.1f (their runs were lost before the fix); "
            "since start: shading draws of the kernel's records %llu (bound at the record's own piece of s1, not s1's base piece: %llu; "
            "UNBINDABLE %llu); s1 bindings not in one piece %llu; packets lost as unreachable %llu; pre-pass draws not a triangle list %llu", be || db || tp ? RED : "",
            (double)dmu / f, (unsigned long long)di, (unsigned long long)dm, (unsigned long long)db, (unsigned long long)sh, (unsigned long long)be, (unsigned long long)tp);
    }
    {   // [cull3 28.11] the record ledger: what the shading pass read against what was written that frame
        static uint64_t l_v[13];
        const uint64_t v2[13] = {atomic_load(&c_l_frames), atomic_load(&c_l_reads), atomic_load(&c_l_kern), atomic_load(&c_l_gs), atomic_load(&c_l_never), atomic_load(&c_l_skew),
                                 atomic_load(&c_l_other_ib), atomic_load(&c_l_other), atomic_load(&c_l_ind), atomic_load(&c_l_full), atomic_load(&c_asm), atomic_load(&c_asm_tris), atomic_load(&c_l_twice)};
        uint64_t dv[13]; for (int i = 0; i < 13; i++) { dv[i] = v2[i] - l_v[i]; l_v[i] = v2[i]; }
        const double lf = dv[0] ? (double)dv[0] : 1.0;
        const uint64_t bad = dv[4] + dv[6] + atomic_load(&c_ctx_out) + atomic_load(&c_wide);
        LOG("%s[vkn] ncull records/10s [cull3]: frames checked %llu; a frame: shading reads of the kernel's record pairs %.1f - written by the kernel %.1f, by a culling GS "
            "that stayed %.1f, NEVER WRITTEN %.1f (of them written in a neighbouring frame %.1f), read with another index buffer / size %.1f; other indirect draws %.1f "
            "(all indirect %.1f), log full %llu; records fed by more than one draw a frame %.1f (the multi line above counts one recording); strips / fans assembled into lists %.1f (%.1f triangles); since start: record words at the note - instanceCount not 1 %llu, "
            "baseVertex not 0 %llu, baseInstance not 0 %llu; pre-pass draws of recorders past the table %llu; u32 lists past 16 bits (CULL=2) %llu; identity packets list-checked %llu",
            bad ? RED : "", (unsigned long long)dv[0], dv[1] / lf, dv[2] / lf, dv[3] / lf, dv[4] / lf, dv[5] / lf, dv[6] / f, dv[7] / f, dv[8] / f, (unsigned long long)dv[9], dv[12] / f,
            dv[10] / f, dv[11] / f, (unsigned long long)atomic_load(&c_rec_odd), (unsigned long long)atomic_load(&c_rec_bv), (unsigned long long)atomic_load(&c_rec_bi),
            (unsigned long long)atomic_load(&c_ctx_out), (unsigned long long)atomic_load(&c_wide), (unsigned long long)atomic_load(&c_v_id));
        // [cull4 28.11] our shading loop's record reads, those outside every fed pair (in NEVER WRITTEN above), the safety latch
        static uint64_t l_s[4];
        const uint64_t s2[4] = {atomic_load(&c_site), atomic_load(&c_l_unfed), atomic_load(&c_full_draws), atomic_load(&c_full_at)};
        uint64_t ds[4]; for (int i = 0; i < 4; i++) { ds[i] = s2[i] - l_s[i]; l_s[i] = s2[i]; }
        const int full = atomic_load(&g_full);
        if (ds[0] || ds[1] || ds[2] || ds[3] || full)
            LOG("%s[vkn] ncull safety/10s [cull4]: our shading loop's record reads %.1f a frame, of them fed by no pre-pass packet / culling GS (NEVER WRITTEN) %llu; "
                "frames with records nobody wrote %llu since start; DM_VK_NATIVE_CULL_SAFE=%d: %s (full-list draws a frame: our loop %.1f, the twin of W_DrawInd %.1f)",
                ds[1] || full ? RED : "", ds[0] / f, (unsigned long long)ds[1], (unsigned long long)atomic_load(&c_l_gapf), g_safe,
                full ? "LATCHED - the six sites draw the full lists (fwd_direct's form)" : g_mode == 1 && g_safe ? "armed (3 frames with gaps latch it)" : "report only",
                ds[2] / f, ds[3] / f);
    }
    if (g_mode == 2) {
        src_age();   // [cull6] pending reads whose frame passed: fed in another frame
        const uint64_t mis = atomic_load(&c_v_mis), cov = atomic_load(&c_v_cover), fru = atomic_load(&c_v_frust);
        const uint64_t lmis = atomic_load(&c_v_list);
        LOG("%s[vkn] ncull verify/10s [3.15б]: since start packets %llu (%llu triangles, 1 in %d), kernel vs reference %llu differing (+ %llu on a threshold), culled as small but "
            "covering a pixel centre %llu, culled by the out-codes but inside Vulkan's clip volume %llu, samples skipped %llu; [fix 27.11] lists as the shading draw reads them: "
            "packets checked %llu, KEPT TRIANGLES MISSING %llu, records fed by other batches too (not checked) %llu", mis || cov || fru || lmis ? RED : "",
            (unsigned long long)atomic_load(&c_v_pk), (unsigned long long)atomic_load(&c_v_tris), g_every, (unsigned long long)mis, (unsigned long long)atomic_load(&c_v_edge),
            (unsigned long long)cov, (unsigned long long)fru, (unsigned long long)atomic_load(&c_v_skip), (unsigned long long)atomic_load(&c_v_list_pk), (unsigned long long)lmis,
            (unsigned long long)atomic_load(&c_v_list_skip));
        const uint64_t so = atomic_load(&c_s_other), sv = atomic_load(&c_s_vb_no);
        LOG("%s[vkn] ncull surfaces/10s [cull5]: since start shading draws of the kernel's records checked %llu (1 in %d): the record's pre-pass list is the surface's own - "
            "same address %llu, same content %llu; ANOTHER SURFACE'S LIST %llu; same count but a list the CPU cannot read %llu; no packet fed it %llu, fed in another frame %llu; "
            "the pre-pass position stream among the surface's vertex ranges: yes %llu, NO %llu", so ? RED : "", (unsigned long long)atomic_load(&c_s_chk), g_every,
            (unsigned long long)atomic_load(&c_s_addr), (unsigned long long)atomic_load(&c_s_content), (unsigned long long)so, (unsigned long long)atomic_load(&c_s_unread),
            (unsigned long long)atomic_load(&c_s_nosrc), (unsigned long long)atomic_load(&c_s_old), (unsigned long long)atomic_load(&c_s_vb_yes), (unsigned long long)sv);
        LOG("[vkn] ncull surfaces/10s [cull6]: of the checked draws recorded BEFORE the pre-pass draw that fed their record (OPAQUE's thread ahead; checked at that note) %llu, "
            "a record read twice before its feed %llu", (unsigned long long)atomic_load(&c_s_later), (unsigned long long)atomic_load(&c_s_twice));
        const uint64_t pc = atomic_load(&c_p_changed), pz = atomic_load(&c_p_zero_ch), pn = atomic_load(&c_p_cpu_nz);
        LOG("%s[vkn] ncull drawn records/10s [cull6]: since start the records sampled shading draws read (1 in %d): seen %llu, copied after their pass %llu (no pass end %llu, "
            "no pool piece %llu); as the GPU left them: firstIndex as at the draw %llu, CHANGED %llu (the CPU rewrote the record before the GPU drew it), count 0 %llu (of the "
            "changed %llu), instanceCount not 1 %llu, copy not done at the check %llu; a count on the CPU at the draw (an earlier GPU use after the CPU's reset) %llu",
            pc || pn ? RED : "", g_every, (unsigned long long)atomic_load(&c_p_seen), (unsigned long long)atomic_load(&c_p_copied), (unsigned long long)atomic_load(&c_p_nopass),
            (unsigned long long)atomic_load(&c_p_nopiece), (unsigned long long)atomic_load(&c_p_same), (unsigned long long)pc, (unsigned long long)atomic_load(&c_p_zero),
            (unsigned long long)pz, (unsigned long long)atomic_load(&c_p_odd), (unsigned long long)atomic_load(&c_p_undone), (unsigned long long)pn);
        s1_census();   // [cull7 28.11]
    }
}
uint64_t etr_vkn_ncull_stat(const char *nm) {
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {
        {"noted", &c_noted}, {"tris", &c_tris}, {"disp", &c_disp}, {"wg", &c_wg}, {"flush_pass", &c_flush[ETR_NC_W_PASS]}, {"flush_ind", &c_flush[ETR_NC_W_INDIRECT]},
        {"flush_end", &c_flush[ETR_NC_W_END]}, {"id_vs", &c_ident[ETR_NC_I_VS]}, {"id_fmt", &c_ident[ETR_NC_I_FMT]}, {"id_inst", &c_ident[ETR_NC_I_INST]},
        {"id_vtx", &c_ident[ETR_NC_I_VTX]}, {"id_stride", &c_ident[ETR_NC_I_STRIDE]}, {"id_rows", &c_ident[ETR_NC_I_ROWS]}, {"id_affine", &c_ident[ETR_NC_I_AFFINE]}, {"tested", &c_tested}, {"pc_hit", &c_pc_hit}, {"lost_rec", &c_lost[ETR_NC_L_REC]}, {"lost_s1", &c_lost[ETR_NC_L_S1]}, {"lost_room", &c_lost[ETR_NC_L_ROOM]},
        {"idx_copy", &c_idx_copy}, {"skip0", &c_skip0}, {"rec_nz", &c_rec_nz}, {"v_pk", &c_v_pk}, {"v_mis", &c_v_mis}, {"v_cover", &c_v_cover}, {"v_skip", &c_v_skip},
        {"v_list", &c_v_list}, {"v_list_pk", &c_v_list_pk}, {"v_list_skip", &c_v_list_skip}, {"s1_short", &c_s1_short}, {"s1_beyond", &c_s1_beyond}, {"topo", &c_topo},
        {"multi", &c_multi}, {"draw_ib", &c_draw_ib}, {"draw_ib_moved", &c_draw_ib_moved}, {"draw_ib_bad", &c_draw_ib_bad},   // [3.15б fix]
        {"l_frames", &c_l_frames}, {"l_reads", &c_l_reads}, {"l_kern", &c_l_kern}, {"l_gs", &c_l_gs}, {"l_never", &c_l_never}, {"l_skew", &c_l_skew},
        {"l_twice", &c_l_twice}, {"l_other_ib", &c_l_other_ib}, {"l_other", &c_l_other}, {"l_ind", &c_l_ind}, {"asm", &c_asm}, {"asm_tris", &c_asm_tris}, {"rec_bv", &c_rec_bv},
        {"rec_bi", &c_rec_bi}, {"ctx_out", &c_ctx_out}, {"wide", &c_wide}, {"v_id", &c_v_id},   // [cull3 28.11]
        {"site", &c_site}, {"full_draws", &c_full_draws}, {"full_at", &c_full_at}, {"l_unfed", &c_l_unfed}, {"l_gapf", &c_l_gapf},   // [cull4 28.11]
        {"s_chk", &c_s_chk}, {"s_addr", &c_s_addr}, {"s_content", &c_s_content}, {"s_other", &c_s_other}, {"s_vb_yes", &c_s_vb_yes}, {"s_vb_no", &c_s_vb_no},
        {"s_nosrc", &c_s_nosrc}, {"s_old", &c_s_old}, {"s_unread", &c_s_unread},   // [cull5 28.11]
        {"s_later", &c_s_later}, {"s_twice", &c_s_twice}, {"p_seen", &c_p_seen}, {"p_copied", &c_p_copied}, {"p_same", &c_p_same}, {"p_changed", &c_p_changed},
        {"p_zero", &c_p_zero}, {"p_zero_ch", &c_p_zero_ch}, {"p_odd", &c_p_odd}, {"p_undone", &c_p_undone}, {"p_nopass", &c_p_nopass}, {"p_nopiece", &c_p_nopiece},
        {"p_cpu_nz", &c_p_cpu_nz},   // [cull6 28.11]
        {"k_taken", &c_k_taken}, {"k_lost", &c_k_lost}, {"k_kelse", &c_k_kelse}, {"k_fk", &c_k_fk}, {"k_fk_d", &c_k_fk_d}, {"k_pg", &c_k_pg}, {"k_self", &c_k_self},
        {"k_undone", &c_k_undone}, {"w_seen", &c_w_seen}, {"w_nowin", &c_w_nowin}, {"w_pair", &c_w_pair}, {"w_nok", &c_w_nok}, {"w_undone", &c_w_undone},
        {"w_recdiff", &c_w_recdiff}, {"w_bound", &c_w_bound}, {"w_changed", &c_w_changed}, {"w_chg_ix", &c_w_chg_ix}, {"w_fs", &c_w_fs}, {"w_fs_t", &c_w_fs_t},
        {"w_over", &c_w_over}, {"w_cut", &c_w_cut}, {"w_exact", &c_w_exact}, {"w_perm", &c_w_perm}, {"w_ok", &c_w_ok}};   // [cull7 28.11]
    if (!strcmp(nm, "full")) return (uint64_t)atomic_load(&g_full);
    static const struct { const char *n; int k; } h[] = {{"noted", H_NOTED}, {"tris", H_TRIS}, {"tested", H_TESTED}, {"pc_hit", H_PCHIT}, {"small", H_SMALL}, {"small_t", H_SMALL_T}};   // [cullperf]
    for (unsigned i = 0; i < sizeof h / sizeof *h; i++) if (!strcmp(h[i].n, nm)) return hsum(h[i].k);
    if (!strcmp(nm, "chunks_flush")) return atomic_load(&c_cf);
    if (!strcmp(nm, "chunks_disp")) return atomic_load(&c_cf_disp);
    if (!strcmp(nm, "pw_pk")) return atomic_load(&c_pw_pk);
    if (!strcmp(nm, "pw_fr")) return atomic_load(&c_pw_fr);
    if (!strcmp(nm, "pw_all")) return atomic_load(&c_pw_all);
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, nm)) return atomic_load(t[i].c);
    return 0;
}
void etr_vkn_ncull_test_safe(int on) { g_safe = on; }
void etr_vkn_ncull_test_cfg(int tests, int min, int par, int bar) { g_tests = tests & 7; g_min = min; g_par = par; g_bar = bar; }   // [cullperf 29.11]
void etr_vkn_ncull_test_every(int n) { g_every = n > 0 ? n : 1; }   // [cull5 28.11]
void etr_vkn_ncull_test_s1every(int n) { g_s1every = n > 0 ? n : 1; }   // [cull7 28.11]
void etr_vkn_ncull_test_s1check(void) {   // [cull7 28.11] host tests: the shading parts checked now (the mock's copies are done at once), the K ring self-checked
    for (int i = 0; i < CTXN; i++) for (int k = 0; k < g_c[i].np; k++) probe_check(&g_c[i].p[k]);
    pthread_mutex_lock(&g_k_mu); for (int i = 0; i < KN; i++) if (g_ke[i].gen && !g_ke[i].self) k_self(&g_ke[i]); pthread_mutex_unlock(&g_k_mu);
}
void etr_vkn_ncull_test_reset(int mode, int writer) {
    g_inst = 1; g_mode = mode; g_writer = writer;
    for (int i = 0; i < CTXN; i++) { g_c[i].npk = g_c[i].nwg = g_c[i].nk = 0; g_c[i].nic = 0; g_c[i].nicref = 0; g_c[i].cb = VK_NULL_HANDLE; g_c[i].serial = 0; g_c[i].s1_addr = 0; g_c[i].vtick = 0; free(g_c[i].rs); g_c[i].rs = NULL; g_c[i].nq = 0; g_c[i].ptick = 0; for (int k = 0; k < NPART; k++) g_c[i].p[k].npr = 0; }
    c_noted = c_tris = c_disp = c_wg = c_skip0 = c_rec_nz = c_rec_odd = c_idx_copy = c_idx_copy_b = 0;
    c_v_pk = c_v_tris = c_v_mis = c_v_edge = c_v_cover = c_v_frust = c_v_skip = 0;
    c_v_list = c_v_list_pk = c_v_list_skip = c_s1_short = c_s1_beyond = c_topo = 0; g_s1_short_told = g_topo_told = 0;   // [3.15б fix]
    c_draw_ib = c_draw_ib_moved = c_draw_ib_bad = c_multi = 0; for (int i = 0; i < NREG; i++) g_reg[i].s0 = 0;
    etr_vkn_ncull_ledger_flush();   // [cull3 28.11]
    c_l_frames = c_l_reads = c_l_kern = c_l_gs = c_l_never = c_l_skew = c_l_other_ib = c_l_other = c_l_ind = c_l_full = c_l_twice = 0; g_l_told = g_l_ib_told = 0;
    c_asm = c_asm_tris = c_rec_bv = c_rec_bi = c_ctx_out = c_wide = c_wide_told = c_v_id = 0;
    c_site = c_full_draws = c_full_at = c_l_unfed = c_l_gapf = g_full_fid = 0; g_full = 0; g_u_told = 0;   // [cull4 28.11]
    c_s_chk = c_s_addr = c_s_content = c_s_other = c_s_vb_yes = c_s_vb_no = c_s_nosrc = c_s_old = c_s_unread = c_s_tick = c_s_later = c_s_twice = 0; g_s_told = 0;
    for (int i = 0; i < CTXN; i++) kq_drop(&g_c[i]);   // [cull7 28.11]
    pthread_mutex_lock(&g_k_mu); for (int i = 0; i < KN; i++) { free(g_ke[i].keys); free(g_ke[i].raw); memset(&g_ke[i], 0, sizeof g_ke[i]); } g_kgen = 0; pthread_mutex_unlock(&g_k_mu);
    c_k_taken = c_k_lost = c_k_kelse = c_k_fk = c_k_fk_d = c_k_pg = c_k_self = c_k_undone = 0; g_w_told = 0;
    c_w_seen = c_w_nowin = c_w_pair = c_w_nok = c_w_undone = c_w_recdiff = c_w_bound = c_w_changed = c_w_chg_ix = c_w_fs = c_w_fs_t = c_w_over = c_w_cut = c_w_exact = c_w_perm = c_w_ok = 0;
    c_p_seen = c_p_copied = c_p_same = c_p_changed = c_p_zero = c_p_zero_ch = c_p_odd = c_p_undone = c_p_nopass = c_p_nopiece = c_p_cpu_nz = 0; g_p_told = 0; if (g_src) memset(g_src, 0, (size_t)LREG * 16384 * sizeof *g_src);   // [cull5] [cull6]
    for (int i = 0; i < ETR_NC_I_N; i++) c_ident[i] = 0;
    c_tested = 0;
    for (int i = 0; i < CTXN; i++) for (int k = 0; k < H_N; k++) atomic_store(&g_c[i].h[k], 0);   // [cullperf]
    c_sh_direct = c_cf = c_cf_disp = c_pw_pk = c_pw_t = c_pw_fr = c_pw_fr_t = c_pw_all = c_pw_all_t = 0;
    for (int i = 0; i < ETR_NC_L_N; i++) c_lost[i] = c_lost_told[i] = 0;
    for (int i = 0; i < ETR_NC_W_N; i++) c_flush[i] = 0;
}
#endif
