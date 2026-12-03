// [ETERNAL route B 4.3 27.11] BC textures on a device that cannot sample BC: the route at creation and the GPU fill (hle_etr_vkn_bc.h).
#ifdef DM_GAME_ETERNAL
#include "dm.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_bcgpu.h"
#include "../gfx/vkn/vkn_acache.h"   // [acache 3.12] the lazy ASTC cache (KB TEX-27)
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_mtf.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/tex/nvn_deswizzle.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_policy.h"
#include "hle_etr_vkn_bc.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
static _Atomic uint64_t c_asked, c_hidden, c_pick[3], c_fill[3], c_fbytes[3], c_rjob, c_rstage, c_rrec, c_rgeom, c_pending, c_done;
static atomic_int g_red, g_sim_nobc = -1;

static int is_bc(VkFormat f) { return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK; }
static int rgba8_family(uint32_t nvn) { return (nvn >= 0x41 && nvn <= 0x48) || nvn == 0x4d || nvn == 0x4e; }   // = vkn_bcgpu.c rgba8_fmt
// [bcx 3.12] = vkn_bcgpu.c bc_class >= 0: the formats the GPU route decodes (BC4 / BC5 UNORM -> R8 / RG8, BC6H -> RGBA16F, as the CPU route)
static int gpu_family(uint32_t nvn) { return rgba8_family(nvn) || nvn == 0x49 || nvn == 0x4b || nvn == 0x4f || nvn == 0x50; }
static VkFormat dec_format(uint32_t nvn, int srgb) {
    return nvn == 0x49 ? VK_FORMAT_R8_UNORM : nvn == 0x4b ? VK_FORMAT_R8G8_UNORM : nvn == 0x4f || nvn == 0x50 ? VK_FORMAT_R16G16B16A16_SFLOAT : srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
}
int etr_vkn_bc_hidden(VkFormat f) {
    if (!is_bc(f)) return 0;
    atomic_fetch_add_explicit(&c_asked, 1, RLX);
    int s = atomic_load_explicit(&g_sim_nobc, RLX);
    if (s < 0) { s = vkn_policy_sim_nobc(getenv("DM_GFX_SIM_GPU")) && etr_vkn_mode() == VKN_NATIVE; atomic_store(&g_sim_nobc, s); }   // (the old token `nobc`)
    const int h = etr_vkn_pol_lacksv(VKN_MODEL_NOBC) || s;
    if (h) atomic_fetch_add_explicit(&c_hidden, 1, RLX);
    return h;
}
VkFormat etr_vkn_bc_pick(const nvn_texdesc *d, uint32_t layers, int storage, VkFormat cpu_fmt, int *route) {
    int r = ETR_BC_CPU, why = 0; VkFormat f = cpu_fmt;
    const uint32_t nvn = (uint32_t)d->format;
    const int g = vkn_bcgpu_route(nvn, (uint32_t)d->target, d->width ? (uint32_t)d->width : 1, d->height ? (uint32_t)d->height : 1, d->levels ? (uint32_t)d->levels : 1,
                                  layers ? layers : 1, d->samples > 1 ? (uint32_t)d->samples : 1, storage, &why);
    if (g == VKN_BCG_ASTC) { r = ETR_BC_ASTC; f = vkn_bcgpu_format(nvn, VKN_BCG_ASTC); }
    else if (g == VKN_BCG_RGBA8) { r = ETR_BC_RGBA8; f = vkn_bcgpu_format(nvn, VKN_BCG_RGBA8); }
    if (f == VK_FORMAT_UNDEFINED) { r = ETR_BC_CPU; f = cpu_fmt; }
    atomic_fetch_add_explicit(&c_pick[r], 1, RLX);
    if (route) *route = r;
    return f;
}

// ---------------------------------------------------------------- jobs in flight (freed when the GPU finished their submission)
// [acache 3.12] a keyed job (an ASTC fill the cache missed, or every keyed fill at DM_GFX_BC_ASTC_CACHE=2) carries its key, the ASTC bytes
// it writes and, at =2, the entry's bytes to compare with (vref)
typedef struct { uint64_t serial; vkn_bcg_job *j; vkn_acache_key key; uint64_t n; uint8_t *vref; int keyed; } bc_pend;
static bc_pend *g_pend; static uint32_t g_ph, g_pt, g_pcap; static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_hit, c_hit_bytes, c_keyed, c_cache_put, c_cache_lost;
static void rb_done(void *ctx) { vkn_block *b = ctx; vkn_block_free(b); free(b); }   // (the writer wrote the read-back; the GPU finished long ago)
static void cache_done(bc_pend *p) {   // the GPU finished p's submission: its read-back goes to the cache (or is compared, =2)
    vkn_block *b = malloc(sizeof *b); uint64_t n = 0;
    if (!b || vkn_bcgpu_job_take_readback(p->j, b, &n)) { free(b); atomic_fetch_add_explicit(&c_cache_lost, 1, RLX); return; }   // (no read-back staging)
    if (n != p->n) { vkn_block_free(b); free(b); atomic_fetch_add_explicit(&c_cache_lost, 1, RLX); return; }
    if (p->vref) {
        const int eq = !memcmp(b->cpu, p->vref, (size_t)n);
        vkn_acache_verified(eq);
        static atomic_int told;
        if (!eq && atomic_fetch_add(&told, 1) < 8) {
            uint64_t i = 0; while (i < n && ((const uint8_t *)b->cpu)[i] == p->vref[i]) i++;
            LOG(RED "[vkn] bc astc cache verify: entry %016llx (format %#x %ux%u) differs from the GPU result at byte %llu of %llu",
                (unsigned long long)p->key.h0, p->key.nvn, p->key.w, p->key.h, (unsigned long long)i, (unsigned long long)n);
        }
        vkn_block_free(b); free(b);
        return;
    }
    if (vkn_acache_put(&p->key, b->cpu, n, rb_done, b)) atomic_fetch_add_explicit(&c_cache_put, 1, RLX);
}
static void pend_push(const bc_pend *pe) {
    pthread_mutex_lock(&g_pmu);
    if (g_pt - g_ph == g_pcap) {
        const uint32_t nc = g_pcap ? g_pcap * 2 : 64; bc_pend *n = malloc(sizeof *n * nc);
        if (!n) { pthread_mutex_unlock(&g_pmu); vkn_mtf_wait(pe->serial, 100000000ull); vkn_bcgpu_job_free(pe->j); free(pe->vref); atomic_fetch_add_explicit(&c_done, 1, RLX); return; }
        for (uint32_t i = 0; i < g_pt - g_ph; i++) n[i] = g_pend[(g_ph + i) % g_pcap];
        g_pt -= g_ph; g_ph = 0; free(g_pend); g_pend = n; g_pcap = nc;
    }
    g_pend[g_pt++ % g_pcap] = *pe;
    atomic_fetch_add_explicit(&c_pending, 1, RLX);
    pthread_mutex_unlock(&g_pmu);
}
void etr_vkn_bc_reap(void) {
    for (;;) {
        pthread_mutex_lock(&g_pmu);
        if (g_ph == g_pt || !vkn_mtf_done(g_pend[g_ph % g_pcap].serial)) { pthread_mutex_unlock(&g_pmu); return; }
        bc_pend p = g_pend[g_ph++ % g_pcap];
        pthread_mutex_unlock(&g_pmu);
        if (p.keyed) cache_done(&p);   // [acache 3.12]
        vkn_bcgpu_job_free(p.j);   // (its staging block retired: vkn_retire_block)
        free(p.vref);
        atomic_fetch_sub_explicit(&c_pending, 1, RLX); atomic_fetch_add_explicit(&c_done, 1, RLX);
    }
}

// ---------------------------------------------------------------- the fill
typedef struct { VkImage img; uint32_t levels, layers; VkImageLayout rest; vkn_bcg_job *j; } bc_rec;
enum { ANY_READ = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
       ANY_WRITE = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
static void ibar(VkCommandBuffer cb, const bc_rec *a, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
    const VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = a->img,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, a->levels, 0, a->layers}};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}
static void rec_fn(VkCommandBuffer cb, void *arg) {   // (inside vkn_mtf_prologue: the frame queue's lock is held)
    const bc_rec *a = arg;
    ibar(cb, a, a->rest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ANY_WRITE, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkn_bcgpu_job_record(cb, a->j, a->img);   // (full barriers around its scratch; copies into TRANSFER_DST_OPTIMAL)
    ibar(cb, a, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, a->rest, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
}
static uint32_t mipd(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }
static int refuse(_Atomic uint64_t *c, const etr_tf_tex *t, unsigned level, unsigned layer, const char *why, int astc) {
    atomic_fetch_add_explicit(c, 1, RLX);
    if (astc && atomic_fetch_add(&g_red, 1) < 8)
        LOG(RED "[vkn] bc (4.3): texture #%llu (format %#x %ux%u, level %u layer %u) ASTC 4x4 fill refused: %s - the subresource keeps what it had",
            (unsigned long long)t->serial, t->d.format, t->d.width, t->d.height, level, layer, why);
    return astc ? 0 : -1;
}
int etr_vkn_bc_fill(const etr_tf_tex *t, unsigned level, unsigned layer, uint64_t *bytes) {
    if (bytes) *bytes = 0;
    if (!t || !t->img || t->sub != ETR_TF_SUB_BC) return -1;
    etr_vkn_bc_reap();
    const vkn_img *im = t->img; const uint32_t nvn = (uint32_t)t->d.format;
    const int astc = t->vf == VK_FORMAT_ASTC_4x4_UNORM_BLOCK || t->vf == VK_FORMAT_ASTC_4x4_SRGB_BLOCK || t->vf == VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK;
    const int rgba = t->vf == dec_format(nvn, 0) || t->vf == dec_format(nvn, 1);   // [bcx 3.12] (BC4 / BC5 / BC6H: R8 / RG8 / RGBA16F)
    if (!gpu_family(nvn) || (!astc && !rgba)) { atomic_fetch_add_explicit(&c_fill[ETR_BC_CPU], 1, RLX); return -1; }   // BC4 / BC5 SNORM: the CPU decodes
    const int tg = t->d.target;
    if (im->d.type != VK_IMAGE_TYPE_2D || !(tg == 1 || tg == 4 || tg == 8 || tg == 9)) {   // (vkn_bcgpu_route's shapes)
        if (!astc) { atomic_fetch_add_explicit(&c_fill[ETR_BC_CPU], 1, RLX); return -1; }
        return refuse(&c_rgeom, t, level, layer, "not a 2D shape", 1);
    }
    vkn_bcg_job *j = vkn_bcgpu_job_new(nvn, astc ? VKN_BCG_ASTC : VKN_BCG_RGBA8);
    if (!j) { if (!astc) atomic_fetch_add_explicit(&c_fill[ETR_BC_CPU], 1, RLX); return astc ? refuse(&c_rjob, t, level, layer, "no decode pipeline / encoder", 1) : -1; }
    // the BC blocks of the subresource in tight rows (bx blocks a row, by rows): de-swizzled from the storage now (the snapshot)
    const uint32_t w = mipd(im->d.w, level), h = mipd(im->d.h, level), bx = (w + 3) / 4, by = (h + 3) / 4, bb = (nvn == 0x41 || nvn == 0x42 || nvn == 0x45 || nvn == 0x46 || nvn == 0x49) ? 8 : 16;
    const uint32_t row = bx * bb;
    uint8_t *raw = malloc((size_t)row * by);
    int bad = !raw;
    if (!bad && (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR)) {
        const uint32_t al = (t->d.flags & 0x40) ? 128 : 32; const uint64_t stride = t->d.stride ? t->d.stride : ((uint64_t)row + al - 1) / al * al;
        if (level || layer || stride < row || stride * (by - 1) + row > t->size) bad = 1;
        else for (uint32_t y = 0; y < by; y++) memcpy(raw + (size_t)y * row, t->mem + y * stride, row);
    } else if (!bad) {
        uint32_t rb, rows, slices, bpb; uint64_t base; unsigned th, td;
        const uint64_t lo = nvn_tex_level_offset(&t->d, level), hi = nvn_tex_level_offset(&t->d, level + 1);
        if (nvn_deswizzle_geom(&t->d, level, layer, &rb, &rows, &slices, &base, &th, &td, &bpb) || rb != row || rows != by || slices != 1 || base >= t->size || hi <= lo) bad = 1;
        else {
            const uint64_t span = base + (hi - lo) > t->size ? t->size - base : hi - lo; const uint8_t *src = t->mem + base;
            for (uint32_t y = 0; y < by; y++)
                for (uint32_t x = 0; x < row; x += 16) {
                    const uint32_t k = row - x < 16 ? row - x : 16; const uint64_t at = nvn_bl_offset(x, y, 0, row, rows, th, td);
                    if (at + k <= span) memcpy(raw + (size_t)y * row + x, src + at, k); else memset(raw + (size_t)y * row + x, 0, k);   // (beyond the storage: zero)
                }
        }
    }
    if (bad) { free(raw); vkn_bcgpu_job_free(j); return refuse(&c_rgeom, t, level, layer, "geometry / memory", astc); }
    // [acache 3.12] the lazy ASTC cache (vkn_acache.h): the key is the BC blocks the encoder would read; a hit uploads the stored ASTC
    // blocks (a ready job: no decode, no encode); a miss marks the job for a read-back that goes to the cache after the GPU finished
    bc_pend pe; memset(&pe, 0, sizeof pe);
    int hit = 0, added = 0;
    const uint64_t an = (uint64_t)bx * by * 16;
    const int cm = astc ? vkn_acache_mode() : 0;
    const uint32_t code = cm ? vkn_bcgpu_code(nvn) : 0;
    if (code) {
        vkn_acache_key_of(&pe.key, raw, (uint64_t)row * by, nvn, w, h, code); pe.keyed = 1; pe.n = an;
        atomic_fetch_add_explicit(&c_keyed, 1, RLX);
        if (vkn_acache_has(&pe.key)) {
            if (cm == 2) { pe.vref = malloc((size_t)an); if (pe.vref && vkn_acache_get(&pe.key, pe.vref, an) != 1) { free(pe.vref); pe.vref = NULL; } }
            else {
                vkn_bcg_job *rj = vkn_bcgpu_job_new_ready(nvn);
                void *dst = rj ? vkn_bcgpu_job_ready_buf(rj, level, layer, w, h) : NULL;   // (malloc: cacheable, PERF-X15)
                if (dst && vkn_acache_get(&pe.key, dst, an) == 1) { vkn_bcgpu_job_free(j); j = rj; pe.keyed = 0; hit = 1; }
                else vkn_bcgpu_job_free(rj);
            }
        }
    }
    if (!hit) {
        added = vkn_bcgpu_job_add(j, level, im->d.type == VK_IMAGE_TYPE_3D ? 0 : layer, 0, 0, w, h, raw, row);
        if (pe.keyed) vkn_bcgpu_job_readback(j);
    }
    free(raw);
    uint64_t sbytes = 0;
    if (added || vkn_bcgpu_job_stage(j, &sbytes)) { vkn_bcgpu_job_free(j); free(pe.vref); return refuse(&c_rstage, t, level, layer, "no staging memory / batch", astc); }
    bc_rec a = {im->img, im->d.levels, im->d.layers, vkn_rp_rest(im), j};
    if (vkn_mtf_prologue(rec_fn, &a)) { vkn_bcgpu_job_free(j); free(pe.vref); return refuse(&c_rrec, t, level, layer, "frame prologue refused", astc); }
    if (hit) { atomic_fetch_add_explicit(&c_hit, 1, RLX); atomic_fetch_add_explicit(&c_hit_bytes, an, RLX); }
    pe.serial = vkn_mtf_queued() + 1; pe.j = j;   // (the serial AFTER recording: the submission that carries the prologue)
    pend_push(&pe);
    const uint64_t n = astc ? (uint64_t)bx * by * 16 : (uint64_t)w * h * (nvn == 0x49 ? 1 : nvn == 0x4b ? 2 : nvn == 0x4f || nvn == 0x50 ? 8 : 4);
    const int r = astc ? ETR_BC_ASTC : ETR_BC_RGBA8;
    atomic_fetch_add_explicit(&c_fill[r], 1, RLX); atomic_fetch_add_explicit(&c_fbytes[r], n, RLX);
    if (bytes) *bytes = n;
    return 1;
}

// ---------------------------------------------------------------- census, stats
void etr_vkn_bc_stats(etr_bc_stats *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->asked = atomic_load(&c_asked); s->hidden = atomic_load(&c_hidden);
    for (int i = 0; i < 3; i++) { s->picked[i] = atomic_load(&c_pick[i]); s->fills[i] = atomic_load(&c_fill[i]); s->fill_bytes[i] = atomic_load(&c_fbytes[i]); }
    s->refused_job = atomic_load(&c_rjob); s->refused_stage = atomic_load(&c_rstage); s->refused_rec = atomic_load(&c_rrec); s->refused_geom = atomic_load(&c_rgeom);
    s->pending = atomic_load(&c_pending); s->done = atomic_load(&c_done);
    s->cache_hits = atomic_load(&c_hit); s->cache_hit_bytes = atomic_load(&c_hit_bytes); s->cache_keyed = atomic_load(&c_keyed);   // [acache 3.12]
    s->cache_put = atomic_load(&c_cache_put); s->cache_lost = atomic_load(&c_cache_lost);
}
void etr_vkn_bc_census(void) {
    etr_vkn_bc_reap();
    vkn_acache_census();   // [acache 3.12] its own line when it moved
    etr_bc_stats s; etr_vkn_bc_stats(&s);
    static uint64_t last;
    const uint64_t sum = s.asked + s.fills[0] + s.fills[1] + s.fills[2] + s.refused_job + s.refused_stage + s.refused_rec + s.refused_geom + s.done;
    if (!s.asked || sum == last) return;
    last = sum;
    vkn_bcgpu_stats g; vkn_bcgpu_get_stats(&g);
    static const char *const k_why[VKN_BCGW_N] = {"DM_GFX_BC_DECODE=cpu / DM_VK_NATIVE_BCGPU=0", "no doors", "BC4/5 SNORM", "shape", "device objects", "decoder failed",
                                                  "DM_GFX_BC_ASTC_BC45=0 / _BC6H=0"};
    static const char *const k_kept[VKN_BCAK_N] = {"DM_GFX_BC_ASTC=0", "auto on Qualcomm (=1 forces)", "ASTC 4x4 features", "encoder", "family", "shape", "image properties",
                                                   "signed BC6H", "class switch =2", "no ASTC HDR"};
    char why[256] = "", kept[256] = ""; size_t o = 0, q = 0;
    for (int i = 0; i < VKN_BCGW_N; i++) if (g.why[i] && o < sizeof why) o += (size_t)snprintf(why + o, sizeof why - o, "%s%s %llu", o ? ", " : "", k_why[i], (unsigned long long)g.why[i]);
    for (int i = 0; i < VKN_BCAK_N; i++) if (g.kept[i] && q < sizeof kept) q += (size_t)snprintf(kept + q, sizeof kept - q, "%s%s %llu", q ? ", " : "", k_kept[i], (unsigned long long)g.kept[i]);
    int red = s.refused_job + s.refused_stage + s.refused_rec + s.refused_geom > 0 || g.kat_bad || g.astc_off == VKN_BCAK_ENC;
    for (int k = 1; k < VKN_BCC_N; k++) if (g.kst[k] < 0 && g.koff[k] == VKN_BCAK_ENC) red = 1;   // [bcx 3.12] a kind's encoder failed its self-test
    // [bcx 3.12] by class: route 2 (ASTC 4x4 images, their MB and what route 3 would take) and route 3 (GPU-decoded, uncompressed); kinds' verdicts
    static const char *const k_cls[VKN_BCC_N] = {"bc1-3/7", "bc4", "bc5", "bc6h"};
    char cls[400] = ""; size_t c = 0;
    for (int k = 0; k < VKN_BCC_N && c < sizeof cls; k++)
        c += (size_t)snprintf(cls + c, sizeof cls - c, "%s%s ASTC %llu (%.1f MB, uncompressed %.1f MB) decoded %llu route 2 %s", k ? "; " : "", k_cls[k], (unsigned long long)g.cls_astc[k],
                              g.cls_astc_bytes[k] / 1048576.0, g.cls_unc_bytes[k] / 1048576.0, (unsigned long long)g.cls_rgba[k],
                              g.kst[k] > 0 ? "on" : g.kst[k] < 0 ? (g.koff[k] < VKN_BCAK_N ? k_kept[g.koff[k]] : "off") : "-");
    LOG("%s[vkn] bc (4.3): BC textures %llu (hidden by the model %llu), native %llu, substituted: GPU ASTC 4x4 %llu, GPU RGBA8 %llu, CPU %llu "
        "(not GPU: %s; kept RGBA8: %s) | GPU decode %s (formats passed %#x, failed %#x), route 2 %s%s%s | fills: GPU ASTC %llu (%.1f MB), GPU RGBA8 %llu "
        "(%.1f MB), sent to the CPU decode %llu; refused: no job %llu, staging %llu, recording %llu, geometry %llu; jobs in flight %llu, done %llu | by class: %s",
        red ? RED : "", (unsigned long long)s.asked, (unsigned long long)s.hidden,
        (unsigned long long)(s.asked - (s.picked[0] + s.picked[1] + s.picked[2] < s.asked ? s.picked[0] + s.picked[1] + s.picked[2] : s.asked)),
        (unsigned long long)s.picked[ETR_BC_ASTC], (unsigned long long)s.picked[ETR_BC_RGBA8], (unsigned long long)s.picked[ETR_BC_CPU], why[0] ? why : "-", kept[0] ? kept : "-",
        g.ready > 0 ? "ready" : g.ready < 0 ? "off" : "not tried", g.kat_ok, g.kat_bad, g.astc > 0 ? "on" : g.astc < 0 ? "off" : "undecided",
        g.line[0] ? ": " : "", g.line, (unsigned long long)s.fills[ETR_BC_ASTC], s.fill_bytes[ETR_BC_ASTC] / 1048576.0, (unsigned long long)s.fills[ETR_BC_RGBA8],
        s.fill_bytes[ETR_BC_RGBA8] / 1048576.0, (unsigned long long)s.fills[ETR_BC_CPU], (unsigned long long)s.refused_job, (unsigned long long)s.refused_stage,
        (unsigned long long)s.refused_rec, (unsigned long long)s.refused_geom, (unsigned long long)s.pending, (unsigned long long)s.done, cls);
}
void etr_vkn_bc_test_reset(void) {
    atomic_store(&c_asked, 0); atomic_store(&c_hidden, 0);
    for (int i = 0; i < 3; i++) { atomic_store(&c_pick[i], 0); atomic_store(&c_fill[i], 0); atomic_store(&c_fbytes[i], 0); }
    atomic_store(&c_rjob, 0); atomic_store(&c_rstage, 0); atomic_store(&c_rrec, 0); atomic_store(&c_rgeom, 0); atomic_store(&c_done, 0);
    atomic_store(&c_hit, 0); atomic_store(&c_hit_bytes, 0); atomic_store(&c_keyed, 0); atomic_store(&c_cache_put, 0); atomic_store(&c_cache_lost, 0);
    atomic_store(&g_red, 0); atomic_store(&g_sim_nobc, -1);
}
#endif
