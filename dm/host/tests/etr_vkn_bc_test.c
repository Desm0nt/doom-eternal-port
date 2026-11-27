// [ETERNAL route B 4.3 27.11] Host test of package 4.3's BC part (dm/host/hle_etr_vkn_bc.c + the GPU BC route dm/gfx/vkn/vkn_bcgpu.c with
// its real doors vkn_shlib_bc.cpp) at DM_VK_NATIVE=1 on the mock Vulkan with the image content model (as etr_vkn_texfill_test.c): the
// decoder and encoder dispatches of vkn_bcgpu.c run on the CPU here (mk_cs_user -> etr_vkn_bc_emu.cpp: xbg_bc_decode.comp /
// xbg_bc_astc_encode.comp over the GLSL compiled as C++), so both device self-tests run for real (2048 known-answer blocks per format,
// 285 encoder blocks) and every image is compared byte for byte with an independent per-block reference.
//   astc    DM_GFX_SIM_GPU=mali (BC hidden by the 4.1 model) + DM_GFX_BC_ASTC=1 (the mock is a Qualcomm GPU: auto keeps route 2 off there):
//           BC1 64x64 3 levels, BC3 sRGB 32x32 2 levels, BC7 20x12 (partial blocks), BC2 cube 16x16 (6 faces) -> ASTC 4x4 images, every
//           subresource equal to "decode block (GLSL) -> encode block (GLSL)"; BC4 -> R8 by the CPU decoder (nvn_bc_decode); BC1 3D -> RGBA8
//           by the CPU; staging back, jobs freed, validator clean, the census line;
//   rgba8   the same model, DM_GFX_BC_ASTC auto: route 2 off ("auto on Qualcomm"), BC1 / BC7 -> RGBA8 by the GPU decoder, equal to the GLSL
//           decoder per block (and how often the CPU decoder nvn_bc_decode agrees: printed);
//   cpu     the model + DM_GFX_BC_DECODE=cpu: RGBA8 by the CPU decoder, equal to nvn_bc_decode;
//   native  no model: BC stays BC (the old path of 2.12, bit for bit), nothing asked of the GPU route; `nobc` (the old token): hidden.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/tex/nvn_deswizzle.h"
#include "../../gfx/tex/nvn_bcdec.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../hle_etr_vkn_texfill.h"
#include "../hle_etr_vkn_bc.h"
#include "../hle_etr_vkn_rec.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_bcgpu.h"

void etr_bc_emu_decode_block(uint32_t fmt, const uint8_t *blk, uint32_t bb, uint8_t out[64]);
void etr_bc_emu_encode_block(uint32_t nvn, const uint8_t texels[64], const uint8_t *blk, uint32_t bb, uint8_t out[16]);
int etr_bc_emu_dispatch_decode(uint32_t fmt, const uint32_t *src, uint64_t src_words, uint32_t *dst, uint64_t dst_words, const uint32_t pc[4]);
int etr_bc_emu_dispatch_encode(uint32_t cands, const uint32_t *src, uint64_t src_words, const uint32_t *rgba, uint64_t rgba_words, uint32_t *dst, uint64_t dst_words, const uint32_t pc[4]);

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

void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {   // (the 4.1 policy asks; the mock has Vulkan 1.0 entries)
    vkGetPhysicalDeviceProperties(p, &o->properties);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)o->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) ((VkPhysicalDeviceSubgroupProperties *)s)->subgroupSize = 64;
}
static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0, CTX_N = 13, CTX_GLOBALS = 0x788ab20 };
static const uint32_t k_at[5] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const uint32_t k_words[5][4] = {{0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
                                       {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
static uint8_t *B; static uint8_t *g_ctx[CTX_N];

// ---- the GPU BC decoder / encoder on the CPU (vkn_bcgpu.c's dispatches) ----
static uint64_t g_dec_hash, g_enc_hash; static int g_dec_runs, g_enc_runs, g_emu_bad;
static uint64_t fnv(const uint32_t *w, size_t n) { uint64_t x = 1469598103934665603ull; for (size_t i = 0; i < n; i++) x = (x ^ w[i]) * 1099511628211ull; return x; }
static uint32_t *bind_words(const mk_obj *set, uint32_t b, uint64_t *words) {
    const mk_dw *d = mk_dw_of(set, b); const mk_obj *o = d ? mk_find(MK_H(d->buf), MK_BUFFER) : NULL;
    if (!o || !o->cpu || d->off > o->size) { *words = 0; return NULL; }
    *words = (o->size - d->off) / 4; return (uint32_t *)((uint8_t *)o->cpu + d->off);
}
int mk_cs_user(uint64_t h, const mk_obj *set, const uint32_t pc[16], const uint32_t grid[3]) {
    (void)grid;
    uint64_t n0, n1, n2;
    if (h == g_dec_hash) {
        uint32_t *s = bind_words(set, 0, &n0), *d = bind_words(set, 1, &n1);
        if (!s || !d || etr_bc_emu_dispatch_decode(mk_cs_spec0, s, n0, d, n1, pc)) { g_emu_bad++; mk_err("bc decode dispatch: bindings / table"); return 0; }
        g_dec_runs++; return 1;
    }
    if (h == g_enc_hash) {
        uint32_t *s = bind_words(set, 0, &n0), *r = bind_words(set, 1, &n1), *d = bind_words(set, 2, &n2);
        if (!s || !r || !d || etr_bc_emu_dispatch_encode(mk_cs_spec0, s, n0, r, n1, d, n2, pc)) { g_emu_bad++; mk_err("bc encode dispatch: bindings / table"); return 0; }
        g_enc_runs++; return 1;
    }
    return 0;
}

// ---- the "HLE" (as etr_vkn_texfill_test.c) ----
static uint8_t hle_tinit(void *t, const void *b) { memcpy(t, b, sizeof(tex_t)); ((tex_t *)t)->magic = 0x584554; return 1; }
static void hle_tfini(void *t) { ((tex_t *)t)->magic = 0; }
static uint8_t hle_tpinit(void *tp, const void *mp, ptrdiff_t off, int n) { *(dpool_t *)tp = (dpool_t){(const pool_t *)mp, off, n}; return 1; }
static void hle_treg(const void *tp, int id, const void *t, const void *v) { (void)tp; (void)id; (void)t; (void)v; }
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } view16;
static view16 vw(int level, int layer) { view16 v; memset(&v, 0, sizeof v); v.flags = (level >= 0 ? 1 : 0) | (layer >= 0 ? 2 : 0); v.base_level = (uint8_t)(level < 0 ? 0 : level); v.nlevels = 1; v.min_layer = (uint16_t)(layer < 0 ? 0 : layer); v.nlayers = 1; return v; }
static void hle_wtex(const void *t, const void *v, const void *r, const void *src) { (void)t; (void)v; (void)r; (void)src; }
static void hle_ftex(const void *t, const void *v, const void *r) { (void)t; (void)v; (void)r; }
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
static ptrdiff_t gvo(const void *t, view16 v) { return ((ptrdiff_t (*)(const void *, const void *))i_gvo)(t, &v); }

static void fake_main(void) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    for (int k = 0; k < 5; k++) memcpy(B + k_at[k], k_words[k], 16);
    for (int i = 0; i < CTX_N; i++) { g_ctx[i] = calloc(1, 0x998); *(uint64_t *)(B + CTX_GLOBALS + 8 * i) = (uint64_t)(uintptr_t)g_ctx[i]; }
    mk_validate_on = 1; mk_exec_xfer = 1; mk_img_on = 1; mk_ssbo_range = 1u << 27;
    mk_mem_fl[0] |= VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;   // (scratch buffers with host backing: the CPU runs the shaders)
    size_t n = 0; const uint32_t *w = vkn_shlib_bc_blob(0, &n); g_dec_hash = fnv(w, n / 4); w = vkn_shlib_bc_blob(1, &n); g_enc_hash = fnv(w, n / 4);
}
static uint8_t g_store[16 << 20] __attribute__((aligned(4096)));
static uint64_t g_store_at;
static tex_t mk_tex(int target, int format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint64_t serial) {
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = target; t.d.format = format; t.d.width = w; t.d.height = h; t.d.depth = d; t.d.levels = levels; t.serial = serial;
    nvn_tex_layout(&t.d, &t.L);
    g_store_at = (g_store_at + 511) & ~511ull; t.mem = g_store + g_store_at; g_store_at += t.L.size;
    return t;
}
static uint8_t pat(uint32_t x, uint32_t y, unsigned level, unsigned layer, unsigned salt) {   // pseudo-random bytes: every BC mode appears
    uint32_t v = x * 2654435761u ^ (y + 7) * 2246822519u ^ (level * 31 + layer * 37 + salt * 41) * 3266489917u; v ^= v >> 15; v *= 2246822519u; v ^= v >> 13; return (uint8_t)v;
}
static uint8_t *lin(const tex_t *t, unsigned level, unsigned layer, unsigned salt, uint32_t *row, uint32_t *rows, uint32_t *sl) {   // the linear BC blocks
    uint32_t bpb; uint64_t base; unsigned th, td;
    CHECK(nvn_deswizzle_geom(&t->d, level, layer, row, rows, sl, &base, &th, &td, &bpb) == 0);
    uint8_t *p = malloc((size_t)*row * *rows * *sl);
    for (uint32_t z = 0; z < *sl; z++) for (uint32_t y = 0; y < *rows; y++) for (uint32_t x = 0; x < *row; x++) p[((size_t)z * *rows + y) * *row + x] = pat(x, y + z * 977, level, layer, salt);
    return p;
}
static void store_level(const tex_t *t, unsigned level, unsigned layer, unsigned salt) {
    uint32_t row, rows, sl; uint8_t *p = lin(t, level, layer, salt, &row, &rows, &sl);
    CHECK(nvn_swizzle(&t->d, level, layer, p, row, t->mem) == 0); free(p);
}
static etr_r2 o_upload(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    const tex_t *t = (const tex_t *)(uintptr_t)a0; (void)gvo(t, vw((int)a1, (int)a2));
    store_level(t, (unsigned)a1, (unsigned)a2, (unsigned)a3);
    return (etr_r2){a0, 0};
}
static etr_r2 o_nothing(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3; return (etr_r2){0, 0};
}
static void upload(const void *t, unsigned level, unsigned layer, unsigned salt) { etr_vkn_tex_hook(ETR_TEXH_UPLOAD)((uint64_t)(uintptr_t)t, level, layer, salt, 0, 0, 0, 0, 0, 0, 0, 0); }
static uint32_t g_slot;
static void submit_now(void) {
    VkCommandBuffer cb = vkn_mtf_begin(0, g_slot); g_slot ^= 1; CHECK(cb != VK_NULL_HANDLE);
    CHECK(vkn_mtf_end(0) == 0); const uint64_t s = vkn_mtf_queue(0); CHECK(s > 0); CHECK(vkn_mtf_flush() == 0); CHECK(vkn_mtf_wait(s, UINT64_MAX) == 1);
    etr_vkn_texfill_reap(); etr_vkn_bc_reap();
}
static void setup(const char *sim, const char *astc, const char *decode) {
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); unsetenv("DM_VK_NATIVE_TEXMEM_MB");
    setenv("DM_VK_NATIVE_CREATE", "0", 1); setenv("DM_VK_NATIVE_NONVN", "0", 1);
    setenv("DM_VK_NATIVE_TEXFILL_GPU", "0", 1);   // (native BC / plain textures: the CPU de-swizzle - this test runs only the BC shaders)
    if (sim) setenv("DM_GFX_SIM_GPU", sim, 1); else unsetenv("DM_GFX_SIM_GPU");
    if (astc) setenv("DM_GFX_BC_ASTC", astc, 1); else unsetenv("DM_GFX_BC_ASTC");
    if (decode) setenv("DM_GFX_BC_DECODE", decode, 1); else unsetenv("DM_GFX_BC_DECODE");
    fake_main();
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    etr_vkn_tex_set_original(ETR_TEXH_UPLOAD, o_upload); etr_vkn_tex_set_original(ETR_TEXH_UPLOAD2, o_nothing);
    etr_vkn_tex_set_original(ETR_TEXH_STREAM, o_nothing); etr_vkn_tex_set_original(ETR_TEXH_FLUSHONLY, o_nothing);
}

// ---- references and the image model ----
static uint32_t bbytes(int f) { return f == 0x41 || f == 0x42 || f == 0x45 || f == 0x46 || f == 0x49 || f == 0x4a ? 8 : 16; }
static int mipd(uint32_t s, unsigned l) { s >>= l; return s ? (int)s : 1; }
// what the image of a GPU route holds for (level, layer): ASTC 4x4 blocks (tight rows) or RGBA8 texels (tight rows, w x h)
static uint8_t *want_gpu(const tex_t *t, unsigned level, unsigned layer, unsigned salt, int astc, uint64_t *n) {
    uint32_t row, rows, sl; uint8_t *raw = lin(t, level, layer, salt, &row, &rows, &sl);
    const uint32_t bb = bbytes(t->d.format), w = (uint32_t)mipd(t->d.width, level), h = (uint32_t)mipd(t->d.height, level), bx = (w + 3) / 4, by = (h + 3) / 4;
    CHECK(row == bx * bb && rows == by);
    *n = astc ? (uint64_t)bx * by * 16 : (uint64_t)w * h * 4;
    uint8_t *o = calloc(1, *n);
    for (uint32_t y = 0; y < by; y++)
        for (uint32_t x = 0; x < bx; x++) {
            const uint8_t *blk = raw + (size_t)y * row + (size_t)x * bb; uint8_t tex[64];
            etr_bc_emu_decode_block((uint32_t)t->d.format, blk, bb, tex);
            if (astc) etr_bc_emu_encode_block((uint32_t)t->d.format, tex, blk, bb, o + ((size_t)y * bx + x) * 16);
            else for (uint32_t r = 0; r < 4; r++) for (uint32_t c = 0; c < 4; c++) if (x * 4 + c < w && y * 4 + r < h) memcpy(o + ((size_t)(y * 4 + r) * w + x * 4 + c) * 4, tex + (r * 4 + c) * 4, 4);
        }
    free(raw); return o;
}
static uint8_t *want_cpu(const tex_t *t, unsigned level, unsigned layer, unsigned salt, uint32_t bpp, uint64_t *n) {   // nvn_bc_decode of the level
    uint32_t row, rows, sl; uint8_t *raw = lin(t, level, layer, salt, &row, &rows, &sl);
    const uint32_t w = (uint32_t)mipd(t->d.width, level), h = (uint32_t)mipd(t->d.height, level);
    *n = (uint64_t)w * h * bpp * sl; uint8_t *o = calloc(1, *n);
    for (uint32_t z = 0; z < sl; z++) CHECK(nvn_bc_decode((uint32_t)t->d.format, raw + (size_t)z * row * rows, row, w, h, o + (size_t)z * w * h * bpp, (size_t)w * bpp) == 0);
    free(raw); return o;
}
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
static int gpu_is(const tex_t *t, const void *obj, unsigned level, unsigned layer, unsigned salt, int astc) {
    uint64_t n; uint8_t *w = want_gpu(t, level, layer, salt, astc, &n); const int ok = img_is(obj, level, layer, w, n); free(w); return ok;
}
static int cpu_is(const tex_t *t, const void *obj, unsigned level, unsigned layer, unsigned salt, uint32_t bpp) {
    uint64_t n; uint8_t *w = want_cpu(t, level, layer, salt, bpp, &n); const int ok = img_is(obj, level, layer, w, n); free(w); return ok;
}
static VkFormat fmt_of(const void *obj) { vkn_img *im = etr_vkn_tex_img(obj); return im ? im->d.format : VK_FORMAT_UNDEFINED; }

static uint8_t g_obj[16][0x80] __attribute__((aligned(16)));
static tex_t T[16];

static void run_astc(void) {
    setup("mali", "1", NULL);
    CHECK(etr_vkn_texfill_level() == 1);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x41, 64, 64, 1, 3, 10); tinit(g_obj[0], &T[0]);
    CHECK(fmt_of(g_obj[0]) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    vkn_bcgpu_stats g; vkn_bcgpu_get_stats(&g);
    CHECK(g.ready == 1); CHECK(g.astc == 1); CHECK(g.kat_ok & (1u << 0)); CHECK(g.kat_bad == 0); CHECK(strstr(g.line, "bad=0") != NULL);
    printf("encoder self-test: %s\n", g.line);
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x48, 32, 32, 1, 2, 11); tinit(g_obj[1], &T[1]); CHECK(fmt_of(g_obj[1]) == VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
    T[2] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x4d, 20, 12, 1, 1, 12); tinit(g_obj[2], &T[2]); CHECK(fmt_of(g_obj[2]) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    T[3] = mk_tex(NVN_TEXTURE_TARGET_CUBEMAP, 0x43, 16, 16, 1, 1, 13); tinit(g_obj[3], &T[3]); CHECK(fmt_of(g_obj[3]) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    T[4] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x49, 16, 16, 1, 1, 14); tinit(g_obj[4], &T[4]); CHECK(fmt_of(g_obj[4]) == VK_FORMAT_R8_UNORM);   // BC4: the CPU
    T[5] = mk_tex(NVN_TEXTURE_TARGET_3D, 0x41, 8, 8, 4, 1, 15); tinit(g_obj[5], &T[5]); CHECK(fmt_of(g_obj[5]) == VK_FORMAT_R8G8B8A8_UNORM);   // 3D: the CPU
    for (unsigned l = 0; l < 3; l++) upload(g_obj[0], l, 0, 1);
    for (unsigned l = 0; l < 2; l++) upload(g_obj[1], l, 0, 2);
    upload(g_obj[2], 0, 0, 3);
    for (unsigned f = 0; f < 6; f++) upload(g_obj[3], 0, f, 4 + f);
    upload(g_obj[4], 0, 0, 11); upload(g_obj[5], 0, 0, 12);
    etr_bc_stats s; etr_vkn_bc_stats(&s); CHECK(s.pending == 12);
    submit_now();
    for (unsigned l = 0; l < 3; l++) CHECK(gpu_is(&T[0], g_obj[0], l, 0, 1, 1));
    for (unsigned l = 0; l < 2; l++) CHECK(gpu_is(&T[1], g_obj[1], l, 0, 2, 1));
    CHECK(gpu_is(&T[2], g_obj[2], 0, 0, 3, 1));
    for (unsigned f = 0; f < 6; f++) CHECK(gpu_is(&T[3], g_obj[3], 0, f, 4 + f, 1));
    CHECK(cpu_is(&T[4], g_obj[4], 0, 0, 11, 1)); CHECK(cpu_is(&T[5], g_obj[5], 0, 0, 12, 4));
    etr_vkn_bc_stats(&s);
    CHECK(s.picked[ETR_BC_ASTC] == 4); CHECK(s.picked[ETR_BC_CPU] == 2); CHECK(s.picked[ETR_BC_RGBA8] == 0); CHECK(s.hidden == 6 && s.asked == 6);
    CHECK(s.fills[ETR_BC_ASTC] == 12); CHECK(s.fills[ETR_BC_CPU] == 2); CHECK(s.refused_job + s.refused_stage + s.refused_rec + s.refused_geom == 0);
    CHECK(s.pending == 0); CHECK(s.done == 12);
    vkn_bcgpu_get_stats(&g); CHECK(g.enc_dispatch >= 12); CHECK(g_emu_bad == 0); CHECK(g_dec_runs > 12); CHECK(g_enc_runs > 12);
    CHECK(g.why[VKN_BCGW_FMT] == 1); CHECK(g.why[VKN_BCGW_SHAPE] == 1);
    etr_tf_stats ts; etr_vkn_texfill_stats(&ts); CHECK(ts.staging_live == 0); CHECK(ts.decoded == 2);
    etr_vkn_bc_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_rgba8(void) {
    setup("mali", NULL, NULL);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x41, 36, 20, 1, 2, 20); tinit(g_obj[0], &T[0]); CHECK(fmt_of(g_obj[0]) == VK_FORMAT_R8G8B8A8_UNORM);
    T[1] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x4e, 16, 16, 1, 1, 21); tinit(g_obj[1], &T[1]); CHECK(fmt_of(g_obj[1]) == VK_FORMAT_R8G8B8A8_SRGB);
    vkn_bcgpu_stats g; vkn_bcgpu_get_stats(&g); CHECK(g.ready == 1); CHECK(g.astc == -1); CHECK(g.astc_off == VKN_BCAK_QCOM);
    upload(g_obj[0], 0, 0, 1); upload(g_obj[0], 1, 0, 2); upload(g_obj[1], 0, 0, 3);
    submit_now();
    CHECK(gpu_is(&T[0], g_obj[0], 0, 0, 1, 0)); CHECK(gpu_is(&T[0], g_obj[0], 1, 0, 2, 0)); CHECK(gpu_is(&T[1], g_obj[1], 0, 0, 3, 0));
    printf("GPU decoder vs nvn_bc_decode: BC1 %s, BC7 sRGB %s\n", cpu_is(&T[0], g_obj[0], 0, 0, 1, 4) ? "equal" : "differ", cpu_is(&T[1], g_obj[1], 0, 0, 3, 4) ? "equal" : "differ");
    etr_bc_stats s; etr_vkn_bc_stats(&s); CHECK(s.picked[ETR_BC_RGBA8] == 2); CHECK(s.fills[ETR_BC_RGBA8] == 3); CHECK(s.fills[ETR_BC_CPU] == 0); CHECK(s.pending == 0);
    vkn_bcgpu_get_stats(&g); CHECK(g.enc_dispatch == 0); CHECK(g.kept[VKN_BCAK_QCOM] == 2);
    etr_vkn_bc_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}
static void run_cpu(void) {
    setup("mali", "1", "cpu");
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x44, 32, 16, 1, 2, 30); tinit(g_obj[0], &T[0]); CHECK(fmt_of(g_obj[0]) == VK_FORMAT_R8G8B8A8_UNORM);
    upload(g_obj[0], 0, 0, 1); upload(g_obj[0], 1, 0, 2); submit_now();
    CHECK(cpu_is(&T[0], g_obj[0], 0, 0, 1, 4)); CHECK(cpu_is(&T[0], g_obj[0], 1, 0, 2, 4));
    vkn_bcgpu_stats g; vkn_bcgpu_get_stats(&g); CHECK(g.ready == -1); CHECK(g.why[VKN_BCGW_OFF] == 1); CHECK(g_dec_runs == 0);
    etr_bc_stats s; etr_vkn_bc_stats(&s); CHECK(s.picked[ETR_BC_CPU] == 1); CHECK(s.fills[ETR_BC_CPU] == 2);
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}
static void run_native(void) {
    setup(NULL, "1", NULL);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x41, 32, 32, 1, 1, 40); tinit(g_obj[0], &T[0]); CHECK(fmt_of(g_obj[0]) == VK_FORMAT_BC1_RGB_UNORM_BLOCK);
    upload(g_obj[0], 0, 0, 1); submit_now();
    { uint32_t row, rows, sl; uint8_t *p = lin(&T[0], 0, 0, 1, &row, &rows, &sl); CHECK(img_is(g_obj[0], 0, 0, p, (uint64_t)row * rows * sl)); free(p); }
    vkn_bcgpu_stats g; vkn_bcgpu_get_stats(&g); CHECK(g.ready == 0);   // never asked
    etr_bc_stats s; etr_vkn_bc_stats(&s); CHECK(s.asked == 1 && s.hidden == 0); CHECK(s.picked[0] + s.picked[1] + s.picked[2] == 0);
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
}
static void run_nobc(void) {   // the old profile token: BC hidden, no class modelled
    setup("nobc", "1", NULL);
    T[0] = mk_tex(NVN_TEXTURE_TARGET_2D, 0x42, 16, 16, 1, 1, 50); tinit(g_obj[0], &T[0]); CHECK(fmt_of(g_obj[0]) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    upload(g_obj[0], 0, 0, 1); submit_now(); CHECK(gpu_is(&T[0], g_obj[0], 0, 0, 1, 1));
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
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
    CHECK(run(run_astc, "run_astc", out, sizeof out) == 0);
    HAS("bc-gpu: route 2 on"); HAS("[vkn] bc (4.3): BC textures 6 (hidden by the model 6), native 0, substituted: GPU ASTC 4x4 4, GPU RGBA8 0, CPU 2");
    HAS("fills: GPU ASTC 12"); HAS("VAL 0 MK 0");
    CHECK(run(run_rgba8, "run_rgba8", out, sizeof out) == 0);
    HAS("bc-gpu: route 2 off (DM_GFX_BC_ASTC=auto on Qualcomm"); HAS("GPU RGBA8 2");
    CHECK(run(run_cpu, "run_cpu", out, sizeof out) == 0);
    CHECK(run(run_native, "run_native", out, sizeof out) == 0);
    CHECK(run(run_nobc, "run_nobc", out, sizeof out) == 0);
    if (g_fails) { printf("etr_vkn_bc_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_bc_test: %d checks passed\n", g_checks);
    return 0;
}
