// [ETERNAL route B] Host test of package 2.12, the texture fill (dm/host/hle_etr_vkn_texfill.c + its signals in hle_etr_vkn_tex.c) at
// DM_VK_NATIVE=1, x86 Linux (WSL gcc), on a fake main image and the mock Vulkan with its validator, its transfer execution and the image
// content model on (dm/gfx/vkn/tests/vkn_mock_vk.h mk_img_on): every buffer -> image / image -> buffer copy of a submitted command buffer is
// executed into the mock image's texels, and the GPU de-swizzle shader (xbg_deswizzle.comp) is run on the CPU here (mk_cs_user, the same
// address math: xbg_deswizzle_math.h). The "HLE": TextureInitialize keeps tex_t, WriteTexels swizzles into the storage (nvn_swizzle),
// GetViewOffset = level offset + layer * layer size, as gfx/nvn/hle_nvn.c.
//   main     block-linear RGBA8 2D, 4 levels, by TexUpload (GetViewOffset mark, filled at the return): GPU route, byte-exact per level;
//            R8 13x7 2D array, 3 layers x 2 levels, by WriteTexels (view layer 1 + region depth 2): [3.2] GPU route, scratch pitch 16 (13-byte rows), layers 1-2 only;
//            native BC1 by TexUpload: GPU route, blocks exact; BC3 on a device without BC (RGBA8 image): CPU decode = nvn_bc_decode;
//            Bink-like LINEAR R8 100x60, stride 128, by TexUpload2: rows exact; the storage rewritten after the signal and before the submit
//            does NOT reach the image (snapshot), a second call does; 3D RGBA8 level 1 (8 slices) by FlushTexels; a cube by TexFlushOnly
//            (the engine object's [0x61] bit 1, [0x78] -> record -> texture; [2.12b] the request = {written pointer, +0x18 bytes}): all 6
//            faces; one with bit 1 clear: queued, not filled; RGB8 on a device without 3-component formats: expanded, alpha 0xff; FlushMappedRange over level 2 only (the tex
//            thread's range pass); StreamUpload with TexUpload2 nested; a GetViewOffset outside every engine function (counted, no fill);
//            two threads filling while the main thread submits (TSan); staging back to 0 after the GPU finished; the validator clean;
//            the never-filled census: one registered texture without a fill (red, named), the filled ones not;
//   stream   [2.12b] the С4/1 fast27 magenta: ASTC 5x5 / 8x6 textures of odd sizes (29x80, 160x80, 420x80, 96x96, 300x30; 3-5 levels) in a
//            VIRTUAL pool (a memfd whose pages the virtual range maps in a shuffled order, as hle_nvn.c's sparse pools), written by the
//            "stream decoder" through the PHYSICAL pages, then TexFlushOnly with the decoders' request {pointer, bytes}: every level exact
//            (the gather through the page map), a partial stream (levels 1..) fills never-filled level 0 too ([3.3b]); zero storage -> void-extent blocks, not
//            zeros (DM_VK_NATIVE_TEXFILL_ASTC0); a pointer outside the storage -> the whole texture (red); the census fallback fills a sampled
//            texture no signal reached (and turns its zero blocks into void extents), the next census reports 0; a geometry skip by site;
//   verify   DM_VK_NATIVE_TEXFILL=2: every fill read back and compared: equal; a corrupted GPU de-swizzle -> MISMATCH (red);
//   cpu      DM_VK_NATIVE_TEXFILL_GPU=0: the RGBA8 levels and an ASTC 5x5 29x80 (3 levels) on the CPU route, byte-exact;
//   off      DM_VK_NATIVE_TEXFILL=0: no fill, GetViewOffset not wrapped, images untouched;
//   fill3d   [3.2] DM_VK_NATIVE_FILL_GPU: the f36-r6a form (#35513 3D RGBA16F 256x256x102 written by WriteTexels a slice at a time) scaled to
//            a 1 MB scratch: 3D RGBA16F 64x64x40 (block 1 x 8 x 16 GOBs: slices 0-15 / 16-31 / 32-39 share blocks), 2 levels, and 3D R8
//            6x6x20 (6-byte rows): WriteTexels of one slice fills only that slice (the storage rewritten after it does not reach the
//            other slices; the old rule copied the whole level each signal), each byte = the CPU de-swizzle (nvn_swizzle's inverse);
//            a whole 1.25 MB level (TexUpload) in parts that fit the scratch (32 + 8 slices); CPU route 0; =2 every 3.2 fill read back:
//            equal, a corrupted de-swizzle -> MISMATCH (red); =0 the old routes (CPU for the level above the scratch, the whole level
//            each slice signal) give the same final image.
//   batch    [3.4] DM_VK_NATIVE_FILL_BATCH 0 / 1 / 2 and 1 with a 1 MB scratch: one TexFlushOnly / FlushMappedRange = one prologue record
//            (a 2D array 3 x 4, R8 tail levels with padded rows, a range pass), every byte exact; =0 one record a subresource; =2 every
//            item read back: equal, a corrupted de-swizzle -> MISMATCH (red); a 1 MB scratch: "scratch full", a CPU-route level between
//            batched ones ("a single fill", the order kept); two threads batching while the main one submits (TSan); the "fill time
//            (3.4)" lines at a load anchor (the test's dm_anchor_get): window, signal, thread with the anchor marks.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/syscall.h>   // [3.4] SYS_gettid (the test's anchor thread)
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/tex/nvn_deswizzle.h"
#include "../../gfx/tex/nvn_bcdec.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../hle_etr_vkn_texfill.h"
#include "../hle_etr_vkn_pool.h"   // [3.3] the virtual range of the physical-pointer test
#include "../hle_etr_vkn_rec.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vulkan/engine/xbg_deswizzle_spv.h"
typedef uint32_t uint;
#include "../../gfx/vulkan/engine/xbg_deswizzle_math.h"

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }
uint64_t nvn_dirty_event_head(void) { return 0; }
int nvn_dirty_event_read(uint64_t *cur, void *out, int max) { (void)cur; (void)out; (void)max; return 0; }
void (*nvn_dirty_fault_tap)(const void *addr, const void *uc);
const char *dm_vk_shader_directory(void) { return "/nonexistent"; }
void dm_nvn_frame_mark(void) {}
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0, CTX_N = 13, CTX_GLOBALS = 0x788ab20 };
static const uint32_t k_at[5] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const uint32_t k_words[5][4] = {{0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
                                       {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
static uint8_t *B; static uint8_t *g_ctx[CTX_N];

// ---- the GPU de-swizzle shader, run on the CPU (xbg_deswizzle.comp line by line) ----
static uint64_t g_desw_hash; static int g_desw_runs, g_desw_corrupt;
int mk_cs_user(uint64_t h, const mk_obj *set, const uint32_t pc[16], const uint32_t grid[3]) {
    if (h != g_desw_hash) return 0;
    const mk_dw *ds = mk_dw_of(set, 0), *dd = mk_dw_of(set, 1);
    const mk_obj *bs = ds ? mk_find(MK_H(ds->buf), MK_BUFFER) : NULL, *bd = dd ? mk_find(MK_H(dd->buf), MK_BUFFER) : NULL;
    if (!bs || !bd || !bs->cpu || !bd->cpu) { mk_err("de-swizzle dispatch: a binding without host memory"); return 0; }
    const uint8_t *src = (const uint8_t *)bs->cpu + ds->off; uint8_t *dst = (uint8_t *)bd->cpu + dd->off;
    const uint32_t src_off = pc[0], src_end = pc[1], row_bytes = pc[2], rows = pc[3], th = pc[4], td = pc[5], dst_off = pc[6], pitch = pc[7], segs = pc[8], total = pc[9];
    if ((uint64_t)grid[0] * grid[1] * 64 < total) mk_err("de-swizzle dispatch: grid %ux%u too small for %u pieces", grid[0], grid[1], total);
    for (uint32_t idx = 0; idx < total; idx++) {
        const uint32_t x = desw_x(idx, segs), y = desw_y(idx, segs, rows), z = desw_z(idx, segs, rows);
        const uint32_t at = src_off + desw_bl(x, y, z, row_bytes, rows, th, td);
        uint8_t v[16] = {0}; if (at + 16u <= src_end) memcpy(v, src + at, 16);
        const uint32_t n = row_bytes - x < 16 ? row_bytes - x : 16, o = dst_off + desw_dst(x, y, z, rows, pitch);
        if ((uint64_t)o + n > dd->range || at + 16u > ds->range + 16u) { mk_err("de-swizzle dispatch: outside the bound ranges"); return 0; }
        memcpy(dst + o, v, n);
    }
    if (g_desw_corrupt) { g_desw_corrupt = 0; dst[dst_off] ^= 0x5a; }
    g_desw_runs++;
    return 1;
}

// ---- the "HLE" ----
static uint8_t hle_tinit(void *t, const void *b) { memcpy(t, b, sizeof(tex_t)); ((tex_t *)t)->magic = 0x584554; return 1; }
static void hle_tfini(void *t) { ((tex_t *)t)->magic = 0; }
static uint8_t hle_tpinit(void *tp, const void *mp, ptrdiff_t off, int n) { *(dpool_t *)tp = (dpool_t){(const pool_t *)mp, off, n}; return 1; }
static void hle_treg(const void *tp, int id, const void *t, const void *v) { (void)tp; (void)id; (void)t; (void)v; }
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } view16;   // = hle_etr_vkn_tex.c etr_view16
static view16 vw(int level, int layer) { view16 v; memset(&v, 0, sizeof v); v.flags = (level >= 0 ? 1 : 0) | (layer >= 0 ? 2 : 0); v.base_level = (uint8_t)(level < 0 ? 0 : level); v.nlevels = 1; v.min_layer = (uint16_t)(layer < 0 ? 0 : layer); v.nlayers = 1; return v; }
static const uint8_t *g_wsrc; static size_t g_wpitch;   // what the "HLE" WriteTexels swizzles in (the test sets it)
static void hle_wtex(const void *t, const void *v, const void *r, const void *src) {
    const tex_t *o = t; const view16 *w = v; const NVNcopyRegion *rg = r; (void)src;
    const unsigned level = w && (w->flags & 1) ? w->base_level : 0, layer0 = w && (w->flags & 2) ? w->min_layer : 0;
    const unsigned z0 = rg ? (unsigned)rg->zoffset : 0, nz = rg && rg->depth > 0 ? (unsigned)rg->depth : 1;
    if (o->d.target == NVN_TEXTURE_TARGET_3D) return;   // [3.2] run_fill3d writes the 3D storage itself (store_level / store_slice)
    for (unsigned k = 0; k < nz; k++) nvn_swizzle(&o->d, level, layer0 + z0 + k, g_wsrc + k * g_wpitch * 4096, g_wpitch, o->mem);   // (layer k's rows at k * 4096 rows)
}
static int g_hle_ftex;
static void hle_ftex(const void *t, const void *v, const void *r) { (void)t; (void)v; (void)r; g_hle_ftex++; }
static ptrdiff_t hle_gvo(const void *t, const void *v) {
    const tex_t *o = t; const view16 *w = v;
    uint64_t off = w && (w->flags & 1) ? nvn_tex_level_offset(&o->d, w->base_level) : 0;
    if (w && (w->flags & 2)) off += (uint64_t)w->min_layer * o->L.layer_size;
    return (ptrdiff_t)off;
}
static void hle_frange(const void *p, ptrdiff_t o, size_t n) { (void)p; (void)o; (void)n; }
static uint8_t hle_mapv(void *p, int n, const void *r) { (void)p; (void)n; (void)r; return 1; }
static void hle_evsig(void *e, int m, uint32_t v) { (void)e; (void)m; (void)v; }
static void *i_tinit = (void *)hle_tinit, *i_tfini = (void *)hle_tfini, *i_tpinit = (void *)hle_tpinit, *i_treg = (void *)hle_treg, *i_wtex = (void *)hle_wtex,
            *i_ftex = (void *)hle_ftex, *i_gvo = (void *)hle_gvo, *i_frange = (void *)hle_frange, *i_mapv = (void *)hle_mapv, *i_evsig = (void *)hle_evsig;
static void resolve_all(void) {
    struct { const char *n; void **p; } r[] = {{"nvnTextureInitialize", &i_tinit}, {"nvnTextureFinalize", &i_tfini}, {"nvnTexturePoolInitialize", &i_tpinit},
        {"nvnTexturePoolRegisterTexture", &i_treg}, {"nvnTextureWriteTexels", &i_wtex}, {"nvnTextureFlushTexels", &i_ftex}, {"nvnTextureGetViewOffset", &i_gvo},
        {"nvnMemoryPoolFlushMappedRange", &i_frange}, {"nvnMemoryPoolMapVirtual", &i_mapv}, {"nvnEventSignal", &i_evsig}};
    for (unsigned k = 0; k < sizeof r / sizeof *r; k++) etr_vkn_nvn_resolved(300 + k, r[k].n, r[k].p, 1);
}
static void tinit(void *t, const tex_t *b) { CHECK(((uint8_t (*)(void *, const void *))i_tinit)(t, b) == 1); }
static void wtex(const void *t, view16 v, NVNcopyRegion r) { ((void (*)(const void *, const void *, const void *, const void *))i_wtex)(t, &v, &r, NULL); }
static void ftex(const void *t, view16 v) { NVNcopyRegion r = {0, 0, 0, 1, 1, 1}; ((void (*)(const void *, const void *, const void *))i_ftex)(t, &v, &r); }
static ptrdiff_t gvo(const void *t, view16 v) { return ((ptrdiff_t (*)(const void *, const void *))i_gvo)(t, &v); }
static void frange(const void *p, ptrdiff_t o, size_t n) { ((void (*)(const void *, ptrdiff_t, size_t))i_frange)(p, o, n); }

static void fake_main(void) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    for (int k = 0; k < 5; k++) memcpy(B + k_at[k], k_words[k], 16);
    for (int i = 0; i < CTX_N; i++) { g_ctx[i] = calloc(1, 0x998); *(uint64_t *)(B + CTX_GLOBALS + 8 * i) = (uint64_t)(uintptr_t)g_ctx[i]; }
    mk_validate_on = 1; mk_exec_xfer = 1; mk_img_on = 1; mk_ssbo_range = 1u << 27;
    mk_mem_fl[0] |= VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;   // (the scratch buffers get host backing: the mock runs the shader)
    uint64_t x = 1469598103934665603ull; for (size_t i = 0; i < sizeof xbg_deswizzle_cs / 4; i++) x = (x ^ xbg_deswizzle_cs[i]) * 1099511628211ull; g_desw_hash = x;
}
static uint8_t g_store[16 << 20] __attribute__((aligned(4096)));   // the "pool": the storage of every texture
static uint64_t g_store_at;
static tex_t mk_tex(int target, int format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, int flags, uint32_t stride, uint64_t serial) {
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = target; t.d.format = format; t.d.width = w; t.d.height = h; t.d.depth = d; t.d.levels = levels; t.d.flags = flags; t.d.stride = stride; t.serial = serial;
    nvn_tex_layout(&t.d, &t.L);
    g_store_at = (g_store_at + 511) & ~511ull; t.mem = g_store + g_store_at; g_store_at += t.L.size;
    return t;
}
static uint8_t pat(uint32_t x, uint32_t y, uint32_t z, unsigned level, unsigned layer, unsigned salt) { return (uint8_t)(x * 7 + y * 13 + z * 29 + level * 31 + layer * 37 + salt * 41 + (x >> 8) * 3); }
// a level / layer's linear bytes (row_bytes x rows x slices of the NVN format) by pat, and its geometry
static uint8_t *lin(const tex_t *t, unsigned level, unsigned layer, unsigned salt, uint32_t *row, uint32_t *rows, uint32_t *sl) {
    uint32_t bpb; uint64_t base; unsigned th, td;
    if (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) { int bw, bh; bpb = (uint32_t)nvn_fmt_bpb(t->d.format, &bw, &bh); *row = t->d.width * bpb; *rows = t->d.height; *sl = 1; }
    else CHECK(nvn_deswizzle_geom(&t->d, level, layer, row, rows, sl, &base, &th, &td, &bpb) == 0);
    uint8_t *p = malloc((size_t)*row * *rows * *sl);
    for (uint32_t z = 0; z < *sl; z++) for (uint32_t y = 0; y < *rows; y++) for (uint32_t x = 0; x < *row; x++) p[((size_t)z * *rows + y) * *row + x] = pat(x, y, z, level, layer, salt);
    return p;
}
// the engine's write of a level / layer: block-linear storage (as the pre-swizzled file data the engine memcpy's)
static void store_level(const tex_t *t, unsigned level, unsigned layer, unsigned salt) {
    uint32_t row, rows, sl; uint8_t *p = lin(t, level, layer, salt, &row, &rows, &sl);
    CHECK(nvn_swizzle(&t->d, level, layer, p, row, t->mem) == 0); free(p);
}
// our image's bytes of a subresource (the mock's model) against `want` (tight rows)
static int img_is(const void *tex, unsigned level, unsigned layer, const uint8_t *want, uint64_t n) {
    vkn_img *im = etr_vkn_tex_img(tex); if (!im) return 0;
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img); if (!o) return 0;
    pthread_mutex_lock(&mk_mu);
    uint32_t row, rows, sl; const uint64_t at = mk_img_sub(o, level, layer, &row, &rows, &sl);
    int ok = o->ipx && (uint64_t)row * rows * sl == n && at + n <= o->ipx_n && !memcmp(o->ipx + at, want, n);
    if (!ok && o->ipx && (uint64_t)row * rows * sl == n) { uint64_t i = 0; while (i < n && o->ipx[at + i] == want[i]) i++; printf("  image differs at byte %llu of %llu (level %u layer %u)\n", (unsigned long long)i, (unsigned long long)n, level, layer); }
    else if (!ok) printf("  image: %s, subresource %u bytes x %u x %u, want %llu\n", o->ipx ? "model" : "no texels", row, rows, sl, (unsigned long long)n);
    pthread_mutex_unlock(&mk_mu);
    return ok;
}
static int lvl_is(const tex_t *t, const void *obj, unsigned level, unsigned layer, unsigned salt) {
    uint32_t row, rows, sl; uint8_t *p = lin(t, level, layer, salt, &row, &rows, &sl);
    const int ok = img_is(obj, level, layer, p, (uint64_t)row * rows * sl); free(p); return ok;
}
static int img_zero(const void *tex, unsigned level, unsigned layer) {
    vkn_img *im = etr_vkn_tex_img(tex); mk_obj *o = im ? mk_obj_of((uint64_t)(uintptr_t)im->img) : NULL; if (!o) return 0;
    pthread_mutex_lock(&mk_mu); uint32_t row, rows, sl; const uint64_t at = mk_img_sub(o, level, layer, &row, &rows, &sl); int z = 1;
    for (uint64_t i = 0; o->ipx && i < (uint64_t)row * rows * sl; i++) if (o->ipx[at + i]) { z = 0; break; }
    pthread_mutex_unlock(&mk_mu); return z;
}
// one submit of the frame queue (it carries the prologue), then the GPU "finishes" it
static uint32_t g_slot;
static void submit_now(void) {
    VkCommandBuffer cb = vkn_mtf_begin(0, g_slot); g_slot ^= 1; CHECK(cb != VK_NULL_HANDLE);
    CHECK(vkn_mtf_end(0) == 0); const uint64_t s = vkn_mtf_queue(0); CHECK(s > 0); CHECK(vkn_mtf_flush() == 0); CHECK(vkn_mtf_wait(s, UINT64_MAX) == 1);
    etr_vkn_texfill_reap();
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }

// ---- engine-function originals ----
// TexUpload(tex, level, layer, salt): Map + GetViewOffset(view level / layer) + the memcpy of the pre-swizzled level
static etr_r2 o_upload(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    const tex_t *t = (const tex_t *)(uintptr_t)a0; (void)gvo(t, vw((int)a1, (int)a2));
    store_level(t, (unsigned)a1, (unsigned)a2, (unsigned)a3);
    return (etr_r2){a0, 0};
}
// TexUpload2 of a LINEAR texture (tex, src rows, row bytes): GetViewOffset + row memcpy at the NVN stride
static etr_r2 o_upload2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    const tex_t *t = (const tex_t *)(uintptr_t)a0; const uint8_t *src = (const uint8_t *)(uintptr_t)a1;
    uint8_t *dst = t->mem + gvo(t, vw(0, 0));
    for (uint32_t y = 0; y < t->d.height; y++) memcpy(dst + (size_t)y * t->d.stride, src + y * a2, a2);
    return (etr_r2){0, 0};
}
static etr_r2 o_nothing(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3; return (etr_r2){0, 0};
}
// StreamUpload: a nested TexUpload2 (a1 = the LINEAR texture, a2 its rows) and its own GetViewOffset + memcpy of texture a0 level a3
static etr_r2 o_stream(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    etr_vkn_tex_hook(ETR_TEXH_UPLOAD2)(a1, a2, ((const tex_t *)(uintptr_t)a1)->d.width, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    const tex_t *t = (const tex_t *)(uintptr_t)a0; (void)gvo(t, vw((int)a3, 0)); store_level(t, (unsigned)a3, 0, 9);
    return (etr_r2){0, 0};
}
static void upload(const void *t, unsigned level, unsigned layer, unsigned salt) { etr_vkn_tex_hook(ETR_TEXH_UPLOAD)((uint64_t)(uintptr_t)t, level, layer, salt, 0, 0, 0, 0, 0, 0, 0, 0); }
static void upload2(const void *t, const uint8_t *rows, uint32_t row_bytes) { etr_vkn_tex_hook(ETR_TEXH_UPLOAD2)((uint64_t)(uintptr_t)t, (uint64_t)(uintptr_t)rows, row_bytes, 0, 0, 0, 0, 0, 0, 0, 0, 0); }

static void setup(void) {
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); unsetenv("DM_VK_NATIVE_TEXMEM_MB");
    setenv("DM_VK_NATIVE_CREATE", "0", 1);   // [3.1] this test's fake HLE makes textures from a tex_t, not a builder: package 3.1 has etr_vkn_make_test
    setenv("DM_VK_NATIVE_NONVN", "0", 1);   // [3.4] this test's fake HLE answers the fallbacks (a buffer outside the 13 etc.): package 3.4 has etr_vkn_nonvn_test
    fake_main();
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    etr_vkn_tex_set_original(ETR_TEXH_UPLOAD, o_upload); etr_vkn_tex_set_original(ETR_TEXH_UPLOAD2, o_upload2);
    etr_vkn_tex_set_original(ETR_TEXH_STREAM, o_stream); etr_vkn_tex_set_original(ETR_TEXH_FLUSHONLY, o_nothing);
}
// ---- the textures of the main run ----
static uint8_t g_obj[16][0x80] __attribute__((aligned(16)));
static tex_t T[16];
static void *fill_worker(void *a) {   // TSan: fills of one texture while the main thread submits
    const int k = (int)(intptr_t)a;
    for (int i = 0; i < 40; i++) upload(g_obj[k], (unsigned)(i % 3), 0, (unsigned)(20 + k));
    return NULL;
}
static void run_main(void) {
    setup();
    CHECK(etr_vkn_texfill_level() == 1); CHECK(i_gvo != (void *)hle_gvo);
    // A: block-linear RGBA8 64x64, 4 levels, TexUpload per level -> GPU route
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 64, 64, 1, 4, 0, 0, 10); tinit(g_obj[0], &T[0]);
    for (unsigned l = 0; l < 4; l++) upload(g_obj[0], l, 0, 1);
    // B: R8 13x7 2D array, 3 layers, 2 levels, WriteTexels of level 1, layers 1-2 -> CPU route
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_R8, 13, 7, 3, 2, 0, 0, 11); tinit(g_obj[1], &T[1]);
    { uint32_t row, rows, sl; static uint8_t two[2 * 4096 * 16]; for (unsigned k = 0; k < 2; k++) { uint8_t *p = lin(&T[1], 1, 1 + k, 2, &row, &rows, &sl); for (uint32_t y = 0; y < rows; y++) memcpy(two + k * row * 4096 + y * row, p + y * row, row); free(p); }
      g_wsrc = two; g_wpitch = row; wtex(g_obj[1], vw(1, 1), (NVNcopyRegion){0, 0, 0, 7, 4, 2}); }
    // C: native BC1 32x32, 2 levels (the device samples BC) -> GPU route
    T[2] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x42, 32, 32, 1, 2, 0, 0, 12); tinit(g_obj[2], &T[2]);
    upload(g_obj[2], 0, 0, 3); upload(g_obj[2], 1, 0, 3);
    // D: BC3 16x16 on a device without BC: an RGBA8 image, the CPU decodes
    mk_bc = 0; T[3] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x44, 16, 16, 1, 1, 0, 0, 13); tinit(g_obj[3], &T[3]); mk_bc = 1;
    { vkn_img *im = etr_vkn_tex_img(g_obj[3]); CHECK(im && im->d.format == VK_FORMAT_R8G8B8A8_UNORM); }
    upload(g_obj[3], 0, 0, 4);
    // E: Bink-like LINEAR R8 100x60, stride 128, TexUpload2
    T[4] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_R8, 100, 60, 1, 1, NVN_TEXTURE_FLAGS_LINEAR, 128, 14); tinit(g_obj[4], &T[4]);
    static uint8_t bink[100 * 60], bink2[100 * 60]; for (int i = 0; i < 100 * 60; i++) { bink[i] = (uint8_t)(i * 3 + 1); bink2[i] = (uint8_t)(i * 5 + 7); }
    upload2(g_obj[4], bink, 100);
    memset(T[4].mem, 0xee, T[4].L.size);   // the decoder rewrites the plane after the signal, before the submit: not ours to copy
    // F: 3D RGBA8 16x16x8, 2 levels: the CPU writes level 1, FlushTexels
    T[5] = mk_tex(NVN_TEXTURE_TARGET_3D, NVN_FORMAT_RGBA8, 16, 16, 8, 2, 0, 0, 15); tinit(g_obj[5], &T[5]);
    store_level(&T[5], 1, 0, 5); ftex(g_obj[5], vw(1, -1)); CHECK(g_hle_ftex == 1);
    // G: a cube RGBA8 16x16 by TexFlushOnly (the CPU wrote all faces through a level pointer)
    T[6] = mk_tex(NVN_TEXTURE_TARGET_CUBEMAP, NVN_FORMAT_RGBA8, 16, 16, 1, 1, 0, 0, 16); tinit(g_obj[6], &T[6]);
    for (unsigned f = 0; f < 6; f++) store_level(&T[6], 0, f, 6);
    static uint8_t eng[0x100], rec[16], req[0x30], eng2[0x100];
    { void *p = g_obj[6]; memcpy(rec, &p, sizeof p); void *r = rec; memcpy(eng + 0x78, &r, sizeof r); eng[0x61] = 2;
      uint8_t *w = T[6].mem; memcpy(req, &w, sizeof w); const uint32_t n = (uint32_t)T[6].L.size; memcpy(req + 0x18, &n, 4); }   // [2.12b] {pointer, +0x18 bytes}
    etr_vkn_tex_hook(ETR_TEXH_FLUSHONLY)((uint64_t)(uintptr_t)eng, (uint64_t)(uintptr_t)req, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    etr_vkn_tex_hook(ETR_TEXH_FLUSHONLY)((uint64_t)(uintptr_t)eng2, (uint64_t)(uintptr_t)req, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);   // [0x61] bit 1 clear: the engine's queue
    // H: RGB8 8x8 on a device without 3-component formats: RGBA8, alpha = 0xff
    T[7] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x19, 8, 8, 1, 1, 0, 0, 17); tinit(g_obj[7], &T[7]);
    { vkn_img *im = etr_vkn_tex_img(g_obj[7]); CHECK(im && im->d.format == VK_FORMAT_R8G8B8A8_UNORM); }
    upload(g_obj[7], 0, 0, 7);
    // I: FlushMappedRange over level 2 of an RGBA8 32x32 x 3 levels (the tex thread's range pass)
    T[8] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 32, 32, 1, 3, 0, 0, 18); tinit(g_obj[8], &T[8]);
    store_level(&T[8], 2, 0, 8);
    static pool_t pl; pl.mem = g_store; pl.size = sizeof g_store;
    { const uint64_t l2 = nvn_tex_level_offset(&T[8].d, 2), l3 = nvn_tex_level_offset(&T[8].d, 3); frange(&pl, (ptrdiff_t)(T[8].mem - g_store + l2), (size_t)(l3 - l2)); }
    etr_vkn_texsig_tick();
    // J: a texture in the heap no signal ever names (the never-filled census); the others registered too
    T[9] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 8, 8, 1, 1, 0, 0, 19); tinit(g_obj[9], &T[9]);
    store_level(&T[9], 0, 0, 19);   // [3.3] written by a writer we do not hook (its storage holds data: the red census fallback, not "never written")
    static uint8_t tp[64];
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_tpinit)(tp, NULL, 0, 64));
    for (int k = 0; k <= 9; k++) ((void (*)(const void *, int, const void *, const void *))i_treg)(tp, k, g_obj[k], NULL);
    // K: GetViewOffset outside every engine function: counted, no fill
    (void)gvo(g_obj[9], vw(0, 0));
    etr_tf_stats s0; etr_vkn_texfill_stats(&s0);
    CHECK(s0.fills[ETR_TF_UPLOAD] == 4 + 2 + 1 + 1 && s0.fills[ETR_TF_WRITE] == 2 && s0.fills[ETR_TF_UPLOAD2] == 1 && s0.fills[ETR_TF_FLUSH] == 1 && s0.fills[ETR_TF_FLUSHONLY] == 6 && s0.fills[ETR_TF_RANGE] == 1);
    CHECK(s0.gpu == 4 + 2 + 6 + 1 + 1 + 2 && s0.cpu == 1 + 1 && s0.linear == 1 && s0.decoded == 1 && s0.expanded == 1);   // A, C, G, F, I, B x2 ([3.2] 13-byte rows: pitch 16) on the GPU; D, H on the CPU
    CHECK(s0.staging_live > 0);
    // nothing reached the images before the submit
    CHECK(img_zero(g_obj[0], 0, 0));
    submit_now();
    CHECK(g_desw_runs == 16);
    for (unsigned l = 0; l < 4; l++) CHECK(lvl_is(&T[0], g_obj[0], l, 0, 1));
    CHECK(lvl_is(&T[1], g_obj[1], 1, 1, 2) && lvl_is(&T[1], g_obj[1], 1, 2, 2)); CHECK(img_zero(g_obj[1], 1, 0) && img_zero(g_obj[1], 0, 1));
    CHECK(lvl_is(&T[2], g_obj[2], 0, 0, 3) && lvl_is(&T[2], g_obj[2], 1, 0, 3));
    { uint32_t row, rows, sl; uint8_t *bl = lin(&T[3], 0, 0, 4, &row, &rows, &sl); static uint8_t px[16 * 16 * 4];
      CHECK(nvn_bc_decode(0x44, bl, row, 16, 16, px, 16 * 4) == 0); CHECK(img_is(g_obj[3], 0, 0, px, sizeof px)); free(bl); }
    CHECK(img_is(g_obj[4], 0, 0, bink, sizeof bink));   // the snapshot: not the 0xee written after the signal
    CHECK(lvl_is(&T[5], g_obj[5], 1, 0, 5)); CHECK(img_zero(g_obj[5], 0, 0));
    for (unsigned f = 0; f < 6; f++) CHECK(lvl_is(&T[6], g_obj[6], 0, f, 6));
    { uint32_t row, rows, sl; uint8_t *p = lin(&T[7], 0, 0, 7, &row, &rows, &sl); static uint8_t px[8 * 8 * 4];
      for (int i = 0; i < 64; i++) { memcpy(px + i * 4, p + i * 3, 3); px[i * 4 + 3] = 0xff; } CHECK(img_is(g_obj[7], 0, 0, px, sizeof px)); free(p); }
    CHECK(lvl_is(&T[8], g_obj[8], 2, 0, 8)); CHECK(img_zero(g_obj[8], 0, 0) && img_zero(g_obj[8], 1, 0));
    // the second Bink frame
    upload2(g_obj[4], bink2, 100); submit_now(); CHECK(img_is(g_obj[4], 0, 0, bink2, sizeof bink2));
    // StreamUpload: the nested TexUpload2 fills at its own return, StreamUpload's GetViewOffset at the outer return
    etr_vkn_tex_hook(ETR_TEXH_STREAM)((uint64_t)(uintptr_t)g_obj[8], (uint64_t)(uintptr_t)g_obj[4], (uint64_t)(uintptr_t)bink, 1, 0, 0, 0, 0, 0, 0, 0, 0);
    submit_now(); CHECK(img_is(g_obj[4], 0, 0, bink, sizeof bink)); CHECK(lvl_is(&T[8], g_obj[8], 1, 0, 9));
    etr_tf_stats s1; etr_vkn_texfill_stats(&s1); CHECK(s1.fills[ETR_TF_STREAM] == 1 && s1.fills[ETR_TF_UPLOAD2] == 3);
    // two threads fill while this one submits (TSan)
    T[10] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 32, 32, 1, 3, 0, 0, 20); tinit(g_obj[10], &T[10]);
    T[11] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 32, 32, 1, 3, 0, 0, 21); tinit(g_obj[11], &T[11]);
    pthread_t th[2]; pthread_create(&th[0], NULL, fill_worker, (void *)(intptr_t)10); pthread_create(&th[1], NULL, fill_worker, (void *)(intptr_t)11);
    for (int i = 0; i < 6; i++) submit_now();
    pthread_join(th[0], NULL); pthread_join(th[1], NULL);
    submit_now();
    for (unsigned l = 0; l < 3; l++) { CHECK(lvl_is(&T[10], g_obj[10], l, 0, 30)); CHECK(lvl_is(&T[11], g_obj[11], l, 0, 31)); }
    etr_tf_stats s2; etr_vkn_texfill_stats(&s2);
    CHECK(s2.staging_live == 0); CHECK(s2.skip_rec == 0 && s2.skip_mem == 0 && s2.skip_geom == 0 && s2.skip_fmt == 0);
    // the census: T[9] was never filled (registered, not GPU-written); 2 s after its registration
    usleep(2100000);
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [2.12b] a virtual pool: a memfd ("physical" pages) mapped a second time page by page in a shuffled order (the "virtual" range) ----
enum { VP_PAGES = 1024, PG = 4096 };
static uint8_t *g_phys, *g_virt; static uint64_t g_vat;
static uint32_t vperm(uint32_t k) { return (k * 37u + 11u) % VP_PAGES; }   // (37 is prime to 1024: a permutation)
static void vpool_make(void) {
    const int fd = memfd_create("etr-vpool", 0); CHECK(fd >= 0); CHECK(ftruncate(fd, (off_t)VP_PAGES * PG) == 0);
    g_phys = mmap(NULL, (size_t)VP_PAGES * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); CHECK(g_phys != MAP_FAILED);
    g_virt = mmap(NULL, (size_t)VP_PAGES * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); CHECK(g_virt != MAP_FAILED);
    for (uint32_t k = 0; k < VP_PAGES; k++) CHECK(mmap(g_virt + (size_t)k * PG, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)vperm(k) * PG) == g_virt + (size_t)k * PG);
    close(fd);
}
static tex_t mk_vtex(int format, uint32_t w, uint32_t h, uint32_t levels, uint64_t serial) {
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = format; t.d.width = w; t.d.height = h; t.d.depth = 1; t.d.levels = levels; t.serial = serial;
    nvn_tex_layout(&t.d, &t.L);
    g_vat = (g_vat + 511) & ~511ull; t.mem = g_virt + g_vat; g_vat += t.L.size; CHECK(g_vat <= (uint64_t)VP_PAGES * PG);
    return t;
}
// the stream decoder's write: levels [l0, l1) of t, pre-swizzled, written through the PHYSICAL pages (page k of the virtual range = page vperm(k))
static void phys_write_levels(const tex_t *t, unsigned l0, unsigned l1, unsigned salt) {
    uint8_t *tmp = calloc(1, t->L.size);
    for (unsigned l = l0; l < l1; l++) { uint32_t row, rows, sl; uint8_t *p = lin(t, l, 0, salt, &row, &rows, &sl); CHECK(nvn_swizzle(&t->d, l, 0, p, row, tmp) == 0); free(p); }
    const uint64_t a = nvn_tex_level_offset(&t->d, l0), b = l1 >= t->d.levels ? t->L.size : nvn_tex_level_offset(&t->d, l1);
    for (uint64_t o = a; o < b;) {
        const uint64_t v = (uint64_t)(t->mem - g_virt) + o, k = v / PG, in = v % PG, n = PG - in < b - o ? PG - in : b - o;
        memcpy(g_phys + (uint64_t)vperm((uint32_t)k) * PG + in, tmp + o, n); o += n;
    }
    free(tmp);
}
// TexFlushOnly as the stream decoders 0x33ab0c0 / 0x33abbf0 call it: x0 the streamed image ([0x61] bit 1, [0x78] -> record -> texture), x1 the
// request on their stack {+0 the written pointer, +8 the decoder's argument, +0x18 u32 the bytes written}
static void flushonly(const void *obj, const uint8_t *ptr, uint32_t bytes) {
    static uint8_t eng[0x100], rec[16], req[0x30];
    memset(eng, 0, sizeof eng); memset(req, 0, sizeof req);
    void *p = (void *)obj; memcpy(rec, &p, sizeof p); void *r = rec; memcpy(eng + 0x78, &r, sizeof r); eng[0x61] = 2;
    memcpy(req, &ptr, sizeof ptr); memcpy(req + 0x18, &bytes, 4); const uint64_t arg = 0x1234; memcpy(req + 8, &arg, 8);
    etr_vkn_tex_hook(ETR_TEXH_FLUSHONLY)((uint64_t)(uintptr_t)eng, (uint64_t)(uintptr_t)req, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
static void flushonly_req(const void *obj, const uint8_t *req0) {   // [3.3] the same with a request as the decoder built it
    static uint8_t eng[0x100], rec[16], req[0x30];
    memset(eng, 0, sizeof eng); memcpy(req, req0, sizeof req);
    void *p = (void *)obj; memcpy(rec, &p, sizeof p); void *r = rec; memcpy(eng + 0x78, &r, sizeof r); eng[0x61] = 2;
    etr_vkn_tex_hook(ETR_TEXH_FLUSHONLY)((uint64_t)(uintptr_t)eng, (uint64_t)(uintptr_t)req, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
#include "etr_vkn_frange_fix.inc"   // [3.3] python dm/host/tests/etr_vkn_frange_ref.py <main.raw> dm/host/tests/etr_vkn_frange_fix.inc 12
static const uint8_t k_void[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0};
static int img_void(const void *obj, unsigned level, unsigned layer) {   // every block of the subresource = the void extent of transparent black
    vkn_img *im = etr_vkn_tex_img(obj); mk_obj *o = im ? mk_obj_of((uint64_t)(uintptr_t)im->img) : NULL; if (!o || !o->ipx) return 0;
    pthread_mutex_lock(&mk_mu); uint32_t row, rows, sl; const uint64_t at = mk_img_sub(o, level, layer, &row, &rows, &sl); int ok = row > 0;
    for (uint64_t i = 0; ok && i < (uint64_t)row * rows * sl; i += 16) ok = !memcmp(o->ipx + at + i, k_void, 16);
    pthread_mutex_unlock(&mk_mu); return ok;
}
static void run_stream(void) {
    mk_astc |= 8;   // (8x6 sampled: the phone's Adreno samples every ASTC block size)
    setup(); vpool_make();
    // the С4/1 fast27 never-filled list: 0x7b / 0x89 = ASTC 5x5 UNORM / sRGB, 0x8d = ASTC 8x6 sRGB, odd sizes, 3-5 levels, virtual pool
    static const struct { int fmt; uint32_t w, h, lv; } k_s[5] = {{0x7b, 29, 80, 3}, {0x89, 160, 80, 5}, {0x7b, 420, 80, 5}, {0x8d, 96, 96, 5}, {0x7b, 300, 30, 3}};
    for (int i = 0; i < 5; i++) {
        T[i] = mk_vtex(k_s[i].fmt, k_s[i].w, k_s[i].h, k_s[i].lv, 100 + (uint64_t)i); tinit(g_obj[i], &T[i]);
        vkn_img *im = etr_vkn_tex_img(g_obj[i]); CHECK(im && im->d.format >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && im->d.format <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
    }
    for (int i = 0; i < 4; i++) { phys_write_levels(&T[i], 0, k_s[i].lv, (unsigned)(40 + i)); flushonly(g_obj[i], T[i].mem, (uint32_t)T[i].L.size); }
    // a partial stream: levels 1.. of T[4] (the pointer at level 1, the bytes to the end)
    { const uint64_t o1 = nvn_tex_level_offset(&T[4].d, 1); phys_write_levels(&T[4], 1, 3, 44); flushonly(g_obj[4], T[4].mem + o1, (uint32_t)(T[4].L.size - o1)); }
    // zero storage: ASTC 5x5 40x40, level 0 streamed, level 1 left zero; the whole texture flushed -> level 1 = void extents
    T[5] = mk_vtex(0x7b, 40, 40, 2, 105); tinit(g_obj[5], &T[5]); phys_write_levels(&T[5], 0, 1, 45); flushonly(g_obj[5], T[5].mem, (uint32_t)T[5].L.size);
    // a pointer outside the storage (the physical alias): the whole texture
    T[6] = mk_vtex(0x7b, 20, 20, 1, 106); tinit(g_obj[6], &T[6]); phys_write_levels(&T[6], 0, 1, 46); flushonly(g_obj[6], g_phys, (uint32_t)T[6].L.size);
    // the census fallback: T[7] written but never signalled, T[8] never written nor signalled; both in the heap
    T[7] = mk_vtex(0x7b, 20, 20, 1, 107); tinit(g_obj[7], &T[7]); phys_write_levels(&T[7], 0, 1, 47);
    T[8] = mk_vtex(0x89, 20, 20, 1, 108); tinit(g_obj[8], &T[8]);
    static uint8_t tp[64];
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_tpinit)(tp, NULL, 0, 64));
    for (int k = 0; k <= 8; k++) ((void (*)(const void *, int, const void *, const void *))i_treg)(tp, k, g_obj[k], NULL);
    // a geometry skip by site: FlushTexels of level 7 of a 1-level texture
    ftex(g_obj[6], vw(7, -1));
    etr_tf_stats s; etr_vkn_texfill_stats(&s);
    CHECK(s.fills[ETR_TF_FLUSHONLY] == 3 + 5 + 5 + 5 + 3 + 2 + 1);   // [3.3b] T[4]: level 0 never filled -> filled too CHECK(s.skip_geom == 1 && s.geom[ETR_TF_GEOM_LEVEL] == 1); CHECK(s.skip_fmt == 0);
    CHECK(s.astc_fills == 24); CHECK(s.astc_zero >= 16); CHECK(s.astc_empty == 2);   // (level 1 of T[5]: 4x4 blocks, + the GOB padding of the snapshots)
    submit_now();
    for (int i = 0; i < 4; i++) for (unsigned l = 0; l < k_s[i].lv; l++) { const int ok = lvl_is(&T[i], g_obj[i], l, 0, (unsigned)(40 + i)); CHECK(ok); if (!ok) printf("  stream texture %d level %u\n", i, l); }
    CHECK(img_void(g_obj[4], 0, 0)); CHECK(lvl_is(&T[4], g_obj[4], 1, 0, 44) && lvl_is(&T[4], g_obj[4], 2, 0, 44));
    CHECK(lvl_is(&T[5], g_obj[5], 0, 0, 45)); CHECK(img_void(g_obj[5], 1, 0));
    CHECK(lvl_is(&T[6], g_obj[6], 0, 0, 46));
    CHECK(img_zero(g_obj[7], 0, 0) && img_zero(g_obj[8], 0, 0));
    usleep(2100000);
    etr_vkn_tex_census();   // T[7], T[8]: never filled -> named, then filled from storage
    etr_vkn_texfill_stats(&s); CHECK(s.fills[ETR_TF_CENSUS] == 2); CHECK(s.astc_empty == 3);   // (+ T[8]: never written)
    submit_now();
    CHECK(lvl_is(&T[7], g_obj[7], 0, 0, 47)); CHECK(img_void(g_obj[8], 0, 0));
    etr_vkn_tex_census();   // nothing left
    CHECK(s.skip_rec == 0 && s.skip_mem == 0);
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [3.3 29.11] DM_VK_NATIVE_FLUSHRANGE: TexFlushOnly with the PHYSICAL pointer, as on the phone (g6b-1-wide: [img+0x40] = 0x12de000000..,
// the storage 0x6d89..). A second virtual pool laid out as the engine streams: virtual page k -> physical page k + 5 (contiguous), the last
// 16 virtual pages mapped on the host but NOT in our page map (MapVirtual not seen yet); registered as route B's virtual range (our page
// map: vkn_vpool over a wrapped physical pool) ----
enum { V2_PAGES = 256, V2_SHIFT = 5, V2_UNMAPPED = 16 };
static uint8_t *g_phys2, *g_virt2; static uint64_t g_v2at;
void etr_vkn_pool_test_vrange(uint64_t base, uint64_t len, vkn_vpool *vv);   // hle_etr_vkn_pool.c (tests)
static uint32_t v2map(uint32_t k) { return (k + V2_SHIFT) % V2_PAGES; }
static void vpool2_make(void) {
    const int fd = memfd_create("etr-vpool2", 0); CHECK(fd >= 0); CHECK(ftruncate(fd, (off_t)V2_PAGES * PG) == 0);
    g_phys2 = mmap(NULL, (size_t)V2_PAGES * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); CHECK(g_phys2 != MAP_FAILED);
    g_virt2 = mmap(NULL, (size_t)V2_PAGES * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); CHECK(g_virt2 != MAP_FAILED);
    for (uint32_t k = 0; k < V2_PAGES; k++) CHECK(mmap(g_virt2 + (size_t)k * PG, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)v2map(k) * PG) == g_virt2 + (size_t)k * PG);
    close(fd);
    vkn_pool *ph = vkn_pool_wrap(g_phys2, (uint64_t)V2_PAGES * PG, ~0ull); CHECK(ph != NULL);
    vkn_vpool *vv = vkn_vpool_create((uint64_t)V2_PAGES * PG, 7); CHECK(vv != NULL);
    for (uint32_t k = 0; k + V2_UNMAPPED < V2_PAGES; k++) CHECK(vkn_vpool_map(vv, (uint64_t)k * PG, ph, (uint64_t)v2map(k) * PG, PG) == 0);
    etr_vkn_pool_test_vrange((uint64_t)(uintptr_t)g_virt2, (uint64_t)V2_PAGES * PG, vv);
    g_v2at = 0;
}
static tex_t mk_v2tex(int target, int format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint64_t serial, int tail) {   // tail: in the unmapped pages
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = target; t.d.format = format; t.d.width = w; t.d.height = h; t.d.depth = d; t.d.levels = levels; t.serial = serial;
    nvn_tex_layout(&t.d, &t.L);
    if (tail) { t.mem = g_virt2 + (uint64_t)(V2_PAGES - V2_UNMAPPED) * PG; return t; }
    g_v2at = (g_v2at + 511) & ~511ull; t.mem = g_virt2 + g_v2at; g_v2at += t.L.size; CHECK(g_v2at <= (uint64_t)(V2_PAGES - V2_UNMAPPED - V2_SHIFT) * PG);
    return t;
}
static uint8_t *phys2_of(const uint8_t *v) { const uint64_t o = (uint64_t)(v - g_virt2); return g_phys2 + (uint64_t)v2map((uint32_t)(o / PG)) * PG + o % PG; }
// the stream decoder: levels [l0, l1) of layer 0, pre-swizzled, memcpy'd through the PHYSICAL pointer (contiguous: no wrap below V2_PAGES - V2_SHIFT)
static void phys2_write_levels(const tex_t *t, unsigned l0, unsigned l1, unsigned salt) {
    uint8_t *tmp = calloc(1, t->L.size);
    for (unsigned l = l0; l < l1; l++) { uint32_t row, rows, sl; uint8_t *p = lin(t, l, 0, salt, &row, &rows, &sl); CHECK(nvn_swizzle(&t->d, l, 0, p, row, tmp) == 0); free(p); }
    const uint64_t a = nvn_tex_level_offset(&t->d, l0), b = l1 >= t->d.levels ? t->L.size : nvn_tex_level_offset(&t->d, l1);
    memcpy(phys2_of(t->mem + a), tmp + a, b - a);
    free(tmp);
}
// an upload loop in ONE engine call (TexUpload's frame): a0 the texture, a1 = 0 every layer x level (one GetViewOffset each), 1 every other layer
static etr_r2 o_many(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    const tex_t *t = (const tex_t *)(uintptr_t)a0; const unsigned layers = t->L.layers ? t->L.layers : 1, step = a1 ? 2 : 1;
    for (unsigned ly = 0; ly < layers; ly += step)
        for (unsigned lv = 0; lv < t->d.levels; lv++) { (void)gvo(t, vw((int)lv, (int)ly)); store_level(t, lv, ly, 60 + lv); }
    return (etr_r2){a0, 0};
}
static void run_phys_mode(int mode) {
    char m[8]; snprintf(m, sizeof m, "%d", mode); setenv("DM_VK_NATIVE_FLUSHRANGE", m, 1);
    mk_astc |= 8;
    setup(); vpool2_make(); CHECK(etr_vkn_tex_flushrange_level() == mode);
    // A: ASTC 5x5 160x80, 5 levels, streamed whole through the physical pages: every level exact
    T[0] = mk_v2tex(NVN_TEXTURE_TARGET_2D, 0x7b, 160, 80, 1, 5, 200, 0); tinit(g_obj[0], &T[0]);
    phys2_write_levels(&T[0], 0, 5, 70); flushonly(g_obj[0], phys2_of(T[0].mem), (uint32_t)T[0].L.size);
    // B: RGBA8 64x64, 4 levels, a partial stream (levels 2..3; the pointer at level 2): only those two (=1)
    T[1] = mk_v2tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 64, 64, 1, 4, 201, 0); tinit(g_obj[1], &T[1]);
    const uint64_t o2 = nvn_tex_level_offset(&T[1].d, 2);
    phys2_write_levels(&T[1], 0, 2, 76);   // [3.3b] its "mip tail" (levels 0-1 here) already in the storage, no signal (fast45: the tail outside the stream's range)
    phys2_write_levels(&T[1], 2, 4, 71); flushonly(g_obj[1], phys2_of(T[1].mem + o2), (uint32_t)(T[1].L.size - o2));
    // C: its pages are not in our page map yet: the whole texture, the reason named
    T[2] = mk_v2tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 32, 32, 1, 1, 202, 1); tinit(g_obj[2], &T[2]);
    store_level(&T[2], 0, 0, 72); flushonly(g_obj[2], g_phys2 + (uint64_t)v2map(V2_PAGES - V2_UNMAPPED) * PG, (uint32_t)T[2].L.size);
    etr_tf_stats s; etr_vkn_texfill_stats(&s);
    CHECK(s.fills[ETR_TF_FLUSHONLY] == 5u + 4u + 1u);   // [3.3b] =1 too: B's levels 0-1 never filled -> filled from the storage with the range
    if (mode == 1) {   // [3.3b] a later signal: the range only - levels 2-3 again, level 0 rewritten without being named stays as filled
        phys2_write_levels(&T[1], 2, 4, 74); phys2_write_levels(&T[1], 0, 1, 75); flushonly(g_obj[1], phys2_of(T[1].mem + o2), (uint32_t)(T[1].L.size - o2));
        etr_tf_stats s1; etr_vkn_texfill_stats(&s1); CHECK(s1.fills[ETR_TF_FLUSHONLY] == 5u + 4u + 1u + 2u);
    }
    if (mode == 2) {   // a writer that names less than it wrote: level 0 of B written too, the pointer still at level 2 -> RANGE MISSED (and B filled whole)
        phys2_write_levels(&T[1], 0, 1, 73); flushonly(g_obj[1], phys2_of(T[1].mem + o2), (uint32_t)(T[1].L.size - o2));
    }
    submit_now();
    for (unsigned l = 0; l < 5; l++) CHECK(lvl_is(&T[0], g_obj[0], l, 0, 70));
    CHECK(lvl_is(&T[1], g_obj[1], 2, 0, mode == 1 ? 74 : 71) && lvl_is(&T[1], g_obj[1], 3, 0, mode == 1 ? 74 : 71));
    CHECK(lvl_is(&T[1], g_obj[1], 0, 0, mode == 2 ? 73 : 76) && lvl_is(&T[1], g_obj[1], 1, 0, 76));   // [3.3b] the tail: filled (fast45: undefined = magenta)
    CHECK(lvl_is(&T[2], g_obj[2], 0, 0, 72));
    if (mode == 1) {
        // D: a layer loop in one call (40 layers x 2 levels = 80 GetViewOffset): merged into one mark a level, every subresource exact
        T[3] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_R8, 16, 16, 40, 2, 0, 0, 203); tinit(g_obj[3], &T[3]);
        // E: every other layer of 600 (300 marks, none mergeable): the list overflows inside the call -> collapsed to the whole texture at its return
        T[4] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_R8, 4, 4, 600, 1, 0, 0, 204); tinit(g_obj[4], &T[4]);
        etr_vkn_tex_set_original(ETR_TEXH_UPLOAD, o_many);
        etr_vkn_tex_hook(ETR_TEXH_UPLOAD)((uint64_t)(uintptr_t)g_obj[3], 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        etr_vkn_tex_hook(ETR_TEXH_UPLOAD)((uint64_t)(uintptr_t)g_obj[4], 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        etr_vkn_tex_set_original(ETR_TEXH_UPLOAD, o_upload);
        etr_tf_stats s3; etr_vkn_texfill_stats(&s3); CHECK(s3.fills[ETR_TF_UPLOAD] == 80u + 600u);
        submit_now();
        int ok = 1;
        for (unsigned ly = 0; ly < 40; ly++) for (unsigned lv = 0; lv < 2; lv++) ok &= lvl_is(&T[3], g_obj[3], lv, ly, 60 + lv);
        CHECK(ok); ok = 1;
        for (unsigned ly = 0; ly < 600; ly++) ok &= ly & 1 ? img_zero(g_obj[4], 0, ly) : lvl_is(&T[4], g_obj[4], 0, ly, 60);
        CHECK(ok);
        // F: the reference fixtures (etr_vkn_frange_ref.py: the game's two stream decoders in unicorn): the written span is the request's
        // [+0, +0 + u32 +0x18) every time; the request as captured (its pointer rebased onto F's physical start) fills exactly the levels it overlaps
        T[5] = mk_v2tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 512, 256, 1, 10, 205, 0); tinit(g_obj[5], &T[5]);
        for (unsigned l = 0; l < 10; l++) store_level(&T[5], l, 0, 79);
        flushonly(g_obj[5], phys2_of(T[5].mem), (uint32_t)T[5].L.size);   // [3.3b] its first signal: every level (later: the range only)
        int used = 0;
        for (unsigned i = 0; i < sizeof k_frange_fix / sizeof *k_frange_fix; i++) {
            const frange_fix *x = &k_frange_fix[i];
            CHECK(x->lo == x->doff && x->hi == x->doff + x->total && x->ptr == x->doff && x->bytes == x->total && x->x0img == 1);
            if ((uint64_t)x->doff + x->total > T[5].L.size) continue;
            used++;
            const unsigned salt = 80 + i;
            for (unsigned l = 0; l < 10; l++) store_level(&T[5], l, 0, salt);
            uint8_t req[0x30]; memcpy(req, x->req, sizeof req);
            const uint8_t *ptr = phys2_of(T[5].mem) + x->ptr; memcpy(req, &ptr, sizeof ptr);
            etr_tf_stats a0; etr_vkn_texfill_stats(&a0);
            flushonly_req(g_obj[5], req);
            unsigned want = 0; int in[10];
            for (unsigned l = 0; l < 10; l++) { const uint64_t lo = nvn_tex_level_offset(&T[5].d, l), hi = nvn_tex_level_offset(&T[5].d, l + 1); in[l] = lo < (uint64_t)x->doff + x->total && x->doff < hi; want += (unsigned)in[l]; }
            etr_tf_stats a1; etr_vkn_texfill_stats(&a1); CHECK(a1.fills[ETR_TF_FLUSHONLY] - a0.fills[ETR_TF_FLUSHONLY] == want);
            submit_now();
            for (unsigned l = 0; l < 10; l++) { const int is = lvl_is(&T[5], g_obj[5], l, 0, salt); CHECK(is == in[l]); if (is != in[l]) printf("  fixture %u level %u: filled %d, in the range %d\n", i, l, is, in[l]); }
        }
        CHECK(used == 24);
    }
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_phys1(void) { run_phys_mode(1); }
static void run_phys2(void) { run_phys_mode(2); }
static void run_phys0(void) { run_phys_mode(0); }
static void run_verify(void) {
    setenv("DM_VK_NATIVE_TEXFILL", "2", 1);
    setup(); CHECK(etr_vkn_texfill_level() == 2);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 64, 64, 1, 4, 0, 0, 10); tinit(g_obj[0], &T[0]);
    for (unsigned l = 0; l < 4; l++) upload(g_obj[0], l, 0, 1);
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_R8, 13, 7, 3, 2, 0, 0, 11); tinit(g_obj[1], &T[1]);
    for (unsigned k = 0; k < 3; k++) upload(g_obj[1], 0, k, 2);
    mk_bc = 0; T[3] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x44, 16, 16, 1, 1, 0, 0, 13); tinit(g_obj[3], &T[3]); mk_bc = 1; upload(g_obj[3], 0, 0, 4);
    T[4] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_R8, 100, 60, 1, 1, NVN_TEXTURE_FLAGS_LINEAR, 128, 14); tinit(g_obj[4], &T[4]);
    static uint8_t bink[100 * 60]; for (int i = 0; i < 100 * 60; i++) bink[i] = (uint8_t)(i * 3 + 1); upload2(g_obj[4], bink, 100);
    T[5] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x7b, 29, 80, 1, 3, 0, 0, 15); tinit(g_obj[5], &T[5]);   // [2.12b] ASTC 5x5, level 2 left zero
    store_level(&T[5], 0, 0, 5); store_level(&T[5], 1, 0, 5); flushonly(g_obj[5], T[5].mem, (uint32_t)T[5].L.size);
    submit_now();
    etr_tf_stats s; etr_vkn_texfill_stats(&s); CHECK(s.verify_ok == 12 && s.verify_bad == 0); CHECK(s.astc_zero > 0);
    CHECK(lvl_is(&T[5], g_obj[5], 0, 0, 5) && lvl_is(&T[5], g_obj[5], 1, 0, 5)); CHECK(img_void(g_obj[5], 2, 0));
    g_desw_corrupt = 1; upload(g_obj[0], 1, 0, 1); submit_now();
    etr_tf_stats s2; etr_vkn_texfill_stats(&s2); CHECK(s2.verify_ok == 12 && s2.verify_bad == 1);
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}
static void run_cpu(void) {
    setenv("DM_VK_NATIVE_TEXFILL_GPU", "0", 1);
    setup();
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 64, 64, 1, 4, 0, 0, 10); tinit(g_obj[0], &T[0]);
    for (unsigned l = 0; l < 4; l++) upload(g_obj[0], l, 0, 1);
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x7b, 29, 80, 1, 3, 0, 0, 11); tinit(g_obj[1], &T[1]);   // [2.12b] ASTC 5x5, odd size
    for (unsigned l = 0; l < 3; l++) upload(g_obj[1], l, 0, 2);
    submit_now();
    for (unsigned l = 0; l < 4; l++) CHECK(lvl_is(&T[0], g_obj[0], l, 0, 1));
    for (unsigned l = 0; l < 3; l++) CHECK(lvl_is(&T[1], g_obj[1], l, 0, 2));
    etr_tf_stats s; etr_vkn_texfill_stats(&s); CHECK(s.cpu == 7 && s.gpu == 0); CHECK(g_desw_runs == 0); CHECK(s.astc_fills == 3);
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}
static void run_off(void) {
    setenv("DM_VK_NATIVE_TEXFILL", "0", 1);
    setup(); CHECK(etr_vkn_texfill_level() == 0); CHECK(i_gvo == (void *)hle_gvo);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 64, 64, 1, 4, 0, 0, 10); tinit(g_obj[0], &T[0]);
    upload(g_obj[0], 0, 0, 1); submit_now();
    etr_tf_stats s; etr_vkn_texfill_stats(&s); CHECK(s.subres == 0); CHECK(img_zero(g_obj[0], 0, 0));
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}

// ---- [3.2] 3D slices ----
// slice z of a 3D level as pattern `salt` written into the storage (the other slices untouched): per 16-byte piece, nvn_bl_offset
static void store_slice(const tex_t *t, unsigned level, unsigned z, unsigned salt) {
    uint32_t row, rows, sl; uint8_t *p = lin(t, level, 0, salt, &row, &rows, &sl); uint64_t base; unsigned th, td; uint32_t bpb, r2, rs2, s2;
    CHECK(nvn_deswizzle_geom(&t->d, level, 0, &r2, &rs2, &s2, &base, &th, &td, &bpb) == 0);
    for (uint32_t y = 0; y < rows; y++) for (uint32_t x = 0; x < row; x += 16) {
        const uint32_t k = row - x < 16 ? row - x : 16;
        memcpy(t->mem + base + nvn_bl_offset(x, y, z, row, rows, th, td), p + ((size_t)z * rows + y) * row + x, k);
    }
    free(p);
}
// slice z of our image = slice z of pattern salt
static int slice_is(const tex_t *t, const void *obj, unsigned level, unsigned z, unsigned salt) {
    uint32_t row, rows, sl; uint8_t *p = lin(t, level, 0, salt, &row, &rows, &sl);
    vkn_img *im = etr_vkn_tex_img(obj); mk_obj *o = im ? mk_obj_of((uint64_t)(uintptr_t)im->img) : NULL; int ok = 0;
    if (o) {
        pthread_mutex_lock(&mk_mu); uint32_t ir, irs, isl; const uint64_t at = mk_img_sub(o, level, 0, &ir, &irs, &isl);
        const uint64_t n = (uint64_t)row * rows;
        ok = o->ipx && ir == row && irs == rows && z < isl && at + (z + 1) * n <= o->ipx_n && !memcmp(o->ipx + at + z * n, p + z * n, n);
        pthread_mutex_unlock(&mk_mu);
    }
    if (!ok) printf("  slice %u of level %u (texture #%llu) differs from pattern %u\n", z, level, (unsigned long long)t->serial, salt);
    free(p); return ok;
}
static int slice_zero(const void *obj, unsigned level, unsigned z) {
    vkn_img *im = etr_vkn_tex_img(obj); mk_obj *o = im ? mk_obj_of((uint64_t)(uintptr_t)im->img) : NULL; if (!o) return 0;
    pthread_mutex_lock(&mk_mu); uint32_t r, rs, sl; const uint64_t at = mk_img_sub(o, level, 0, &r, &rs, &sl), n = (uint64_t)r * rs; int zz = 1;
    for (uint64_t i = 0; o->ipx && i < n; i++) if (o->ipx[at + z * n + i]) { zz = 0; break; }
    pthread_mutex_unlock(&mk_mu); return zz;
}
static void wslice(const void *obj, unsigned level, unsigned z, uint32_t w, uint32_t h) { wtex(obj, vw((int)level, -1), (NVNcopyRegion){0, 0, (int)z, (int)w, (int)h, 1}); }
static int g_fill3d_mode;   // DM_VK_NATIVE_FILL_GPU of this child
static void run_fill3d(void) {
    const int mode = g_fill3d_mode;
    char m[4]; snprintf(m, sizeof m, "%d", mode); setenv("DM_VK_NATIVE_FILL_GPU", m, 1); setenv("DM_VK_NATIVE_TEXFILL_SCRATCH_MB", "1", 1);
    setup();
    // V: 3D RGBA16F 64x64x40, 2 levels (level 0 = 1.25 MB: above the 1 MB scratch); S: 3D R8 6x6x20, 1 level (6-byte rows)
    T[0] = mk_tex(NVN_TEXTURE_TARGET_3D, NVN_FORMAT_RGBA16F, 64, 64, 40, 2, 0, 0, 30); tinit(g_obj[0], &T[0]);
    T[1] = mk_tex(NVN_TEXTURE_TARGET_3D, NVN_FORMAT_R8, 6, 6, 20, 1, 0, 0, 31); tinit(g_obj[1], &T[1]);
    { vkn_img *im = etr_vkn_tex_img(g_obj[0]); CHECK(im && im->d.type == VK_IMAGE_TYPE_3D && im->d.format == VK_FORMAT_R16G16B16A16_SFLOAT && im->d.d == 40); }
    { unsigned th, td; nvn_tex_level_tiles(&T[0].d, 0, &th, &td); CHECK(th == 3 && td == 4); }   // (the shape of the test: 64-row blocks 16 slices deep)
    // 1. slice 3 written (pattern 1) and signalled; then the WHOLE storage rewritten (pattern 2) and only slice 4 signalled
    store_slice(&T[0], 0, 3, 1); wslice(g_obj[0], 0, 3, 64, 64);
    store_level(&T[0], 0, 0, 2); wslice(g_obj[0], 0, 4, 64, 64);
    for (unsigned z = 0; z < 6; z++) store_slice(&T[1], 0, z, 3);
    for (unsigned z = 0; z < 6; z++) wslice(g_obj[1], 0, z, 6, 6);
    submit_now();
    if (mode) {   // only the named slices
        CHECK(slice_is(&T[0], g_obj[0], 0, 3, 1)); CHECK(slice_is(&T[0], g_obj[0], 0, 4, 2)); CHECK(slice_zero(g_obj[0], 0, 2) && slice_zero(g_obj[0], 0, 5) && slice_zero(g_obj[0], 0, 39));
        for (unsigned z = 0; z < 6; z++) CHECK(slice_is(&T[1], g_obj[1], 0, z, 3));
        CHECK(slice_zero(g_obj[1], 0, 6));
    } else { for (unsigned z = 0; z < 40; z++) CHECK(slice_is(&T[0], g_obj[0], 0, z, 2)); }   // (=0: the whole level on each signal: the last storage)
    // 2. every slice rewritten (pattern 4) and signalled a slice at a time, as the engine does: the image = the storage, slice by slice
    store_level(&T[0], 0, 0, 4); for (unsigned z = 0; z < 40; z++) wslice(g_obj[0], 0, z, 64, 64);
    store_level(&T[0], 1, 0, 5); for (unsigned z = 0; z < 20; z++) wslice(g_obj[0], 1, z, 32, 32);
    store_level(&T[1], 0, 0, 6); for (unsigned z = 0; z < 20; z++) wslice(g_obj[1], 0, z, 6, 6);
    submit_now();
    CHECK(lvl_is(&T[0], g_obj[0], 0, 0, 4)); CHECK(lvl_is(&T[0], g_obj[0], 1, 0, 5)); CHECK(lvl_is(&T[1], g_obj[1], 0, 0, 6));
    // 3. the whole 1.25 MB level by TexUpload (the mark names level 0 of a 3D texture: the whole level)
    upload(g_obj[0], 0, 0, 7); submit_now(); CHECK(lvl_is(&T[0], g_obj[0], 0, 0, 7));
    etr_tf_stats s; etr_vkn_texfill_stats(&s); uint64_t f[8]; etr_vkn_texfill_fg_stats(f);
    fprintf(stderr, "fill3d mode %d: gpu %llu cpu %llu (%.2f MB) parts %llu slices %llu padded %llu named %llu desw %d\n", mode, (unsigned long long)s.gpu, (unsigned long long)s.cpu,
            s.cpu_bytes / 1048576.0, (unsigned long long)f[0], (unsigned long long)f[1], (unsigned long long)f[3], (unsigned long long)f[6], g_desw_runs);
    if (mode) {
        CHECK(s.cpu == 0 && f[7] == 0);
        // 1: 2 + 6 parts (one slice each); 2: 40 + 20 + 20; 3: 32 + 8 slices in 2 parts
        CHECK(f[0] == 2 + 6 + 40 + 20 + 20 + 2); CHECK(f[1] == 2 + 6 + 40 + 20 + 20 + 40); CHECK(f[6] == 2 + 6 + 40 + 20 + 20);
        CHECK(s.fills[ETR_TF_WRITE] == 2 + 6 + 40 + 20 + 20);
    } else {
        CHECK(f[0] == 0 && f[1] == 0); CHECK(s.cpu >= 2 + 40 + 1); CHECK(s.cpu_bytes >= 43ull * 64 * 64 * 40 * 8);   // (the 1.25 MB level whole on every signal, on the CPU)
    }
    if (mode == 2) {   // =2: everything read back; then one corrupted de-swizzle
        CHECK(f[4] == f[0] && f[5] == 0);
        g_desw_corrupt = 1; wslice(g_obj[0], 0, 9, 64, 64); submit_now(); etr_vkn_texfill_fg_stats(f); CHECK(f[5] == 1);
    }
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}

// ---- [3.4 29.11] DM_VK_NATIVE_FILL_BATCH: the GPU-route subresources of one signal in ONE prologue record; the "fill time (3.4)" census ----
// The test's own load anchors (strong definitions of the weak dm_anchor_get / dm_anchor_tid of hle_eternal_ui.c): counts per kind
// (0 launch, 1 load, 2 map) set by the test; the other runs keep them 0 (no load: no 3.2 / 3.4 line)
static int g_an[3], g_an_tidv;
long long dm_anchor_get(int kind, int n) {
    if (kind < 0 || kind > 2) return -1;
    const int c = __atomic_load_n(&g_an[kind], __ATOMIC_ACQUIRE);
    return n <= 0 ? c : n <= c ? 1000000000ll * (long long)n + kind : -1;
}
int dm_anchor_tid(int kind) { (void)kind; return __atomic_load_n(&g_an_tidv, __ATOMIC_ACQUIRE); }
static int g_bt_mode;   // DM_VK_NATIVE_FILL_BATCH 0 / 1 / 2; 3 = 1 with a 1 MB scratch (early records: "scratch full", "a single fill")
static void flushonly_ts(const void *obj, const uint8_t *ptr, uint32_t bytes) {   // flushonly() with the engine's objects on this thread's stack
    uint8_t eng[0x100] __attribute__((aligned(16))), rec[16] __attribute__((aligned(16))), req[0x30] __attribute__((aligned(16)));
    memset(eng, 0, sizeof eng); memset(rec, 0, sizeof rec); memset(req, 0, sizeof req);
    void *p = (void *)obj; memcpy(rec, &p, sizeof p); void *r = rec; memcpy(eng + 0x78, &r, sizeof r); eng[0x61] = 2;
    memcpy(req, &ptr, sizeof ptr); memcpy(req + 0x18, &bytes, 4);
    etr_vkn_tex_hook(ETR_TEXH_FLUSHONLY)((uint64_t)(uintptr_t)eng, (uint64_t)(uintptr_t)req, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
}
static void *bt_worker(void *a) {   // TSan: whole-texture signals of one texture (batches on this thread) while the main thread submits
    const int k = (int)(intptr_t)a;
    for (int i = 0; i < 30; i++) flushonly_ts(g_obj[k], T[k].mem, (uint32_t)T[k].L.size);
    return NULL;
}
static int all_is(int k, unsigned layers, unsigned levels, unsigned salt) {
    int ok = 1;
    for (unsigned ly = 0; ly < layers; ly++) for (unsigned l = 0; l < levels; l++) { const int o = lvl_is(&T[k], g_obj[k], l, ly, salt); if (!o) printf("  batch texture %d level %u layer %u\n", k, l, ly); ok &= o; }
    return ok;
}
static void run_batch(void) {
    char v[8]; snprintf(v, sizeof v, "%d", g_bt_mode == 3 ? 1 : g_bt_mode); setenv("DM_VK_NATIVE_FILL_BATCH", v, 1);
    if (g_bt_mode == 3) setenv("DM_VK_NATIVE_TEXFILL_SCRATCH_MB", "1", 1);
    setup();
    __atomic_store_n(&g_an_tidv, (int)syscall(SYS_gettid), __ATOMIC_RELEASE); __atomic_store_n(&g_an[0], 1, __ATOMIC_RELEASE);   // LaunchLoadScreen #1: loading
    // A: RGBA8 64x64 2D array, 3 layers x 4 levels, one TexFlushOnly over the whole storage: 12 subresources, one record
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 64, 64, 3, 4, 0, 0, 300); tinit(g_obj[0], &T[0]);
    for (unsigned ly = 0; ly < 3; ly++) for (unsigned l = 0; l < 4; l++) store_level(&T[0], l, ly, 60);
    flushonly_ts(g_obj[0], T[0].mem, (uint32_t)T[0].L.size);
    // B: R8 16x16, 5 levels (rows of 16, 8, 4, 2, 1 bytes: the last two with the scratch pitch rounded up to 4): one record
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_R8, 16, 16, 1, 5, 0, 0, 301); tinit(g_obj[1], &T[1]);
    for (unsigned l = 0; l < 5; l++) store_level(&T[1], l, 0, 61);
    flushonly_ts(g_obj[1], T[1].mem, (uint32_t)T[1].L.size);
    // E: FlushMappedRange over the whole storage of an RGBA8 32x32 x 3 levels (the tex thread's range pass): one record
    T[2] = mk_tex(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 32, 32, 1, 3, 0, 0, 302); tinit(g_obj[2], &T[2]);
    for (unsigned l = 0; l < 3; l++) store_level(&T[2], l, 0, 62);
    static pool_t pl; pl.mem = g_store; pl.size = sizeof g_store;
    frange(&pl, (ptrdiff_t)(T[2].mem - g_store), (size_t)T[2].L.size); etr_vkn_texsig_tick();
    if (g_bt_mode == 3) {
        // C: RGBA8 256x256 x 6 layers (256 KB each) with a 1 MB scratch: 4 + 2 ("scratch full")
        T[3] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 256, 256, 6, 1, 0, 0, 303); tinit(g_obj[3], &T[3]);
        for (unsigned ly = 0; ly < 6; ly++) store_level(&T[3], 0, ly, 63);
        flushonly_ts(g_obj[3], T[3].mem, (uint32_t)T[3].L.size);
        // D: RGBA8 1024x1024 x 2 layers x 2 levels: level 0 (4 MB) above the scratch = the CPU route (single), level 1 (1 MB) batched:
        // layer 0 level 1 is recorded before layer 1 level 0 ("a single fill"), the order kept
        T[4] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 1024, 1024, 2, 2, 0, 0, 304); tinit(g_obj[4], &T[4]);
        for (unsigned ly = 0; ly < 2; ly++) for (unsigned l = 0; l < 2; l++) store_level(&T[4], l, ly, 64);
        flushonly_ts(g_obj[4], T[4].mem, (uint32_t)T[4].L.size);
    }
    CHECK(img_zero(g_obj[0], 0, 0));   // (nothing before the submit)
    submit_now();
    CHECK(all_is(0, 3, 4, 60)); CHECK(all_is(1, 1, 5, 61)); CHECK(all_is(2, 1, 3, 62));
    if (g_bt_mode == 3) { CHECK(all_is(3, 6, 1, 63)); CHECK(all_is(4, 2, 2, 64)); }
    uint64_t b[8]; etr_vkn_texfill_bt_stats(b);
    const uint64_t subs = g_bt_mode == 3 ? 30 : 20;
    etr_tf_stats s; etr_vkn_texfill_stats(&s); CHECK(s.subres == subs); CHECK(s.skip_rec == 0 && s.skip_mem == 0 && s.skip_geom == 0); CHECK(s.staging_live == 0);
    if (!g_bt_mode) { CHECK(b[0] == 0 && b[1] == 0 && b[2] == 20); }
    else if (g_bt_mode == 3) { CHECK(b[0] == 7 && b[1] == 28 && b[2] == 9); CHECK((b[7] & 0xffffffffu) == 1); CHECK(s.cpu == 2); }
    else { CHECK(b[0] == 3 && b[1] == 20 && b[2] == 3); }
    if (g_bt_mode == 2) { CHECK(b[3] == 20 && b[4] == 0); }
    CHECK(g_desw_runs == (int)(g_bt_mode == 3 ? 28 : 20));
    // the 3.4 census at the load anchor: everything above came while loading, before "Map loaded"
    __atomic_store_n(&g_an[1], 1, __ATOMIC_RELEASE);
    etr_vkn_tex_census();
    if (g_bt_mode == 1) {   // two threads with batches while this one submits (TSan); a repeated signal fills its range only
        T[5] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 32, 32, 2, 2, 0, 0, 305); tinit(g_obj[5], &T[5]);
        T[6] = mk_tex(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 32, 32, 2, 2, 0, 0, 306); tinit(g_obj[6], &T[6]);
        for (int k = 5; k <= 6; k++) for (unsigned ly = 0; ly < 2; ly++) for (unsigned l = 0; l < 2; l++) store_level(&T[k], l, ly, (unsigned)(60 + k));
        pthread_t th[2]; pthread_create(&th[0], NULL, bt_worker, (void *)(intptr_t)5); pthread_create(&th[1], NULL, bt_worker, (void *)(intptr_t)6);
        for (int i = 0; i < 8; i++) submit_now();
        pthread_join(th[0], NULL); pthread_join(th[1], NULL);
        submit_now();
        CHECK(all_is(5, 2, 2, 65)); CHECK(all_is(6, 2, 2, 66));
        etr_vkn_texfill_bt_stats(b); CHECK(b[0] == 3 + 60 && b[1] == 20 + 240);
        etr_vkn_texfill_stats(&s); CHECK(s.staging_live == 0);
    }
    if (g_bt_mode == 2) {   // a corrupted de-swizzle of one batched item -> MISMATCH (red)
        g_desw_corrupt = 1; flushonly_ts(g_obj[1], T[1].mem, (uint32_t)T[1].L.size); submit_now();
        etr_vkn_texfill_bt_stats(b); CHECK(b[3] == 24 && b[4] == 1);
    }
    etr_vkn_tex_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); close(p[0]); g_fails = 0; const int c0 = g_checks; fn(); fprintf(stderr, "\nCHECKS %d\n", g_checks - c0); fflush(stderr); fflush(stdout); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int run(void (*fn)(void), const char *name, char *buf, size_t n) {
    const int r = child(fn, buf, n);
    const char *c = strstr(buf, "\nCHECKS "); if (c) g_checks += atoi(c + 8);
    if (r || getenv("ETR_TEST_VERBOSE")) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 21];
    CHECK(run(run_main, "run_main", out, sizeof out) == 0);
    HAS("[vkn] texfill (package 2.12): DM_VK_NATIVE_TEXFILL=1 (fill), GPU de-swizzle on"); HAS("[vkn] texfill: GPU de-swizzle ready (xbg_deswizzle.comp");
    HAS("[vkn] NVN entry nvnTextureGetViewOffset: route B's alongside wrapper installed");
    HAS(RED "[vkn] texfill: subresources filled"); HAS("NEVER filled but sampled: 1: #19 fmt 0x25 8x8x1 lv 1 BL pool type");
    HAS("TexFlushOnly to the engine's upload queue 1"); HAS("GetViewOffset outside the upload functions (a level pointer handed out) 1");
    HAS("TexFlushOnly fills (DM_VK_NATIVE_FLUSHRANGE=1): by the written range 1 (of them through the physical pages, pointer outside the storage: 0), whole texture 0 (not a virtual range of ours 0, written pages not mapped into the storage 0, fewer than 16 bytes 0, FLUSHRANGE=0 0), subresources 6");   // [2.12b] [3.3]
    HAS(RED "[vkn] texfill: census fallback: texture #19 (format 0x25 8x8x1");
    CHECK(run(run_stream, "run_stream", out, sizeof out) == 0);   // [2.12b]
    HAS("NEVER filled but sampled: 1: #107 fmt 0x7b 20x20x1 lv 1 BL pool type -1"); CHECK(strstr(out, "#108 fmt") == NULL);   // [3.3] #108: never written (zero storage)
    HAS("[vkn] texfill: census (never written): texture #108 (format 0x89 20x20x1"); HAS("its storage is all zero (nobody wrote it: NVN samples zero texels), filled as zero, 1 subresources");
    HAS(RED "[vkn] texfill: census fallback: texture #107 (format 0x7b 20x20x1, 1 levels, block-linear"); HAS("filled from its storage (its bytes came by a signal we do not hook), 1 subresources");
    HAS("NEVER filled but sampled: 0"); HAS("geometry 1 (level 1)"); HAS(RED "[vkn] texfill: skipped (geometry, level): texture #106 format 0x7b 20x20x1, 1 levels");
    HAS("asked by FlushTexels for level 7 layer 0");
    HAS(RED "[vkn] texfill: TexFlushOnly of texture #106 (format 0x7b 20x20, 1 levels, pool type -1): the written pointer");
    HAS("TexFlushOnly fills (DM_VK_NATIVE_FLUSHRANGE=1): by the written range 6 (of them through the physical pages, pointer outside the storage: 0), whole texture 1 (not a virtual range of ours 1, written pages not mapped into the storage 0, fewer than 16 bytes 0, FLUSHRANGE=0 0), subresources 24 (of them never filled before, outside the range: 1)");
    HAS("census fallback: textures 1 (subresources 1, nothing fillable 0), never written (zero storage, filled as zero) 1 (subresources 1)"); HAS("all-zero ASTC blocks -> transparent black (DM_VK_NATIVE_TEXFILL_ASTC0)");
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(strstr(out, "image memory cap 8192 MB") != NULL);   // [2.12] =1: the whole device-local heap (the mock's 8 GB)
    CHECK(run(run_phys1, "run_phys1", out, sizeof out) == 0);   // [3.3]
    HAS("[vkn] texfill (3.3): DM_VK_NATIVE_FLUSHRANGE=1 (TexFlushOnly fills the written range, a physical pointer through our page map)");
    HAS("TexFlushOnly fills (DM_VK_NATIVE_FLUSHRANGE=1): by the written range 28 (of them through the physical pages, pointer outside the storage: 28), whole texture 1 (not a virtual range of ours 0, written pages not mapped into the storage 1, fewer than 16 bytes 0, FLUSHRANGE=0 0), subresources ");   // (A, B x2, F's first + the 24 reference fixtures)
    HAS("(of them never filled before, outside the range: 2)");   // [3.3b] B's tail
    HAS(RED "[vkn] texfill: TexFlushOnly of texture #202 (format 0x25 32x32, 1 levels, pool type -1): the written pointer"); HAS("the whole texture filled (the written pages are not mapped into its storage)");
    HAS("marks lost 0 (merged 122, collapsed to the whole texture 1)"); CHECK(strstr(out, "RANGE MISSED") == NULL); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_phys2, "run_phys2", out, sizeof out) == 0);
    HAS("DM_VK_NATIVE_FLUSHRANGE=2 (check: the range derived and compared with the changed subresources, the whole texture filled)");
    HAS("=2 check (against what =1 fills: the range + never-filled subresources): signals 3, subresources 13 (not filled by =1 2; never filled, outside the range, filled by =1 2), RANGE MISSED changed subresources: 1 signal(s)");
    HAS(RED "[vkn] texfill: DM_VK_NATIVE_FLUSHRANGE=2: TexFlushOnly of texture #201 (format 0x25 64x64, 4 levels, pool type -1): the range"); HAS("missed 1 changed subresource(s) of 4 (first: level 0 layer 0");
    CHECK(count(out, "FLUSHRANGE=2: TexFlushOnly of texture") == 1); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_phys0, "run_phys0", out, sizeof out) == 0);
    HAS("TexFlushOnly fills (DM_VK_NATIVE_FLUSHRANGE=0): by the written range 0 (of them through the physical pages, pointer outside the storage: 0), whole texture 3 (not a virtual range of ours 0, written pages not mapped into the storage 0, fewer than 16 bytes 0, FLUSHRANGE=0 3), subresources 10");
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_verify, "run_verify", out, sizeof out) == 0);
    HAS("[vkn] texfill verify: read back 13, equal 12, MISMATCH 1"); HAS(RED "[vkn] texfill verify: MISMATCH texture #10 (format 0x25, 32x32x1, level 1 layer 0, GPU route)");
    CHECK(count(out, "texfill verify: MISMATCH") == 1);
    CHECK(run(run_cpu, "run_cpu", out, sizeof out) == 0); HAS("GPU de-swizzle off (DM_VK_NATIVE_TEXFILL_GPU)");
    CHECK(run(run_off, "run_off", out, sizeof out) == 0); HAS("DM_VK_NATIVE_TEXFILL=0 (off: the images stay empty, as fast26)");
    CHECK(strstr(out, "[vkn] texfill: subresources") == NULL);
    for (g_fill3d_mode = 0; g_fill3d_mode <= 2; g_fill3d_mode++) {   // [3.2]
        CHECK(run(run_fill3d, "run_fill3d", out, sizeof out) == 0);
        HAS("[vkn] fill-gpu (3.2): DM_VK_NATIVE_FILL_GPU="); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        if (g_fill3d_mode) { HAS("CPU route 0 (0.0 MB) by reason: none"); CHECK(strstr(out, "fill-gpu (3.2): CPU route: texture") == NULL); }
        else HAS("[vkn] fill-gpu (3.2): CPU route: texture #30 format 0x29 64x64x40 (target 2, 2 levels), level 0 layer 0: 64x64x40, 1.25 MB (level above the scratch)");
        if (g_fill3d_mode == 2) { HAS("[vkn] fill-gpu (3.2) verify: read back 91, equal 90, MISMATCH 1"); HAS(RED "[vkn] fill-gpu (3.2) verify: MISMATCH texture #30 (format 0x29, 64x64x1, level 0 layer 9, GPU route)"); }
    }
    for (g_bt_mode = 0; g_bt_mode <= 3; g_bt_mode++) {   // [3.4]
        CHECK(run(run_batch, "run_batch", out, sizeof out) == 0); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
        HAS("[vkn] fill batch (3.4): DM_VK_NATIVE_FILL_BATCH=");
        HAS("[vkn] fill time (3.4): level load #1: since the previous load anchor");
        HAS("[printed the launch map load anchor]");
        if (g_bt_mode == 3) {
            HAS("30 fill calls, 30 subresources in 9 prologue records (batches 7 carrying 28 subresources; DM_VK_NATIVE_FILL_BATCH=1)");
            HAS("loading before \"Map loaded\" 30 calls, 30 subresources"); HAS("TexFlushOnly 27 calls, 27 subresources"); HAS("scratch full 1, a single fill 1");
        } else {
            HAS("[vkn] fill time (3.4) by window: not loading 0 calls, 0 subresources, 0 ms; loading before \"Map loaded\" 20 calls, 20 subresources");
            HAS("TexFlushOnly 17 calls, 17 subresources"); HAS("FlushMappedRange 3 calls, 3 subresources");
            HAS(g_bt_mode ? "20 fill calls, 20 subresources in 3 prologue records (batches 3 carrying 20 subresources" : "20 fill calls, 20 subresources in 20 prologue records (batches 0 carrying 0 subresources; DM_VK_NATIVE_FILL_BATCH=0)");
        }
        if (g_bt_mode == 2) { HAS("[vkn] fill batch (3.4) verify: read back 25, equal 24, MISMATCH 1"); HAS(RED "[vkn] fill batch (3.4) verify: MISMATCH texture #301"); }
        CHECK(strstr(out, "MISMATCH texture") == NULL || g_bt_mode == 2);
    }
    if (g_fails) { printf("etr_vkn_texfill_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_texfill_test: %d checks passed\n", g_checks);
    return 0;
}
