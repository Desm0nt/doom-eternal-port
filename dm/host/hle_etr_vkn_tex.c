// [ETERNAL route B] Package 1.5 (docs/NATIVE_PLAN_2026-11-25.md 2.5, 2.6, 3.6; docs/native/ETR-MAP-1.md 6): textures ALONGSIDE the old
// path, the texture heap, and the censuses of plan 2.6. main = main.raw of update v983040. DM_VK_NATIVE=0 never gets here.
// Switches (read once at install, DM_VK_NATIVE=2 only):
//   DM_VK_NATIVE_TEX       1 (default) our VkImage for every NVN texture + the heap entry at registration; 0 = off (no hook, no wrapper)
//   DM_VK_NATIVE_TEXSIG    0 (default) / 2 = verify the engine's write signals against today's page watching (below)
//   DM_VK_NATIVE_TEXMEM_MB image memory route B may bind (default min(256, device-local heap / 32); 0 = images without memory)
//                          [2.12 26.11] at DM_VK_NATIVE=1 the default is the whole device-local heap (our images are the textures)
// [2.12 26.11] DM_VK_NATIVE=1: the images are FILLED from the storage on the engine's signals (hle_etr_vkn_texfill.c, DM_VK_NATIVE_TEXFILL):
//   WriteTexels / FlushTexels (after the HLE function), the GetViewOffset marks of TexUpload / TexUpload2 / StreamUpload (filled when the
//   function returns: mark()), TexFlushOnly's own return (flushonly_fill), FlushMappedRange over texture storage (the tex thread's range pass);
//   the census adds the textures a draw may sample that no fill reached (never_filled).
// [2.12b 26.11] TexFlushOnly's request = {written pointer, ..., +0x18 bytes}, not a level (flushonly_fill: the magenta of С4/1 fast27); the
//   census fills what no signal reached from storage (DM_VK_NATIVE_TEXFILL_FALLBACK, default 1); fills of one texture are ordered (fmu_of).
//   DM_VK_NATIVE_HEAP_MAX  entries of a texture / sampler heap at most (default 65536; the device limit and the pool size also cap it)
//
// The engine functions (ETR-MAP-1 6, verdict table: route_b = resource hook, module hle_etr_vkn_tex.c), hooked as OBSERVERS: the patched
// entry (ldr x16 / br x16 / .quad over the 4 prologue words, all position independent, no inbound branch into them: etr_vkn_check.py)
// reaches etr_vkn_stack_stub(hook) -> the hook runs on the host stack, calls the original (a trampoline: the 4 words + a jump to +16)
// with the same x0-x7 and 4 stack slots (0x3337064 takes 9 arguments, 0x33373a8 10; none reads v0-v7 before writing it), returns its x0/x1:
//   0x3338088 TexCreate     the only TextureBuilderSetStorage + TextureInitialize (5 callers)
//   0x3337064 TexUpload     Map + GetViewOffset + memcpy + FlushTexels, or -> 0x33373a8 (65 callers)
//   0x33373a8 TexUpload2    WriteTexels, or Map + memcpy + FlushMappedRange + FlushTexels (11 callers)
//   0x33a7490 StreamUpload  the streaming job: memcpy + FlushMappedRange + EventSignal + 0x33373a8 + FlushTexels (a job: no bl callers)
//   0x33c9ba4 TexFlushOnly  FlushTexels of texels written through a pointer (a pointer: no bl callers)
// A hook keeps a per-thread frame (function, caller), so every NVN signal inside is attributed, and counts the calls that ended
// WITHOUT any texture signal, by caller (Н3 of ETR-MAP-1: "does 0x3337064 always reach FlushTexels").
// The NVN entries (alongside wrappers, hle_etr_vkn.c etr_vkn_alongside: today's HLE function runs inside):
//   nvnTextureInitialize      the record of the texture (HLE tex_t: description, storage pointer, pool) + our VkImage (format mapped
//                             as the translator maps it, a substitute where the device lacks it: BC / ASTC / RGB / D24), memory under
//                             the cap (vkn_heap: lazy beyond it);
//   nvnTextureFinalize        the record and the image go (deferred);
//   nvnTexturePoolInitialize  our heap for that pool (one per engine texture pool);
//   nvnTexturePoolRegisterTexture  our view + the heap entry (a lazy image: the placeholder); the number-reuse census (Н4);
//   nvnTextureWriteTexels / nvnTextureFlushTexels (the HLE has no FlushTexels: its red stub is not called) / nvnMemoryPoolFlushMappedRange
//   / nvnMemoryPoolMapVirtual / nvnEventSignal  signals, counted by kind and by engine function; MapVirtual: what it maps (Н5: which
//                             textures and which of their levels, or none).
// DM_VK_NATIVE_TEXSIG=2. Today's page watching (gfx/nvn/nvn_dirty.c) publishes "these host pages were opened for a write" into a ring
// (the translator's bindless::sync reads it); this file is a second reader with its own cursor, and taps the fault handler for the
// writer's pc / lr (nvn_dirty_fault_tap, NULL unless TEXSIG=2). Every 100 ms: the events -> the textures whose storage they hit (and the
// virtual-pool textures over a written physical page, nvn_sparse_phys_users); a texture is COVERED when an engine signal on it (object
// signals: WriteTexels / FlushTexels; range signals: FlushMappedRange / MapVirtual over its storage) came within 1 s of the event, before
// or after; one still uncovered 3 s after its event is an UNCOVERED write: counted by texture and by the writing site (pc, lr; "host" =
// an HLE write such as a file read). Every 10 s a line; the first 16 uncovered writes red. This answers plan 2.6 / 3.6: can route B
// drop page watching (bindless::sync, 15 % of the translator thread) and fill textures by the engine's signals alone.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__aarch64__) && defined(__linux__)
#include <ucontext.h>
#endif
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "../gfx/vkn/vkn_rpass.h"   // [2.4] resting layouts
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_post.h"   // [4.3 28.11] etr_vkn_post_want_storage (weak)
#include "hle_etr_vkn_pool.h"
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_tex.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code
#include "hle_etr_vkn_texfill.h"   // [2.12] the fill of our images at DM_VK_NATIVE=1
// [ghost5 28.11] DM_VK_NATIVE_TEXSUM: ../gfx/nvn/nvn_texsum.c (weak: the host tests link without it; the header is not copied with them)
void dm_texsum_reg(int path, uint32_t id, uint64_t serial, const void *mem, uint64_t size, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels) __attribute__((weak));
void dm_texsum_release(int path, uint64_t serial) __attribute__((weak));
#include "hle_etr_vkn_bc.h"   // [4.3 27.11] BC on a device without BC: the GPU routes
#include "hle_etr_vkn_view.h"      // [С4/1 fast28] heap views: 3D for a 3D image, RGBX alpha; the registered view of an id
#include "hle_etr_vkn_fault.h"     // [С4/1 fast28] DM_VK_NATIVE_FAULTCHECK bit 1: a finalized texture leaves the heap
#include "hle_etr_vkn_ghost.h"     // [fast33] the ghost's storage watch (weak)
int etr_vkn_ghost_reg(uint32_t id, const void *obj, uint64_t serial, const vkn_img *img) __attribute__((weak));
void etr_vkn_ghost_census(void) __attribute__((weak));
#include "hle_etr_vkn_alias.h"     // [С4/1 fast30] textures over the same storage
#include "hle_etr_vkn_rtalias.h"   // [3.1 29.11] render targets over shared memory (DM_VK_NATIVE_RTALIAS)
#include "hle_etr_vkn_texmem.h"    // [0.7 27.11] DM_VK_NATIVE_TEXMEM: the texture memory census
#include "../gfx/vkn/vkn_tcnt.h"      // [3.14] per-thread counters (the id-view cache)
#include "hle_etr_vkn_rsort.h"        // [Р8 2.12] the address index sort

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
static const uint32_t k_hook_at[ETR_TEXH_N] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const char *const k_hook_name[ETR_TEXH_N] = {"TexCreate", "TexUpload", "TexUpload2", "StreamUpload", "TexFlushOnly"};
static const uint32_t k_hook_words[ETR_TEXH_N][4] = {   // this build's prologues (stp/sub/mov/add: position independent)
    {0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
    {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
const char *etr_vkn_tex_hook_name(int k) { return k >= 0 && k < ETR_TEXH_N ? k_hook_name[k] : "?"; }

static int g_level, g_sig, g_installed; static uint8_t *g_base; static uint64_t g_text_end;
int etr_vkn_tex_level(void) { return g_level; }
int etr_vkn_texsig_level(void) { return g_sig; }

// ---------------------------------------------------------------- the guest return address of the NVN call being served
static __thread uint64_t t_test_ra;
void etr_vkn_tex_set_test_ra(uint64_t ra) { t_test_ra = ra; }
uint64_t etr_vkn_nvn_ra(void) {
#if defined(__aarch64__) && defined(__ELF__)
    // thunk (br, x30 = game) -> _nvn_bigstack_entry (frame {x29, x30 = game}) [-> trace / prof entry] -> this wrapper: the first saved
    // lr inside main's text is the call site. x29 is this function's frame or its caller's: either way a valid frame chain.
    uint64_t fp; __asm__ volatile("mov %0, x29" : "=r"(fp));
    const uint64_t lo = (uint64_t)(uintptr_t)g_base, hi = lo + g_text_end;
    for (int i = 0; i < 6 && fp && !(fp & 15); i++) {
        const uint64_t lr = ((const uint64_t *)(uintptr_t)fp)[1] & 0x00ffffffffffffffull;   // (top byte: pointer authentication / tags)
        if (lr >= lo && lr < hi) return lr - lo;
        fp = ((const uint64_t *)(uintptr_t)fp)[0];
    }
    return 0;
#else
    return t_test_ra;
#endif
}

// ---------------------------------------------------------------- NVN -> Vulkan formats (the translator's table, xbg_game.cpp format())
static VkFormat nvn_vk_format(int f) {
    static const VkFormat t[] = {VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT,
        VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT,
        VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT,
        VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT,
        VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_SINT,
        VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16_SINT,
        VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
        VK_FORMAT_S8_UINT, VK_FORMAT_D16_UNORM, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
    if (f > 0 && f < (int)(sizeof t / sizeof *t)) return t[f];
    if (f >= 0x79 && f <= 0x94) { const int k = (f - 0x79) % 14; return (VkFormat)((int)VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * k + (f >= 0x87 ? 1 : 0)); }
    if (f >= 0x41 && f <= 0x50) {
        static const VkFormat bc[16] = {VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK,
            VK_FORMAT_BC1_RGB_SRGB_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC4_SNORM_BLOCK,
            VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_BC5_SNORM_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_BC6H_SFLOAT_BLOCK, VK_FORMAT_BC6H_UFLOAT_BLOCK};
        return bc[f - 0x41];
    }
    switch (f) {
        case 0x37: case 0x38: return VK_FORMAT_R8G8B8A8_SRGB; case 0x3d: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; case 0x3e: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case 0x3f: return VK_FORMAT_B10G11R11_UFLOAT_PACK32; case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32; case 0x6d: return VK_FORMAT_R8G8B8A8_UNORM; case 0x9a: return VK_FORMAT_B8G8R8A8_UNORM;
        default: return VK_FORMAT_UNDEFINED;
    }
}
// The format our image gets when the device lacks the engine's (stage 2 decodes / expands into it). Class for the census.
enum { SUB_NONE, SUB_BC, SUB_ASTC, SUB_RGB, SUB_DEPTH, SUB_USAGE, SUB_N };
_Static_assert((int)SUB_BC == (int)ETR_TF_SUB_BC && (int)SUB_ASTC == (int)ETR_TF_SUB_ASTC && (int)SUB_RGB == (int)ETR_TF_SUB_RGB && (int)SUB_DEPTH == (int)ETR_TF_SUB_DEPTH && (int)SUB_USAGE == (int)ETR_TF_SUB_USAGE, "texfill substitute classes");
static VkFormat substitute(VkFormat f, int *cls) {
    const int srgb = f == VK_FORMAT_BC1_RGB_SRGB_BLOCK || f == VK_FORMAT_BC1_RGBA_SRGB_BLOCK || f == VK_FORMAT_BC2_SRGB_BLOCK || f == VK_FORMAT_BC3_SRGB_BLOCK || f == VK_FORMAT_BC7_SRGB_BLOCK;
    if (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) {
        *cls = SUB_BC;
        switch (f) {
            case VK_FORMAT_BC4_UNORM_BLOCK: return VK_FORMAT_R8_UNORM; case VK_FORMAT_BC4_SNORM_BLOCK: return VK_FORMAT_R8_SNORM;
            case VK_FORMAT_BC5_UNORM_BLOCK: return VK_FORMAT_R8G8_UNORM; case VK_FORMAT_BC5_SNORM_BLOCK: return VK_FORMAT_R8G8_SNORM;
            case VK_FORMAT_BC6H_SFLOAT_BLOCK: case VK_FORMAT_BC6H_UFLOAT_BLOCK: return VK_FORMAT_R16G16B16A16_SFLOAT;
            default: return srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        }
    }
    if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) { *cls = SUB_ASTC; return ((f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) & 1) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; }
    if (f >= VK_FORMAT_R8G8B8_UNORM && f <= VK_FORMAT_R8G8B8_SRGB) { *cls = SUB_RGB; return (VkFormat)(f + (VK_FORMAT_R8G8B8A8_UNORM - VK_FORMAT_R8G8B8_UNORM)); }
    if (f >= VK_FORMAT_R16G16B16_UNORM && f <= VK_FORMAT_R16G16B16_SFLOAT) { *cls = SUB_RGB; return (VkFormat)(f + (VK_FORMAT_R16G16B16A16_UNORM - VK_FORMAT_R16G16B16_UNORM)); }
    if (f >= VK_FORMAT_R32G32B32_UINT && f <= VK_FORMAT_R32G32B32_SFLOAT) { *cls = SUB_RGB; return (VkFormat)(f + (VK_FORMAT_R32G32B32A32_UINT - VK_FORMAT_R32G32B32_UINT)); }
    if (f == VK_FORMAT_X8_D24_UNORM_PACK32) { *cls = SUB_DEPTH; return VK_FORMAT_D32_SFLOAT; }
    if (f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_S8_UINT) { *cls = SUB_DEPTH; return VK_FORMAT_D32_SFLOAT_S8_UINT; }
    *cls = SUB_NONE; return VK_FORMAT_UNDEFINED;
}

// ---------------------------------------------------------------- texture records (NVNtexture object -> ours), one mutex
typedef struct trec {
    const void *obj; uint64_t serial; uint8_t *lo; uint64_t size; const void *pool; vkn_img *img;
    nvn_texdesc d; VkFormat vf; int8_t ptype; uint8_t sub, mutable_fmt, written;
    uint64_t sig_ns, pend_ns, pend_pc, pend_lr; uint32_t unc, writes, sigs, li;   // li: index in g_live
    uint64_t reg_ns; uint32_t fills; uint8_t in_heap, used_draw;   // [2.12] first registration, subresources filled, in a heap / fetched by a draw
    uint8_t fb;                   // [2.12b] the census fallback tried it (once a texture)
    uint64_t fmask;               // [3.3b] subresources ever filled (bit i = layer * levels + level, i < 63; bit 63 = the whole texture once)
    uint8_t al;                   // [С4/1 fast30] its image is another texture's over the same storage (hle_etr_vkn_alias.c); vf = its own format
    uint32_t ids[4]; uint8_t idp[4], nids, ids_over;   // [С4/1 fast28] the (pool, id) entries it was registered at (FAULTCHECK bit 1); over 4: a scan at finalize
} trec;
enum { TR_BITS = 17, TR_N = 1 << TR_BITS };
static trec *g_tr; static uint32_t g_ntr; static _Atomic uint64_t g_tr_gen;
// the live storage spans, dense (the address index is a sorted copy: no walk over the hash table)
typedef struct { uintptr_t lo, hi; const void *obj; } tspan;
static tspan *g_live; static uint32_t g_nlive, g_caplive;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t th(const void *o) { return (uint32_t)(((uint64_t)(uintptr_t)o >> 4) * 0x9e3779b97f4a7c15ull >> (64 - TR_BITS)); }
static int tr_find(const void *o) { for (uint32_t i = th(o), k = 0; k < TR_N; k++, i = (i + 1) & (TR_N - 1)) { if (!g_tr[i].obj) return -1; if (g_tr[i].obj == o) return (int)i; } return -1; }
static trec *tr_put(const void *o) {   // under g_tmu; NULL = full
    const int f = tr_find(o); if (f >= 0) return &g_tr[f];
    if (g_ntr >= TR_N * 3 / 4) return NULL;
    uint32_t i = th(o); while (g_tr[i].obj) i = (i + 1) & (TR_N - 1);
    memset(&g_tr[i], 0, sizeof g_tr[i]); g_tr[i].obj = o; g_tr[i].ptype = -1; g_ntr++;
    return &g_tr[i];
}
static int tr_find(const void *o);
// [2.4] our image of an NVN texture (NULL = none / unknown); the record keeps it until nvnTextureFinalize (then destruction after the grace)
vkn_img *etr_vkn_tex_img(const void *tex) {
    if (!tex || !g_tr) return NULL;
    pthread_mutex_lock(&g_tmu); const int i = tr_find(tex); vkn_img *im = i >= 0 ? g_tr[i].img : NULL; pthread_mutex_unlock(&g_tmu);
    return im;
}
// [ghost6 29.11] the live images marked as scene colour targets (vkn_img.lclr, hle_etr_vkn_loadclr.c) - [ghost6b] or every GPU-written one - each once; a level load only
uint32_t etr_vkn_tex_lclr_imgs(vkn_img **out, uint32_t cap, int wide) {   // [ghost6b] wide: every GPU-written image instead
    if (!g_tr || !out || !cap) return 0;
    uint32_t n = 0;
    pthread_mutex_lock(&g_tmu);
    for (uint32_t i = 0; i < TR_N && n < cap; i++) {
        vkn_img *im = g_tr[i].obj ? g_tr[i].img : NULL;
        if (!im || !__atomic_load_n(wide ? &im->gpu_written : &im->lclr, __ATOMIC_RELAXED)) continue;
        int dup = 0; for (uint32_t j = 0; j < n && !dup; j++) dup = out[j] == im;
        if (!dup) out[n++] = im;
    }
    pthread_mutex_unlock(&g_tmu);
    return n;
}
// [С4/1 fast30] the same + the format the texture renders in when its image is another texture's of another format (0 = the image's)
vkn_img *etr_vkn_tex_img_fmt(const void *tex, VkFormat *fmt) {
    *fmt = VK_FORMAT_UNDEFINED;
    if (!tex || !g_tr) return NULL;
    pthread_mutex_lock(&g_tmu); const int i = tr_find(tex); vkn_img *im = i >= 0 ? g_tr[i].img : NULL;
    if (im && g_tr[i].al && g_tr[i].vf != im->d.format) *fmt = g_tr[i].vf;
    pthread_mutex_unlock(&g_tmu);
    return im;
}
// [2.12] the fill's view of a record (a copy under the lock; 0 = not a texture we know)
static int tf_get(const void *tex, etr_tf_tex *o) {
    if (!tex || !g_tr) return 0;
    pthread_mutex_lock(&g_tmu);
    const int i = tr_find(tex);
    if (i >= 0) { const trec *r = &g_tr[i]; o->obj = r->obj; o->serial = r->serial; o->img = r->img; o->d = r->d; o->mem = r->lo; o->size = r->size; o->pool = r->pool; o->vf = r->vf; o->sub = r->sub; o->ptype = r->ptype; }
    pthread_mutex_unlock(&g_tmu);
    return i >= 0;
}
static void tf_done(const etr_tf_tex *t, int n) {   // the record of this very texture (same serial) counts its fills
    if (n <= 0) return;
    pthread_mutex_lock(&g_tmu); const int i = tr_find(t->obj); if (i >= 0 && g_tr[i].serial == t->serial) g_tr[i].fills += (uint32_t)n; pthread_mutex_unlock(&g_tmu);
}
static _Atomic uint64_t c_tf_noview_out, c_tf_fo_queued, c_tf_marks_lost, c_tf_unknown;
// [2.12b 26.11] the fill order of ONE texture: every fill (an object signal, a mark, TexFlushOnly, the range pass, the census fallback) takes
// the stripe of its object around "copy the record, snapshot + record, count", so the census fallback never queues an older snapshot after
// a newer signal fill of the same texture (the prologue runs fills in the order they were recorded). Lock order: stripe -> g_tmu (short),
// stripe -> the frame queue's lock (vkn_mtf_prologue); nothing takes a stripe while holding either.
enum { FSTRIPES = 64 };
static pthread_mutex_t g_fmu[FSTRIPES] = {[0 ... FSTRIPES - 1] = PTHREAD_MUTEX_INITIALIZER};
static pthread_mutex_t *fmu_of(const void *o) { return &g_fmu[(uint32_t)(((uint64_t)(uintptr_t)o >> 4) * 0x9e3779b97f4a7c15ull >> 58)]; }
// [3.3b 29.11] the subresources of a texture ever filled (trec.fmask): TexFlushOnly's range fill adds every one never filled (its image is
// undefined there, the storage is what NVN samples). Recorded where it is cheap (whole fills, marks, TexFlushOnly); a fill not recorded only
// makes a later TexFlushOnly fill that subresource again (never fewer).
static uint64_t fm_get(const etr_tf_tex *t) {
    pthread_mutex_lock(&g_tmu); const int i = tr_find(t->obj); const uint64_t m = i >= 0 && g_tr[i].serial == t->serial ? g_tr[i].fmask : 0; pthread_mutex_unlock(&g_tmu);
    return m;
}
static void fm_or(const etr_tf_tex *t, uint64_t bits) {
    if (!bits) return;
    pthread_mutex_lock(&g_tmu); const int i = tr_find(t->obj); if (i >= 0 && g_tr[i].serial == t->serial) g_tr[i].fmask |= bits; pthread_mutex_unlock(&g_tmu);
}
static unsigned fm_levels(const etr_tf_tex *t) { return (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || t->d.target == NVN_TEXTURE_TARGET_BUFFER ? 1 : t->d.levels ? (unsigned)t->d.levels : 1; }
static uint64_t fm_bits(const etr_tf_tex *t, unsigned level, unsigned layer0, unsigned nlayers) {   // (nlayers 0: to the last layer)
    nvn_texlayout L; nvn_tex_layout(&t->d, &L);
    const unsigned lv = fm_levels(t), layers = (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || t->d.target == NVN_TEXTURE_TARGET_BUFFER || !L.layers ? 1 : L.layers;
    const unsigned l1 = !nlayers || layer0 + nlayers > layers ? layers : layer0 + nlayers;
    uint64_t b = 0;
    for (unsigned ly = layer0; ly < l1; ly++) { const unsigned i = ly * lv + level; if (i < 63) b |= 1ull << i; }
    return b;
}
// every level, every layer of t (a LINEAR texture: its one subresource)
static int tf_whole(const etr_tf_tex *t, int kind) {
    const unsigned lv = (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) ? 1 : t->d.levels ? (unsigned)t->d.levels : 1;
    int n = 0;
    etr_vkn_texfill_batch_begin();   // [3.4] every level of the texture: one prologue record
    for (unsigned l = 0; l < lv; l++) n += etr_vkn_texfill(t, kind, l, 0, 0);
    const int lost = etr_vkn_texfill_batch_end(); n -= lost;
    if (n && !lost) fm_or(t, ~0ull);   // [3.3b]
    return n;
}
// fill (level, layers) of the texture object `tex` (nlayers 0 = from layer0 to the last)
static int tf_fill(const void *tex, int kind, unsigned level, unsigned layer0, unsigned nlayers) {
    const uint64_t t0 = vkn_now_ns();   // [3.4]
    pthread_mutex_t *m = fmu_of(tex); pthread_mutex_lock(m);
    etr_tf_tex t; int n = 0;
    if (!tf_get(tex, &t)) atomic_fetch_add_explicit(&c_tf_unknown, 1, memory_order_relaxed);
    else { n = etr_vkn_texfill(&t, kind, level, layer0, nlayers); tf_done(&t, n); if (n) fm_or(&t, fm_bits(&t, level, layer0, nlayers)); }
    pthread_mutex_unlock(m);
    etr_vkn_texfill_sig_time(kind, t0);
    return n;
}
static void live_set(trec *r) {   // under g_tmu: r's span into g_live (new or updated)
    if (r->li < g_nlive && g_live[r->li].obj == r->obj) { g_live[r->li].lo = (uintptr_t)r->lo; g_live[r->li].hi = (uintptr_t)r->lo + r->size; return; }
    if (g_nlive == g_caplive) { tspan *n = realloc(g_live, sizeof *n * (g_caplive * 2 + 1024)); if (!n) { r->li = ~0u; return; } g_live = n; g_caplive = g_caplive * 2 + 1024; }
    r->li = g_nlive; g_live[g_nlive].lo = (uintptr_t)r->lo; g_live[g_nlive].hi = (uintptr_t)r->lo + r->size; g_live[g_nlive].obj = r->obj; g_nlive++;
}
static void live_del(uint32_t li, const void *o) {   // under g_tmu: swap-remove
    if (li >= g_nlive || g_live[li].obj != o) return;
    g_live[li] = g_live[--g_nlive];
    if (li < g_nlive) { const int j = tr_find(g_live[li].obj); if (j >= 0) g_tr[j].li = li; }
}
static void tr_del(const void *o) {   // under g_tmu
    int i = tr_find(o); if (i < 0) return;
    live_del(g_tr[i].li, o);
    g_tr[i].obj = NULL; g_ntr--;
    for (uint32_t j = ((uint32_t)i + 1) & (TR_N - 1); g_tr[j].obj; j = (j + 1) & (TR_N - 1)) {
        const uint32_t h = th(g_tr[j].obj);
        if (((j - h) & (TR_N - 1)) >= ((j - (uint32_t)i) & (TR_N - 1))) { g_tr[i] = g_tr[j]; g_tr[j].obj = NULL; i = (int)j; }
    }
}

// ---------------------------------------------------------------- counters
enum { SIG_WRITE, SIG_FLUSH, SIG_RANGE, SIG_MAPV, SIG_EVENT, SIG_N };
static const char *const k_sig_name[SIG_N] = {"WriteTexels", "FlushTexels", "FlushMappedRange", "MapVirtual", "EventSignal"};
static _Atomic uint64_t c_sig[SIG_N], c_sig_in[ETR_TEXH_N + 1][SIG_N], c_sig_notex[SIG_N];   // [ETR_TEXH_N] = outside every hooked function
static _Atomic uint64_t c_hcall[ETR_TEXH_N], c_hnosig[ETR_TEXH_N];
static _Atomic uint64_t c_made, c_fin, c_noimg, c_buffer_tex, c_unsup, c_sub[SUB_N], c_ptype[10], c_rt, c_storage, c_full, c_reinit;
static _Atomic uint64_t c_reg, c_reg_new, c_reg_same, c_reuse_alive, c_reuse_freed, c_reg_lazy, c_reg_noview, c_reg_out, c_reg_unknown, c_reg_nopool;
static _Atomic uint64_t c_mapv_req, c_mapv_bytes, c_mapv_tex, c_mapv_lvl[4], c_mapv_none, c_mapv_unmap, c_sigring_lost;
// callers of the hooked functions (the "no signal" ones are the Н3 answer): small open-addressing tables
enum { CALLERS = 64 };
typedef struct { _Atomic uint64_t key; _Atomic uint64_t calls, nosig; } ccount;
static ccount g_callers[ETR_TEXH_N][CALLERS]; static _Atomic uint64_t c_callers_lost;
static ccount *caller_slot(int k, uint64_t off) {
    const uint64_t key = off + 1;
    for (uint32_t i = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 58), n = 0; n < CALLERS; i = (i + 1) % CALLERS, n++) {
        uint64_t v = atomic_load_explicit(&g_callers[k][i].key, RLX);
        if (v == key) return &g_callers[k][i];
        if (!v) { if (atomic_compare_exchange_strong(&g_callers[k][i].key, &v, key) || v == key) return &g_callers[k][i]; }
    }
    atomic_fetch_add_explicit(&c_callers_lost, 1, RLX); return NULL;
}

// ---------------------------------------------------------------- the per-thread engine frame
typedef struct { uint8_t k; uint64_t caller; uint32_t sigs0; } tframe;
static __thread tframe t_fr[8]; static __thread int t_depth; static __thread uint32_t t_sigs;
int etr_vkn_tex_frame(uint64_t *caller) {
    const int d = t_depth < 8 ? t_depth : 8;
    if (!d) { if (caller) *caller = 0; return 0; }
    if (caller) *caller = t_fr[d - 1].caller;
    return t_fr[d - 1].k + 1;
}
static void sig_count(int kind, int hit_tex) {
    atomic_fetch_add_explicit(&c_sig[kind], 1, RLX);
    const int f = etr_vkn_tex_frame(NULL);
    atomic_fetch_add_explicit(&c_sig_in[f ? f - 1 : ETR_TEXH_N][kind], 1, RLX);
    if (!hit_tex) atomic_fetch_add_explicit(&c_sig_notex[kind], 1, RLX);
    if (kind != SIG_EVENT) t_sigs++;
}

// ---------------------------------------------------------------- [2.12] fill marks: nvnTextureGetViewOffset inside an engine function
// TexUpload (0x3337064, the direct path for [img+0xb1] bit 1), TexUpload2 (0x33373a8, LINEAR textures) and StreamUpload (0x33a7490, [job+0x61]
// bit 1) write a level / layer with Map(pool) + GetViewOffset(texture, view: SetLayers(layer, 1) + SetLevels(level, 1)) + memcpy (main.raw:
// 0x33371fc / 0x33376f4 / 0x33a7824; every caller passes ONE level of ONE layer and its size, e.g. 0x33ba2a0..0x33ba350 a level each), and
// FlushTexels only for pool type 1 (CPU-cached, [block+0x1a] bits 11-12 = 1: 0x3337230 / 0x33a7868) - textures live in types 2 / 3 / 7, so
// on Eternal the memcpy has NO NVN signal (C4/1: FlushTexels 0, TexUpload "no signal" 43 211 of 43 593). The GetViewOffset names the
// subresource; the memcpy follows it inside the same function, so the mark is filled when that engine function returns (marks made at a
// deeper frame than the returning one). A GetViewOffset outside every hooked function (0x33b3d50: hands out level pointers for a later CPU
// write, which TexFlushOnly signals) is counted, not filled.
// [3.3 29.11] "marks lost" (g6b-1-wide: 5, around level load #2; f39: 45): an engine call still running had MARKS marks pending (an upload
// loop of one texture's layers / levels inside one hooked call: #55 has 1536 layers x 7 levels), so marks_flush(0) filled them before the
// memcpy of the active call ended (stale). Now (DM_VK_NATIVE_FLUSHRANGE >= 1): a mark merges into a pending one of the same texture, level,
// depth and function when its layers touch or overlap (a layer loop = one mark a level), a repeat is dropped; when the list is still full,
// every pending mark of one texture (the new mark's, else the one with most marks) becomes ONE "whole texture" mark at the shallowest of
// their depths: filled whole when that call returns - after every memcpy it covers, never early (counted "collapsed"). Only 256 different
// textures pending at once in running calls still flush early ("lost", red). =0: as before.
static int g_frange = 1;   // [3.3] DM_VK_NATIVE_FLUSHRANGE (TexFlushOnly below; the marks use it too)
typedef struct { const void *t; uint16_t level, layer, n; uint8_t depth, k, whole; } tmark;
enum { MARKS = 256 };   // [fast40] 32 overflowed 46 times in f39-g1-fbd1 and flushed in-progress uploads early
static __thread tmark t_mk[MARKS]; static __thread int t_nmk;
static _Atomic uint64_t c_tf_marks_merged, c_tf_marks_collapsed;
static int tf_kind_of_hook(int k) { return k == ETR_TEXH_UPLOAD ? ETR_TF_UPLOAD : k == ETR_TEXH_UPLOAD2 ? ETR_TF_UPLOAD2 : k == ETR_TEXH_STREAM ? ETR_TF_STREAM : k == ETR_TEXH_FLUSHONLY ? ETR_TF_FLUSHONLY : ETR_TF_OTHER; }
static int tf_fill_whole(const void *tex, int kind) {
    const uint64_t t0 = vkn_now_ns();   // [3.4]
    pthread_mutex_t *m = fmu_of(tex); pthread_mutex_lock(m);
    etr_tf_tex t; int n = 0;
    if (!tf_get(tex, &t)) atomic_fetch_add_explicit(&c_tf_unknown, 1, memory_order_relaxed);
    else { n = tf_whole(&t, kind); tf_done(&t, n); }
    pthread_mutex_unlock(m);
    etr_vkn_texfill_sig_time(kind, t0);
    return n;
}
static void marks_flush(int above) {   // every mark made at a frame depth > above (the functions that returned)
    int keep = 0;
    for (int i = 0; i < t_nmk; i++) {
        if (t_mk[i].depth <= above) { t_mk[keep++] = t_mk[i]; continue; }
        const tmark m = t_mk[i]; int dup = 0;
        for (int j = 0; j < i && !dup; j++) dup = t_mk[j].depth > above && t_mk[j].t == m.t && (t_mk[j].whole || (!m.whole && t_mk[j].level == m.level && t_mk[j].layer == m.layer && t_mk[j].n == m.n));
        if (dup) continue;
        if (m.whole) tf_fill_whole(m.t, tf_kind_of_hook(m.k));
        else tf_fill(m.t, tf_kind_of_hook(m.k), m.level, m.layer, m.n);
    }
    t_nmk = keep;
}
static int marks_collapse(const void *t) {   // every pending mark of t -> one whole mark (at their shallowest depth); the marks freed
    int keep = 0, cnt = 0; tmark w = {0};
    for (int i = 0; i < t_nmk; i++) {
        if (t_mk[i].t != t) { t_mk[keep++] = t_mk[i]; continue; }
        if (!cnt || t_mk[i].depth < w.depth) w = t_mk[i];
        cnt++;
    }
    if (!cnt) return 0;
    w.whole = 1; w.level = 0; w.layer = 0; w.n = 0;
    t_mk[keep++] = w; t_nmk = keep;
    return cnt - 1;
}
static void mark(const void *t, unsigned level, unsigned layer, unsigned n) {
    if (!t_depth) { atomic_fetch_add_explicit(&c_tf_noview_out, 1, RLX); return; }
    const int d = t_depth < 8 ? t_depth : 8; const uint8_t k = t_fr[d - 1].k;
    if (g_frange) {
        for (int i = t_nmk - 1; i >= 0; i--) {
            tmark *p = &t_mk[i];
            if (p->t != t || p->depth != (uint8_t)t_depth || p->k != k) continue;
            if (p->whole) { atomic_fetch_add_explicit(&c_tf_marks_merged, 1, RLX); return; }   // (already the whole texture at this call's return)
            if (p->level != level || layer > (unsigned)p->layer + p->n || (unsigned)p->layer > layer + n) continue;
            const unsigned lo = layer < p->layer ? layer : p->layer, hi = layer + n > (unsigned)p->layer + p->n ? layer + n : (unsigned)p->layer + p->n;
            if (hi - lo > 0xffff) continue;
            p->layer = (uint16_t)lo; p->n = (uint16_t)(hi - lo);
            atomic_fetch_add_explicit(&c_tf_marks_merged, 1, RLX); return;
        }
    }
    if (t_nmk == MARKS) {
        marks_flush(t_depth);   // flush only returned calls first; never cut short the active call's memcpy
        if (t_nmk == MARKS && g_frange) {
            int freed = marks_collapse(t);
            if (!freed) {   // the texture with most pending marks
                const void *best = NULL; int bc = 1;
                for (int i = 0; i < t_nmk; i++) { int c = 0; for (int j = 0; j < t_nmk; j++) c += t_mk[j].t == t_mk[i].t; if (c > bc) { bc = c; best = t_mk[i].t; } }
                if (best) freed = marks_collapse(best);
            }
            if (freed) atomic_fetch_add_explicit(&c_tf_marks_collapsed, 1, RLX);
            for (int i = 0; i < t_nmk; i++) if (t_mk[i].t == t && t_mk[i].whole && t_mk[i].depth <= (uint8_t)t_depth) { atomic_fetch_add_explicit(&c_tf_marks_merged, 1, RLX); return; }   // (t itself collapsed: covered)
        }
        if (t_nmk == MARKS) { atomic_fetch_add_explicit(&c_tf_marks_lost, 1, RLX); marks_flush(0); }
    }
    t_mk[t_nmk++] = (tmark){t, (uint16_t)level, (uint16_t)layer, (uint16_t)n, (uint8_t)t_depth, k, 0};
}
// TexFlushOnly (0x33c9ba4, slot +0x10 of the streamed image's vtable 0x65b21f8, called from the two stream decoders 0x33ab0c0 / 0x33abbf0 at
// 0x33ab1a8 / 0x33abce0 when a texture's stream is complete): x0 = the engine's streamed image: [x0+0x61] bit 1 = direct storage (else the
// request goes to the engine's upload queue 0x33c99b4, which ends in TexUpload / TexUpload2); [x0+0x78] = its NVN record, word 0 = the
// NVNtexture. The FlushTexels it makes is for pool type 1 only ([rec+0x1a] bits 11-12): the return is the signal.
// [2.12b 26.11] THE REQUEST (x1) IS NOT A LEVEL: both decoders build it on their stack as {+0 the destination pointer = slot +8 of the same
// vtable (0x33c9b9c: `ldr x0, [x0, #0x40]`, the image's direct storage pointer), +8 the decoder's argument, +0x10..0x17 zero, +0x18 u32 the
// BYTES the decoder wrote there (0x33ab198: [job+0x20] = the expected output it compares the produced count with; 0x33abcd0: [job+0x10] =
// the sum of the memcpy'd chunks), +0x1c..0x2b zero}. TexFlushOnly itself reads +0x18 as a level (an engine bug that only a type-1 pool would
// show). Round 1 filled "level = the byte count": every one of the 5338 calls of С4/1 fast27 was refused (geometry, level >= levels) and the
// 109 streamed ASTC textures of virtual pools stayed all-zero = MAGENTA. Now: the written range [ptr, ptr + bytes) inside the texture's
// storage -> the subresources it overlaps (etr_vkn_texfill_range); a pointer outside the storage or bytes < 16 -> the whole texture.
// [3.3 29.11] DM_VK_NATIVE_FLUSHRANGE. THE POINTER (main.raw): the request's +0 is slot +8 of the streamed image's vtable, 0x33c9b9c
// `ldr x0, [x0, #0x40]` = [img+0x40]; for a texture of a VIRTUAL pool (pool type 7, all 13 151 "outside" signals of g6b-1-wide) that is the
// CPU address of the PHYSICAL pages behind the texture (route B 3.4: physical pools at 0x12c2000000.. on our exportable memory; the virtual
// storage 0x6d89.. aliases them), so it is never inside the storage. Both decoders write exactly [ptr, ptr + bytes) (0x33ab0c0: the
// decompressor at ptr + its output count up to [job+0x20]; 0x33abbf0: memcpy chunks at ptr + [job+0x18] up to [job+0x10]; reference:
// dm/host/tests/etr_vkn_frange_ref.py runs both in unicorn). =1 (default): those physical bytes -> the part of the storage that shows them
// through our page map (etr_vkn_pool_virt_written, byte exact) -> the subresources it overlaps; the whole texture only when that is not
// known (the storage is not a virtual range of ours, the written pages are not mapped into it yet - MapVirtual's own range fill follows -,
// fewer than 16 bytes), with the reason counted and the first 8 named. =0: as before (outside = the whole texture). =2: the range is
// derived and checked, the whole texture filled: every subresource whose storage bytes changed since the texture's previous TexFlushOnly
// (the first time: is not all zero) must lie in the range, else a red line "range missed".
// (g_frange: declared above the fill marks)
enum { FO_NOTVIRT, FO_UNMAPPED, FO_SMALL, FO_OLD, FO_WHY_N };
static const char *const k_fo_why[FO_WHY_N] = {"the storage is not a virtual range of ours", "the written pages are not mapped into its storage",
                                               "fewer than 16 bytes", "DM_VK_NATIVE_FLUSHRANGE=0"};
static _Atomic uint64_t c_tf_fo_range, c_tf_fo_phys, c_tf_fo_whole, c_tf_fo_outside, c_tf_fo_subres, c_tf_fo_why[FO_WHY_N]; static _Atomic int g_fo_red;
static _Atomic uint64_t c_fv_sig, c_fv_sub, c_fv_bad, c_fv_never, c_fv_saved; static _Atomic int g_fv_red;   // [3.3b] c_fv_never: never-filled subresources outside the range
int etr_vkn_tex_flushrange_level(void) { return g_frange; }
void etr_vkn_tex_flushrange_set(int v) { g_frange = v < 0 ? 0 : v > 2 ? 2 : v; }
// the storage span of every subresource (layer-major as etr_vkn_texfill_range; a LINEAR / buffer texture: one), clamped to the storage
static unsigned fo_subs(const etr_tf_tex *t, uint64_t (*out)[2], unsigned cap, unsigned *nlv) {
    nvn_texlayout L; nvn_tex_layout(&t->d, &L);
    if ((t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || t->d.target == NVN_TEXTURE_TARGET_BUFFER) { *nlv = 1; if (!cap) return 0; out[0][0] = 0; out[0][1] = L.size < t->size ? L.size : t->size; return 1; }
    const unsigned levels = t->d.levels ? (unsigned)t->d.levels : 1, layers = L.layers ? L.layers : 1; unsigned n = 0;
    *nlv = levels;
    for (unsigned ly = 0; ly < layers; ly++)
        for (unsigned lv = 0; lv < levels && n < cap; lv++, n++) {
            const uint64_t lo = (uint64_t)ly * L.layer_size + nvn_tex_level_offset(&t->d, lv), hi = (uint64_t)ly * L.layer_size + nvn_tex_level_offset(&t->d, lv + 1);
            out[n][0] = lo < t->size ? lo : t->size; out[n][1] = hi < t->size ? hi : t->size;
        }
    return n;
}
// =2: the hashes of every subresource's storage at the previous TexFlushOnly of a texture (by serial; at most FV_N textures, then the oldest goes)
enum { FV_N = 4096, FV_SUBS = 4096 };
typedef struct { uint64_t serial; unsigned n; uint64_t *h; } fvrec;
static fvrec g_fv[FV_N]; static uint32_t g_fv_next; static pthread_mutex_t g_fv_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t fv_hash(const uint8_t *p, uint64_t n, int *nonzero) {
    uint64_t h = 0xcbf29ce484222325ull ^ n, i = 0; int nz = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); nz |= w != 0; h = (h ^ w) * 0x100000001b3ull; h ^= h >> 29; }
    for (; i < n; i++) { nz |= p[i] != 0; h = (h ^ p[i]) * 0x100000001b3ull; }
    *nonzero = nz; return h;
}
static void fo_verify(const etr_tf_tex *t, uint64_t off, uint64_t len) {
    static uint64_t sp[FV_SUBS][2]; unsigned nlv = 1;   // (under g_fv_mu)
    pthread_mutex_lock(&g_fv_mu);
    const unsigned n = fo_subs(t, sp, FV_SUBS, &nlv);
    fvrec *r = NULL;
    for (uint32_t i = 0; i < FV_N && !r; i++) if (g_fv[i].h && g_fv[i].serial == t->serial) r = &g_fv[i];
    if (!r) { r = &g_fv[g_fv_next++ % FV_N]; free(r->h); r->h = NULL; r->n = 0; }
    const int first = r->n != n || !r->h;
    if (first) { free(r->h); r->h = calloc(n ? n : 1, sizeof *r->h); r->n = r->h ? n : 0; }
    r->serial = t->serial;
    // [3.3b] judged against what =1 fills: the range + every subresource never filled (trec.fmask before this signal; > 63 subresources:
    // all of them until one whole fill). Round 1 judged a first signal against zero storage and reported the non-zero tail apart ("on a first
    // signal", not counted as missed): exactly the subresources =1 left unfilled (fast45 magenta) - now they are what =1 fills, and a change
    // outside that set is RANGE MISSED, first signal or not.
    const uint64_t fm = fm_get(t); const int big = n > 63;
    unsigned bad = 0, inr = 0, bad_sub = 0;
    for (unsigned i = 0; i < n; i++) {
        int nz; const uint64_t h = fv_hash(t->mem + sp[i][0], sp[i][1] - sp[i][0], &nz);
        const int never = big ? !(fm >> 63) : !((fm >> i) & 1);
        const int inrange = sp[i][1] > sp[i][0] && sp[i][0] < off + len && off < sp[i][1], in = inrange || never;
        inr += (unsigned)in;
        if (never && !inrange) atomic_fetch_add_explicit(&c_fv_never, 1, RLX);
        const int changed = !first && h != r->h[i];   // (a first signal: never-filled ones are in the set, filled ones cannot be judged yet)
        (void)nz;
        if (changed && !in) { if (!bad) bad_sub = i; bad++; }
        if (r->h) r->h[i] = h;
    }
    const uint64_t blo = n ? sp[bad_sub][0] : 0, bhi = n ? sp[bad_sub][1] : 0;
    pthread_mutex_unlock(&g_fv_mu);
    atomic_fetch_add_explicit(&c_fv_sig, 1, RLX); atomic_fetch_add_explicit(&c_fv_sub, n, RLX); atomic_fetch_add_explicit(&c_fv_saved, n - inr, RLX);
    if (bad) {
        atomic_fetch_add_explicit(&c_fv_bad, 1, RLX);
        if (atomic_fetch_add(&g_fv_red, 1) < 8)
            LOG(RED "[vkn] texfill: DM_VK_NATIVE_FLUSHRANGE=2: TexFlushOnly of texture #%llu (format %#x %ux%u, %u levels, pool type %d): the range %#llx+%#llx missed %u changed subresource(s) of %u (first: level %u layer %u, storage %#llx..%#llx)%s",
                (unsigned long long)t->serial, t->d.format, t->d.width, t->d.height, t->d.levels, t->ptype, (unsigned long long)off, (unsigned long long)len, bad, n,
                bad_sub % nlv, bad_sub / nlv, (unsigned long long)blo, (unsigned long long)bhi, "");
    }
}
// [3.3b 29.11] PHONE fast45 (s3-2-new / s3-4-new): magenta / pink rims and lettering on the arches with =1, none with =2 / =0. The streams
// write only their levels (#10530 ASTC 40x40, 4 levels: 0+0x400 = level 0), the mip tail is ALREADY in the storage at the first signal (=2:
// 11 631 of 13 164 first signals had non-zero subresources outside the range; never a change outside it later) - written earlier without a
// signal, or left in recycled physical pages: on Switch the GPU samples those bytes; our image there was never filled = undefined (ASTC:
// the error colour). Now the range fill also fills every subresource of the texture never filled before (trec.fmask), from its storage; a
// texture of more than 63 subresources: the whole texture until it was filled whole once.
static _Atomic uint64_t c_tf_fo_first;   // subresources outside the range filled because they were never filled
static int fo_fill(const etr_tf_tex *t, uint64_t off, uint64_t len) {
    static __thread uint64_t sp[64][2]; unsigned nlv = 1;
    const uint64_t m = fm_get(t);
    nvn_texlayout L; nvn_tex_layout(&t->d, &L);
    const unsigned levels = fm_levels(t), layers = (t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || t->d.target == NVN_TEXTURE_TARGET_BUFFER || !L.layers ? 1 : L.layers;
    if ((uint64_t)levels * layers > 63) {
        if (!(m >> 63)) { const int n = tf_whole(t, ETR_TF_FLUSHONLY); atomic_fetch_add_explicit(&c_tf_fo_first, (uint64_t)n, RLX); return n; }
        return etr_vkn_texfill_range(t, ETR_TF_FLUSHONLY, off, len);
    }
    const unsigned ns = fo_subs(t, sp, 64, &nlv);
    int n = 0; uint64_t got = 0;
    etr_vkn_texfill_batch_begin();   // [3.4] the range + the never-filled ones: one prologue record
    for (unsigned i = 0; i < ns; i++) {
        const int in = sp[i][1] > sp[i][0] && sp[i][0] < off + len && off < sp[i][1], never = !((m >> i) & 1);
        if (!in && !never) continue;
        const int k = etr_vkn_texfill(t, ETR_TF_FLUSHONLY, i % nlv, i / nlv, 1);
        if (k > 0) { got |= 1ull << i; n += k; if (!in) atomic_fetch_add_explicit(&c_tf_fo_first, (uint64_t)k, RLX); }
    }
    const int lost = etr_vkn_texfill_batch_end(); n -= lost;
    if (!lost) fm_or(t, got);   // (a refused record: nothing marked, the next TexFlushOnly fills them again)
    return n;
}
static void flushonly_fill(uint64_t a0, uint64_t a1) {
    const uint8_t *o = (const uint8_t *)(uintptr_t)a0, *rq = (const uint8_t *)(uintptr_t)a1;
    if (!o || !rq) return;
    if (!(o[0x61] & 2)) { atomic_fetch_add_explicit(&c_tf_fo_queued, 1, RLX); return; }
    const uint8_t *w; memcpy(&w, o + 0x78, sizeof w);
    const void *tex = NULL; if (w) memcpy(&tex, w, sizeof tex);
    if (!tex) return;
    const uint8_t *ptr; memcpy(&ptr, rq, sizeof ptr);
    uint32_t bytes; memcpy(&bytes, rq + 0x18, sizeof bytes);
    const uint64_t t0 = vkn_now_ns();   // [3.4]
    pthread_mutex_t *m = fmu_of(tex); pthread_mutex_lock(m);
    etr_tf_tex t; int n = 0;
    if (!tf_get(tex, &t)) atomic_fetch_add_explicit(&c_tf_unknown, 1, RLX);
    else {
        const int mode = g_frange;
        const int inside = ptr && t.mem && ptr >= t.mem && ptr < t.mem + t.size;
        uint64_t off = 0, len = 0; int why = -1, phys = 0;
        if (bytes < 16) why = FO_SMALL;
        else if (inside) { off = (uint64_t)(ptr - t.mem); len = bytes < t.size - off ? bytes : t.size - off; }
        else if (!mode) why = FO_OLD;
        else {
            const int r = t.mem && ptr ? etr_vkn_pool_virt_written(t.mem, t.size, ptr, bytes, &off, &len) : -1;
            if (r > 0) phys = 1; else why = r < 0 ? FO_NOTVIRT : FO_UNMAPPED;
        }
        if (!inside) atomic_fetch_add_explicit(&c_tf_fo_outside, 1, RLX);
        if (why < 0) {
            if (mode == 2) { fo_verify(&t, off, len); n = tf_whole(&t, ETR_TF_FLUSHONLY); }   // (=2: derived and checked, filled whole)
            else n = fo_fill(&t, off, len);   // [3.3b] the range + every subresource never filled
            atomic_fetch_add_explicit(&c_tf_fo_range, 1, RLX);
            if (phys) atomic_fetch_add_explicit(&c_tf_fo_phys, 1, RLX);
        } else {
            n = tf_whole(&t, ETR_TF_FLUSHONLY);
            atomic_fetch_add_explicit(&c_tf_fo_whole, 1, RLX); atomic_fetch_add_explicit(&c_tf_fo_why[why], 1, RLX);
            if (atomic_fetch_add(&g_fo_red, 1) < 8)
                LOG(RED "[vkn] texfill: TexFlushOnly of texture #%llu (format %#x %ux%u, %u levels, pool type %d): the written pointer %p (+%u bytes), storage %p+%#llx: the whole texture filled (%s)",
                    (unsigned long long)t.serial, t.d.format, t.d.width, t.d.height, t.d.levels, t.ptype, (const void *)ptr, bytes, (const void *)t.mem, (unsigned long long)t.size, k_fo_why[why]);
        }
        tf_done(&t, n);
        atomic_fetch_add_explicit(&c_tf_fo_subres, (uint64_t)n, RLX);
    }
    pthread_mutex_unlock(m);
    etr_vkn_texfill_sig_time(ETR_TF_FLUSHONLY, t0);
}

// ---------------------------------------------------------------- range signals (FlushMappedRange / MapVirtual): queued for the tex thread
typedef struct { uintptr_t lo; uint64_t n, ns; uint8_t kind; } rsig;
enum { RS_N = 8192 };
static rsig g_rs[RS_N]; static uint32_t g_rs_head, g_rs_tail; static pthread_mutex_t g_rs_mu = PTHREAD_MUTEX_INITIALIZER;
static void rsig_push(const void *lo, uint64_t n, int kind) {
    pthread_mutex_lock(&g_rs_mu);
    if (g_rs_head - g_rs_tail >= RS_N) { g_rs_tail++; atomic_fetch_add_explicit(&c_sigring_lost, 1, RLX); }
    rsig *r = &g_rs[g_rs_head++ % RS_N]; r->lo = (uintptr_t)lo; r->n = n; r->ns = vkn_now_ns(); r->kind = (uint8_t)kind;
    pthread_mutex_unlock(&g_rs_mu);
}

// ---------------------------------------------------------------- engine function hooks (observers)
static etr_texh_fn g_orig[ETR_TEXH_N];
void *etr_vkn_direct_hook(void *hook) __attribute__((weak));   // [1.1b 27.11] hle_etr_vkn_direct.c
void etr_vkn_tex_set_original(int k, etr_texh_fn f) { if (k >= 0 && k < ETR_TEXH_N) g_orig[k] = f; }
static etr_r2 hook_common(int k, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                          uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    uint64_t ra = etr_vkn_caller();
#if !(defined(__aarch64__) && defined(__ELF__))
    if (!ra) ra = t_test_ra + (uint64_t)(uintptr_t)g_base;
#endif
    const uint64_t caller = ra >= (uint64_t)(uintptr_t)g_base ? ra - (uint64_t)(uintptr_t)g_base : 0;
    const int d = t_depth;
    if (d < 8) { t_fr[d].k = (uint8_t)k; t_fr[d].caller = caller; t_fr[d].sigs0 = t_sigs; }
    t_depth = d + 1;
    const uint32_t s_before = t_sigs;
    const etr_r2 r = g_orig[k] ? g_orig[k](a0, a1, a2, a3, a4, a5, a6, a7, s0, s1, s2, s3) : (etr_r2){0, 0};
    t_depth = d;
    if (etr_vkn_texfill_level() > 0) {   // [2.12] the function wrote its texels: fill what its GetViewOffset calls named; TexFlushOnly's own
        if (t_nmk) marks_flush(d);
        if (k == ETR_TEXH_FLUSHONLY) flushonly_fill(a0, a1);
    }
    atomic_fetch_add_explicit(&c_hcall[k], 1, RLX);
    ccount *c = caller_slot(k, caller);
    if (c) atomic_fetch_add_explicit(&c->calls, 1, RLX);
    if (k != ETR_TEXH_CREATE && t_sigs == s_before) { atomic_fetch_add_explicit(&c_hnosig[k], 1, RLX); if (c) atomic_fetch_add_explicit(&c->nosig, 1, RLX); }
    return r;
}
// [1.1b 27.11] ETR_VKN_CALLER_SCOPE: put into the game's code directly (DM_VK_NATIVE_DIRECT=1), the hook's return address is the caller
#define HOOK(K) static etr_r2 hook_##K(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, \
                                       uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) { ETR_VKN_CALLER_SCOPE(); return hook_common(K, a0, a1, a2, a3, a4, a5, a6, a7, s0, s1, s2, s3); }
HOOK(0) HOOK(1) HOOK(2) HOOK(3) HOOK(4)
static const etr_texh_fn k_hook_fn[ETR_TEXH_N] = {hook_0, hook_1, hook_2, hook_3, hook_4};
etr_texh_fn etr_vkn_tex_hook(int k) { return k >= 0 && k < ETR_TEXH_N ? k_hook_fn[k] : NULL; }

// ---------------------------------------------------------------- texture pools -> our heaps; the number census
typedef struct { const void *tp; int32_t n; vkn_heap *h; uint64_t *serial; const void **obj; uint32_t cap, hi; } tpool;
enum { TPOOLS = 4 };
static tpool g_tp[TPOOLS]; static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER; static uint32_t g_heap_max = 65536;
static int g_reuse_logged;
static tpool *tp_of(const void *tp) { for (int i = 0; i < TPOOLS; i++) if (g_tp[i].tp == tp) return &g_tp[i]; return NULL; }

// ---------------------------------------------------------------- the NVN wrappers
typedef uint8_t (*fn_tinit)(void *, const void *); typedef void (*fn_tfini)(void *);
typedef uint8_t (*fn_tpinit)(void *, const void *, ptrdiff_t, int); typedef void (*fn_treg)(const void *, int, const void *, const void *);
typedef void (*fn_wtex)(const void *, const void *, const void *, const void *); typedef void (*fn_ftex)(const void *, const void *, const void *);
typedef void (*fn_frange)(const void *, ptrdiff_t, size_t); typedef uint8_t (*fn_mapv)(void *, int, const void *); typedef void (*fn_evsig)(void *, int, uint32_t);
static fn_tinit o_tinit; static fn_tfini o_tfini; static fn_tpinit o_tpinit; static fn_treg o_treg; static fn_wtex o_wtex; static fn_ftex o_ftex;
static fn_frange o_frange; static fn_mapv o_mapv; static fn_evsig o_evsig;

// [С4/1 fast30] the image a texture needs (1) or none (0: a buffer texture, a format we cannot make; counted); image_make makes it,
// unless the alias module hands out the live image of a texture over the same storage (hle_etr_vkn_alias.c)
static int image_desc(const tex_t *t, vkn_img_desc *out, VkFormat *vf, int *subp) {
    const nvn_texdesc *d = &t->d;
    if (d->target == 10) { atomic_fetch_add_explicit(&c_buffer_tex, 1, RLX); return 0; }   // buffer textures: no image
    vkn_img_desc id; memset(&id, 0, sizeof id);
    uint32_t w = d->width ? d->width : 1, h = d->height ? d->height : 1, z = d->depth ? d->depth : 1, layers = 1;
    VkImageType type = VK_IMAGE_TYPE_2D; VkImageCreateFlags fl = 0;
    switch (d->target) {
        case 0: type = VK_IMAGE_TYPE_1D; h = z = 1; break;
        case 2: type = VK_IMAGE_TYPE_3D; break;
        case 3: type = VK_IMAGE_TYPE_1D; layers = h; h = z = 1; break;
        case 4: case 6: layers = z; z = 1; break;
        case 8: layers = 6; z = 1; fl |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT; break;
        case 9: layers = z; z = 1; fl |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT; break;
        default: z = 1; break;
    }
    if ((fl & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) && (w != h || layers % 6)) fl &= ~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    VkFormat f = nvn_vk_format(d->format);
    if (f == VK_FORMAT_UNDEFINED) { atomic_fetch_add_explicit(&c_unsup, 1, RLX); return 0; }
    const int depth = vkn_fmt_is_depth(f) != 0;
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    // NVN has no render-target flag: COMPRESSIBLE marks the targets, IMAGE the storage images (stage 2 checks these against the RT binds)
    if (depth) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; else if (d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (d->flags & NVN_TEXTURE_FLAGS_IMAGE) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    // [4.3 28.11] a small colour target of the reduction chains (R11G11B10F / R16F / R32F): the STORAGE usage too, so that its one-draw
    // full-target passes can be recorded as a compute dispatch (hle_etr_vkn_post.h); its resting layout becomes GENERAL (vkn_rp_rest).
    // [4.3 29.11] over the start of an RTALIAS group of the same format (the later, smaller rows of one target's dynamic-resolution steps)
    // the first row's decision holds: a 1280x720 row never gets STORAGE in its 896x504 step, a group never mixes usages by size
    if (!depth && (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && !(u & VK_IMAGE_USAGE_STORAGE_BIT) && etr_vkn_post_want_storage &&
        vkn_fmt_image_ok(f, type, u | VK_IMAGE_USAGE_STORAGE_BIT, fl)) {
        uint32_t gf = 0, gu = 0; int grp = -1;
        if (!etr_vkn_rtalias_start_usage(t->mem, &gf, &gu) && gf == (uint32_t)f) grp = (gu & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
        if (etr_vkn_post_want_storage((uint32_t)f, w, h, (uint32_t)d->samples, type == VK_IMAGE_TYPE_2D && layers == 1, grp)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    int sub = SUB_NONE;
    const int bc_hide = etr_vkn_bc_hidden ? etr_vkn_bc_hidden(f) : 0;   // [4.3 27.11] BC the model hides (DM_GFX_SIM_GPU): a substitute, as on a device without BC
    if (bc_hide || !vkn_fmt_image_ok(f, type, u, fl)) {
        const VkImageUsageFlags base = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0);
        int cls; VkFormat s = substitute(f, &cls);
        if (cls == SUB_BC && s != VK_FORMAT_UNDEFINED && etr_vkn_bc_pick)   // [4.3 27.11] the GPU routes (ASTC 4x4 / RGBA8 by the GPU decoder), else the CPU decode's format
            s = etr_vkn_bc_pick(d, layers, (d->flags & NVN_TEXTURE_FLAGS_IMAGE) != 0, s, NULL);
        if (s != VK_FORMAT_UNDEFINED && vkn_fmt_image_ok(s, type, u, fl)) { f = s; sub = cls; }
        else if (!bc_hide && vkn_fmt_image_ok(f, type, base, fl)) { u = base; sub = SUB_USAGE; }
        else if (s != VK_FORMAT_UNDEFINED && vkn_fmt_image_ok(s, type, base, fl)) { f = s; u = base; sub = cls; }
        else { atomic_fetch_add_explicit(&c_unsup, 1, RLX); return 0; }
    }
    if (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) atomic_fetch_add_explicit(&c_rt, 1, RLX);
    if (u & VK_IMAGE_USAGE_STORAGE_BIT) atomic_fetch_add_explicit(&c_storage, 1, RLX);
    atomic_fetch_add_explicit(&c_sub[sub], 1, RLX);
    const int mut = !vkn_fmt_is_compressed(f) && !depth;
    if (mut) fl |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    id.type = type; id.format = f; id.w = w; id.h = h; id.d = z; id.layers = layers; id.levels = d->levels ? (uint32_t)d->levels : 1;
    id.samples = d->samples == 2 ? VK_SAMPLE_COUNT_2_BIT : d->samples == 4 ? VK_SAMPLE_COUNT_4_BIT : d->samples == 8 ? VK_SAMPLE_COUNT_8_BIT : VK_SAMPLE_COUNT_1_BIT;
    id.flags = fl; id.usage = u;
    (void)mut; *out = id; *vf = f; *subp = sub;
    return 1;
}
static void image_make(trec *r, const tex_t *t, const etr_al_tex *at, const vkn_img_desc *id, VkFormat f, int sub) {   // under no lock of ours (vkn_heap locks itself)
    const char *why = NULL;
    vkn_img *im = vkn_img_create(id, t->serial, &why);
    if (!im) { atomic_fetch_add_explicit(&c_noimg, 1, RLX); return; }
    if (!etr_vkn_rtalias_place(at, r->ptype, im)) vkn_img_bind(im);   // [3.1] a target into its group's memory, else its own (lazy beyond the cap: counted by vkn_heap)
    r->img = im; r->vf = f; r->sub = (uint8_t)sub; r->mutable_fmt = (uint8_t)!!(id->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
}
static uint8_t w_tinit(void *t, const void *b) {
    const uint8_t ok = o_tinit ? o_tinit(t, b) : 0;
    if (!ok) return ok;
    const tex_t *x = (const tex_t *)t;
    trec tmp; memset(&tmp, 0, sizeof tmp);
    tmp.serial = x->serial; tmp.lo = x->mem; tmp.size = x->L.size; tmp.pool = x->pool; tmp.d = x->d;
    const int pt = etr_vkn_pool_type_of(x->pool); tmp.ptype = (int8_t)pt;
    atomic_fetch_add_explicit(&c_ptype[pt >= 0 && pt <= 8 ? pt : 9], 1, RLX);
    if (g_level) {   // [С4/1 fast30] our image, or the live one of a texture over the same storage (hle_etr_vkn_alias.c: census + DM_VK_NATIVE_ALIAS)
        etr_al_tex at; memset(&at, 0, sizeof at);
        at.obj = t; at.serial = x->serial; at.lo = x->mem; at.size = x->L.size; at.d = x->d;
        int sub = SUB_NONE; VkFormat vf = VK_FORMAT_UNDEFINED;
        at.has_id = (uint8_t)image_desc(x, &at.id, &vf, &sub); at.vf = vf; at.sub = (uint8_t)sub;
        VkFormat af = VK_FORMAT_UNDEFINED; vkn_img *sh = etr_vkn_alias_share(&at, &af);
        if (sh) { tmp.img = sh; tmp.vf = af; tmp.sub = (uint8_t)sub; tmp.mutable_fmt = (uint8_t)!!(sh->d.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT); tmp.al = 1; etr_vkn_rtalias_join(&at, sh); }
        else { if (at.has_id) image_make(&tmp, x, &at, &at.id, vf, sub); etr_vkn_alias_own(&at, tmp.img); }
    }
    vkn_img *old = NULL; uint64_t old_serial = 0; const uint8_t *old_lo = NULL;
    pthread_mutex_lock(&g_tmu);
    const int existed = tr_find(t) >= 0;
    trec *r = tr_put(t);
    if (r) {
        if (existed) { old = r->img; old_serial = r->serial; old_lo = r->lo; atomic_fetch_add_explicit(&c_reinit, 1, RLX); }   // initialised again without Finalize
        const uint32_t li = existed ? r->li : ~0u; tmp.obj = t; *r = tmp; r->li = li; live_set(r);
    }
    atomic_fetch_add(&g_tr_gen, 1);
    pthread_mutex_unlock(&g_tmu);
    if (!r) { atomic_fetch_add_explicit(&c_full, 1, RLX); etr_vkn_rtalias_drop(t, tmp.serial, tmp.lo); if (etr_vkn_alias_drop(t, tmp.serial, tmp.lo, tmp.img)) vkn_img_release(tmp.img); }
    if (existed) etr_vkn_rtalias_drop(t, old_serial, old_lo);   // [3.1]
    if (existed && etr_vkn_alias_drop(t, old_serial, old_lo, old)) vkn_img_release(old);   // [С4/1 fast30] (an image shared with others stays)
    atomic_fetch_add_explicit(&c_made, 1, RLX);
    return ok;
}
static void fin_heap(const void *t, uint64_t serial, const uint32_t *ids, const uint8_t *idp, int nids, int over);
static void w_tfini(void *t) {
    vkn_img *im = NULL; int had = 0; uint32_t ids[4]; uint8_t idp[4]; int nids = 0, over = 0; uint64_t serial = 0; const uint8_t *lo = NULL;
    pthread_mutex_lock(&g_tmu);
    const int i = tr_find(t);
    if (i >= 0) { im = g_tr[i].img; had = 1; lo = g_tr[i].lo; serial = g_tr[i].serial; nids = g_tr[i].nids; over = g_tr[i].ids_over; memcpy(ids, g_tr[i].ids, sizeof ids); memcpy(idp, g_tr[i].idp, sizeof idp); tr_del(t); atomic_fetch_add(&g_tr_gen, 1); }
    pthread_mutex_unlock(&g_tmu);
    if (had && (nids || over) && (etr_vkn_faultcheck() & ETR_FC_FINALIZE)) fin_heap(t, serial, ids, idp, nids, over);   // [С4/1 fast28]
    if (had) atomic_fetch_add_explicit(&c_fin, 1, RLX);
    if (had && dm_texsum_release) dm_texsum_release(1, serial);   // [ghost5]
    if (had) etr_vkn_rtalias_drop(t, serial, lo);   // [3.1] its group forgets it (the memory goes with the group's last image)
    if (had && etr_vkn_alias_drop(t, serial, lo, im)) vkn_img_release(im);   // [С4/1 fast30] an image other textures over the same storage hold stays
    if (o_tfini) o_tfini(t);
}
// [С4/1 fast28] FAULTCHECK bit 1: the heap entries still naming a finalized texture go to the placeholder (its views and memory go after the
// grace; a descriptor naming freed memory is a GPU fault when anything samples it). Only entries this very texture (object + serial) holds.
static void fin_heap(const void *t, uint64_t serial, const uint32_t *ids, const uint8_t *idp, int nids, int over) {
    uint64_t cleared = 0;
    pthread_mutex_lock(&g_reg_mu);
    for (int k = 0; k < nids; k++) {
        tpool *p = idp[k] < TPOOLS ? &g_tp[idp[k]] : NULL; const uint32_t id = ids[k];
        if (!p || id >= p->cap || p->obj[id] != t || p->serial[id] != serial) continue;
        if (p->h) vkn_heap_put_view(p->h, id, VK_NULL_HANDLE);   // (obj / serial stay: the number census tells "reused after finalize")
        cleared++;
    }
    if (over) {   // registered at more than 4 places: every entry of every pool (rare)
        for (int k = 0; k < TPOOLS; k++) { tpool *p = &g_tp[k];
            for (uint32_t id = 0; id < p->hi && id < p->cap; id++) if (p->obj[id] == t && p->serial[id] == serial) { if (p->h) vkn_heap_put_view(p->h, id, VK_NULL_HANDLE); cleared++; } }
        etr_vkn_fault_note(ETR_FN_FIN_SCANS, 1);
    }
    pthread_mutex_unlock(&g_reg_mu);
    if (cleared) etr_vkn_fault_note(ETR_FN_FIN_CLEARED, cleared);
}
static uint8_t w_tpinit(void *tp, const void *mp, ptrdiff_t off, int n) {
    const uint8_t ok = o_tpinit ? o_tpinit(tp, mp, off, n) : 0;
    if (!ok || n <= 0 || !g_level) return ok;
    const char *why = NULL;
    vkn_heap *h = vkn_heap_create(VKN_HEAP_TEX, (uint32_t)n, g_heap_max, &why);
    pthread_mutex_lock(&g_reg_mu);
    tpool *p = tp_of(tp); if (!p) p = tp_of(NULL);
    if (p) { vkn_heap *oh = p->h; if (p->tp != tp) { memset(p, 0, sizeof *p); p->tp = tp; } else vkn_heap_destroy(oh); p->n = n; p->h = h; }
    pthread_mutex_unlock(&g_reg_mu);
    if (!p) { vkn_heap_destroy(h); LOG(RED "[vkn] tex: more than %d texture pools: pool %p has no heap", TPOOLS, tp); }
    else LOG("%s[vkn] tex: texture pool %p of %d entries -> our heap of %u%s%s", h ? "" : RED, tp, n, vkn_heap_cap(h), h ? "" : ": ", h ? "" : why);
    return ok;
}
static void view_of(const trec *r, const tex_t *t, const view_t *v, vkn_view_desc *o) {
    memset(o, 0, sizeof *o);
    int target = r->d.target;
    if (v && v->set_target) target = v->target;
    static const VkImageViewType vt[10] = {VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                           VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY};
    o->type = target >= 0 && target < 10 ? vt[target] : VK_IMAGE_VIEW_TYPE_2D;
    if (v && v->set_levels) { o->base_level = (uint32_t)v->base_level; o->levels = (uint32_t)v->nlevels; }
    if (v && v->set_layers) { o->base_layer = (uint32_t)v->min_layer; o->layers = (uint32_t)v->nlayers; }
    o->format = r->vf;
    if (v && v->set_format && !r->sub && r->mutable_fmt) {   // reinterpretation within one size class only
        const VkFormat f = nvn_vk_format(v->format);
        if (f != VK_FORMAT_UNDEFINED && nvn_fmt_bpb(v->format, NULL, NULL) == nvn_fmt_bpb(r->d.format, NULL, NULL) && !vkn_fmt_is_compressed(f) && !vkn_fmt_is_depth(f)) o->format = f;
    }
    // swizzle: the view's replaces the texture's (NVNtextureSwizzle: 0 zero 1 one 2 R 3 G 4 B 5 A)
    static const VkComponentSwizzle sw[6] = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    uint8_t s[4] = {2, 3, 4, 5}; int any = 0;
    if (v && v->set_swizzle) { memcpy(s, v->swz, 4); any = 1; }
    else if (t && t->set_swz) { for (int c = 0; c < 4; c++) s[c] = (uint8_t)(t->swz >> (3 * c) & 7); any = 1; }
    if (any) { o->swz.r = s[0] < 6 ? sw[s[0]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.g = s[1] < 6 ? sw[s[1]] : VK_COMPONENT_SWIZZLE_IDENTITY;
               o->swz.b = s[2] < 6 ? sw[s[2]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.a = s[3] < 6 ? sw[s[3]] : VK_COMPONENT_SWIZZLE_IDENTITY; }
    o->aspect = (v && v->set_dsmode && v->dsmode) || (t && t->stencil) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    // [С4/1 fast28] a view type the image can have (xbg_game.cpp view(): a 3D texture is viewed 3D whatever the registered view names - our
    // images have no 2D_ARRAY_COMPATIBLE: a 2D view of a 3D image is invalid; dim_check); RGBX formats 0x37 / 0x6d sample alpha as one
    const int lv = etr_vkn_view_level();
    if ((lv & ETR_VF_SHAPE) && r->img) {
        const VkImageType it = r->img->d.type;
        if (it == VK_IMAGE_TYPE_3D && o->type != VK_IMAGE_VIEW_TYPE_3D) { o->type = VK_IMAGE_VIEW_TYPE_3D; o->base_layer = 0; o->layers = 1; etr_vkn_view_note_heap(1, 0); }
        else if (it == VK_IMAGE_TYPE_2D && (o->type == VK_IMAGE_VIEW_TYPE_3D || o->type == VK_IMAGE_VIEW_TYPE_1D || o->type == VK_IMAGE_VIEW_TYPE_1D_ARRAY))
            o->type = r->img->d.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        else if (it == VK_IMAGE_TYPE_1D && o->type != VK_IMAGE_VIEW_TYPE_1D && o->type != VK_IMAGE_VIEW_TYPE_1D_ARRAY) o->type = r->img->d.layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    }
    const int code = v && v->set_format ? v->format : r->d.format;
    if ((lv & ETR_VF_RGBX) && (code == 0x37 || code == 0x6d)) {   // the format's own mapping with alpha one, the NVN swizzle composed over it
        uint8_t q[4] = {2, 3, 4, 1};
        if (any) for (int k = 0; k < 4; k++) q[k] = s[k] == 5 ? 1 : s[k];
        o->swz.r = q[0] < 6 ? sw[q[0]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.g = q[1] < 6 ? sw[q[1]] : VK_COMPONENT_SWIZZLE_IDENTITY;
        o->swz.b = q[2] < 6 ? sw[q[2]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.a = q[3] < 6 ? sw[q[3]] : VK_COMPONENT_SWIZZLE_IDENTITY;
        etr_vkn_view_note_heap(0, 1);
    }
    // [bcx 3.12] BC4 / BC5 stored as ASTC 4x4 L / LA (hle_etr_vkn_bc.c, vkn_bcgpu.c kinds 1 / 2) decode (L, L, L, 1) / (L, L, L, A): the
    // format's own mapping (R, 0, 0, 1) / (R, A, 0, 1) = what BC4 / BC5 read, the NVN swizzle composed over it (xbg_bc_astc.h xbg_bc_astc_kind_swizzle)
    if (r->sub == SUB_BC && r->vf == VK_FORMAT_ASTC_4x4_UNORM_BLOCK && (r->d.format == 0x49 || r->d.format == 0x4b)) {
        const uint8_t base[4] = {2, (uint8_t)(r->d.format == 0x4b ? 5 : 0), 0, 1};   // source R, G, B, A -> the image's channel / constant
        uint8_t q[4];
        for (int k = 0; k < 4; k++) q[k] = s[k] >= 2 && s[k] <= 5 ? base[s[k] - 2] : s[k];
        o->swz.r = q[0] < 6 ? sw[q[0]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.g = q[1] < 6 ? sw[q[1]] : VK_COMPONENT_SWIZZLE_IDENTITY;
        o->swz.b = q[2] < 6 ? sw[q[2]] : VK_COMPONENT_SWIZZLE_IDENTITY; o->swz.a = q[3] < 6 ? sw[q[3]] : VK_COMPONENT_SWIZZLE_IDENTITY;
    }
}
// the guest's 16-byte NVNtextureView (hle_nvn.c view16_t, DM_GAME_ETERNAL) -> view_t
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } etr_view16;
_Static_assert(sizeof(etr_view16) == 16, "packed NVNtextureView");
static int view_in(const void *g, view_t *w) {
    if (!g) return 0;
    const etr_view16 *p = (const etr_view16 *)g; memset(w, 0, sizeof *w);
    w->set_levels = !!(p->flags & 1); w->set_layers = !!(p->flags & 2); w->set_format = !!(p->flags & 4); w->set_target = !!(p->flags & 8);
    w->set_swizzle = !!(p->flags & 16); w->set_dsmode = !!(p->flags & 32); w->dsmode = !!(p->flags & 64);
    w->base_level = p->base_level; w->nlevels = p->nlevels; w->min_layer = p->min_layer; w->nlayers = p->nlayers; w->format = p->format; w->target = p->target;
    memcpy(w->swz, p->swz, 4);
    return 1;
}
// [2.5 25.11] per-id views of the FIRST texture pool for the compute bindings of package 2.5 (hle_etr_vkn_comp.c sources 9 / 10, the
// bindless arrays 12 / 14 through the heap): the view written to the heap entry, the image's usage, and a registration count (a set cache key).
enum { IDV_N = 65536 };
typedef struct { _Atomic(VkImageView) view; _Atomic(vkn_img *) img; _Atomic(const void *) obj; _Atomic uint64_t serial; _Atomic uint32_t usage; _Atomic uint64_t gen; } idview;
static idview *g_idv; static _Atomic uint64_t g_idv_gen;
// [С4/1 fast28] the description each id's heap view was made from (pool 0; under g_tmu): a binding derives the view it needs from it
typedef struct { vkn_view_desc d; VkImageView v; } idvdesc;
static idvdesc *g_idvd;
static void idv_note(const void *tp, int id, VkImageView view, vkn_img *img, const void *obj, uint64_t serial) {
    if (!tp || tp != g_tp[0].tp || id < 0 || id >= IDV_N) return;
    const VkImageUsageFlags usage = img ? img->d.usage : 0;
    if (!g_idv && !(g_idv = calloc(IDV_N, sizeof *g_idv))) return;
    atomic_store_explicit(&g_idv[id].view, view, memory_order_relaxed); atomic_store_explicit(&g_idv[id].img, img, memory_order_relaxed); atomic_store_explicit(&g_idv[id].obj, obj, memory_order_relaxed);
    atomic_store_explicit(&g_idv[id].serial, serial, memory_order_relaxed); atomic_store_explicit(&g_idv[id].usage, usage, memory_order_relaxed);
    atomic_store_explicit(&g_idv[id].gen, atomic_fetch_add(&g_idv_gen, 1) + 1, memory_order_release);
}
int etr_vkn_tex_id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img);
static int id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img, vkn_view_desc *reg, int *have_reg);
int etr_vkn_tex_id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img) { return id_view(id, view, usage, gen, img, NULL, NULL); }
// [С4/1 fast28] the same + the registered description: 2 = view and description, 1 = view only, 0 = none (hle_etr_vkn_view.c)
int etr_vkn_tex_id_view_desc(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img, vkn_view_desc *reg);
int etr_vkn_tex_id_view_desc(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img, vkn_view_desc *reg) {
    int have = 0; const int r = id_view(id, view, usage, gen, img, reg, &have);
    return r && have ? 2 : r;
}
// [fast33 27.11] The texture registered at id (the ghost watch): its object, serial, storage, description, image. 0 = none / finalized.
int etr_vkn_tex_id_storage(uint32_t id, etr_gw_tex *t);
int etr_vkn_tex_id_storage(uint32_t id, etr_gw_tex *t) {
    if (!g_idv || id >= IDV_N || !t || !g_tr) return 0;
    const void *o = atomic_load_explicit(&g_idv[id].obj, memory_order_acquire); const uint64_t sr = atomic_load_explicit(&g_idv[id].serial, memory_order_relaxed);
    int ok = 0;
    pthread_mutex_lock(&g_tmu);
    const int i = o ? tr_find(o) : -1;
    if (i >= 0 && g_tr[i].serial == sr) { t->obj = o; t->serial = sr; t->lo = g_tr[i].lo; t->size = g_tr[i].size; t->d = g_tr[i].d; t->img = g_tr[i].img; ok = 1; }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// [3.14 26.11] The answers of id_view per thread, without g_tmu (С5: every texture of every draw took the global lock): an answer holds while
// the id's registration (g_idv[id].gen) and the texture records (g_tr_gen: every Initialize / Finalize) are those it was made under. Only
// answers with a view are kept, and with the description only when it was there (a registration still writing it is asked again).
// Counters (per thread): [0] answers from the cache, [1] asked under the lock, [2] of those, waits for the lock (it was held).
// DM_VK_NATIVE_DRAWFAST=0: off (every call locks, as before).
enum { IDC_N = 1024 };
typedef struct { uint32_t id; uint8_t have_reg; uint64_t g, trg; VkImageView v; VkImageUsageFlags u; vkn_img *img; vkn_view_desc reg; } idc_ent;
static __thread idc_ent *t_idc; static int g_idc_on = 1;
static vkn_tc_reg g_idc_tc = VKN_TC_REG_INIT; static __thread uint64_t *t_idc_tc;   // [0] hits, [1] misses (per thread: vkn_tcnt.h)
void etr_vkn_tex_idc_on(int on) { __atomic_store_n(&g_idc_on, on, __ATOMIC_RELAXED); }
void etr_vkn_tex_idc_stats(uint64_t *hit, uint64_t *miss, uint64_t *waits) { *hit = vkn_tc_sum(&g_idc_tc, 0); *miss = vkn_tc_sum(&g_idc_tc, 1); *waits = vkn_tc_sum(&g_idc_tc, 2); }
uint64_t etr_vkn_tex_epoch(void) { return atomic_load_explicit(&g_tr_gen, memory_order_acquire) + atomic_load_explicit(&g_idv_gen, memory_order_acquire); }
// [3.14б 27.11] the two parts of the epoch apart: the registration of ONE id (what id_view's answer for it holds by) and the texture records
uint64_t etr_vkn_tex_id_gen(uint32_t id) { return g_idv && id < IDV_N ? atomic_load_explicit(&g_idv[id].gen, memory_order_acquire) : 0; }
uint64_t etr_vkn_tex_rec_gen(void) { return atomic_load_explicit(&g_tr_gen, memory_order_acquire); }
static int id_view(uint32_t id, VkImageView *view, VkImageUsageFlags *usage, uint64_t *gen, vkn_img **img, vkn_view_desc *reg, int *have_reg) {
    if (!g_idv || id >= IDV_N) return 0;
    const uint64_t g = atomic_load_explicit(&g_idv[id].gen, memory_order_acquire); if (!g) return 0;
    const uint64_t trg = atomic_load_explicit(&g_tr_gen, memory_order_acquire);   // [3.14] (before the record is read: a later change moves it)
    idc_ent *ce = NULL;
    if (__atomic_load_n(&g_idc_on, __ATOMIC_RELAXED) && (t_idc || (t_idc = calloc(IDC_N, sizeof *t_idc)))) {
        ce = &t_idc[id % IDC_N];
        if (ce->v && ce->id == id && ce->g == g && ce->trg == trg && (!reg || ce->have_reg)) {
            *view = ce->v; *usage = ce->u; *gen = g; *img = ce->img; if (reg) { *reg = ce->reg; *have_reg = 1; }
            vkn_tc_add(&g_idc_tc, &t_idc_tc, 0, 1);
            return 1;
        }
        vkn_tc_add(&g_idc_tc, &t_idc_tc, 1, 1);
    }
    *view = atomic_load_explicit(&g_idv[id].view, memory_order_relaxed); *usage = atomic_load_explicit(&g_idv[id].usage, memory_order_relaxed); *gen = g; *img = atomic_load_explicit(&g_idv[id].img, memory_order_relaxed);
    // the texture must still be the one registered (a finalized one's image and views go after the grace): its record, this image
    const void *o = atomic_load_explicit(&g_idv[id].obj, memory_order_relaxed); const uint64_t sr = atomic_load_explicit(&g_idv[id].serial, memory_order_relaxed);
    if (pthread_mutex_trylock(&g_tmu)) { vkn_tc_add(&g_idc_tc, &t_idc_tc, 2, 1); pthread_mutex_lock(&g_tmu); }   // [3.14] (a wait on the record lock: counted)
    const int i = o ? tr_find(o) : -1; const int alive = i >= 0 && g_tr[i].img == *img && g_tr[i].serial == sr; if (alive) g_tr[i].used_draw = 1;   // [2.12] used_draw
    if (alive && reg && g_idvd && g_idvd[id].v == *view && *view) { *reg = g_idvd[id].d; *have_reg = 1; }   // [С4/1 fast28]
    pthread_mutex_unlock(&g_tmu);
    if (!alive) { *img = NULL; *view = VK_NULL_HANDLE; return 0; }
    if (ce && *view && (!reg || *have_reg)) {   // [3.14]
        ce->id = id; ce->g = g; ce->trg = trg; ce->v = *view; ce->u = *usage; ce->img = *img; ce->have_reg = (uint8_t)(reg && *have_reg); if (reg) ce->reg = *reg;
    }
    return *view != VK_NULL_HANDLE;
}
void *etr_vkn_tex_heap_any(void);
void *etr_vkn_tex_heap_any(void) { pthread_mutex_lock(&g_reg_mu); void *h = g_tp[0].h; pthread_mutex_unlock(&g_reg_mu); return h; }
static void w_treg(const void *tp, int id, const void *t, const void *v) {
    if (o_treg) o_treg(tp, id, t, v);
    atomic_fetch_add_explicit(&c_reg, 1, RLX);
    if (id < 0) return;
    // the record and the view (outside the registry lock)
    trec r; int have = 0; memset(&r, 0, sizeof r);
    pthread_mutex_lock(&g_tmu); const int i = t ? tr_find(t) : -1; if (i >= 0) { r = g_tr[i]; have = 1; } pthread_mutex_unlock(&g_tmu);
    if (!have) atomic_fetch_add_explicit(&c_reg_unknown, 1, RLX);
    VkImageView view = VK_NULL_HANDLE; vkn_view_desc vd; memset(&vd, 0, sizeof vd);
    if (have && r.img) {
        view_t vw; view_of(&r, (const tex_t *)t, view_in(v, &vw) ? &vw : NULL, &vd);
        view = vkn_img_view(r.img, &vd);
        if (!view) atomic_fetch_add_explicit(r.img->bound ? &c_reg_noview : &c_reg_lazy, 1, RLX);
    } else if (have) atomic_fetch_add_explicit(&c_reg_noview, 1, RLX);
    // the number census + the heap entry
    pthread_mutex_lock(&g_reg_mu);
    tpool *p = tp_of(tp);
    uint64_t old_serial = 0; const void *old_obj = NULL; int kind = -1;
    if (p) {
        if ((uint32_t)id >= p->cap) {
            uint32_t nc = p->cap ? p->cap : 1024; while (nc <= (uint32_t)id) nc *= 2;
            uint64_t *ns = realloc(p->serial, sizeof *ns * nc); const void **no = ns ? realloc(p->obj, sizeof *no * nc) : NULL;
            if (ns) p->serial = ns;
            if (no) { memset(p->serial + p->cap, 0, sizeof *ns * (nc - p->cap)); memset(no + p->cap, 0, sizeof *no * (nc - p->cap)); p->obj = no; p->cap = nc; }
        }
        if ((uint32_t)id < p->cap) {
            old_serial = p->serial[id]; old_obj = p->obj[id];
            const uint64_t ns = have ? r.serial : 0;
            kind = !old_serial ? 0 : old_serial == ns ? 1 : 2;
            p->serial[id] = ns; p->obj[id] = t;
            if ((uint32_t)id + 1 > p->hi) p->hi = (uint32_t)id + 1;
        }
        if (p->h && vkn_heap_put_view_layout(p->h, (uint32_t)id, view, have && r.img ? vkn_rp_rest(r.img) : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) atomic_fetch_add_explicit(&c_reg_out, 1, RLX);   // [2.4] the image's resting layout
    } else atomic_fetch_add_explicit(&c_reg_nopool, 1, RLX);
    const int log = kind == 2 && g_reuse_logged < 24 ? ++g_reuse_logged : 0;
    pthread_mutex_unlock(&g_reg_mu);
    idv_note(tp, id, view, have ? r.img : NULL, t, have ? r.serial : 0);   // [2.5]
    if (etr_vkn_ghost_reg) etr_vkn_ghost_reg((uint32_t)id, t, have ? r.serial : 0, have ? r.img : NULL);   // [fast33] a watched id registered again
    if (have && dm_texsum_reg) dm_texsum_reg(1, (uint32_t)id, r.serial, r.lo, r.size, (uint32_t)r.d.format, r.d.width, r.d.height, r.d.levels);   // [ghost5] DM_VK_NATIVE_TEXSUM
    if (have) {   // [2.12] in a heap: every draw may sample it (the never-filled census)
        int pi = -1; pthread_mutex_lock(&g_reg_mu); for (int k = 0; k < TPOOLS; k++) if (g_tp[k].tp == tp) pi = k; pthread_mutex_unlock(&g_reg_mu);
        pthread_mutex_lock(&g_tmu); const int j = tr_find(t);
        if (j >= 0 && g_tr[j].serial == r.serial) {
            g_tr[j].in_heap = 1; if (!g_tr[j].reg_ns) g_tr[j].reg_ns = vkn_now_ns();
            trec *q = &g_tr[j]; int dup = 0;   // [С4/1 fast28] where it sits (FAULTCHECK bit 1)
            for (int k = 0; k < q->nids && !dup; k++) dup = q->ids[k] == (uint32_t)id && q->idp[k] == (uint8_t)pi;
            if (!dup && pi >= 0) { if (q->nids < 4) { q->ids[q->nids] = (uint32_t)id; q->idp[q->nids] = (uint8_t)pi; q->nids++; } else q->ids_over = 1; }
        }
        if (pi == 0 && id < IDV_N && (g_idvd || (g_idvd = calloc(IDV_N, sizeof *g_idvd)))) { g_idvd[id].d = vd; g_idvd[id].v = view; }   // [С4/1 fast28]
        pthread_mutex_unlock(&g_tmu);
    }
    if (kind == 0) atomic_fetch_add_explicit(&c_reg_new, 1, RLX);
    else if (kind == 1) atomic_fetch_add_explicit(&c_reg_same, 1, RLX);
    else if (kind == 2) {
        int alive = 0;
        pthread_mutex_lock(&g_tmu); const int j = old_obj ? tr_find(old_obj) : -1; alive = j >= 0 && g_tr[j].serial == old_serial; pthread_mutex_unlock(&g_tmu);
        atomic_fetch_add_explicit(alive ? &c_reuse_alive : &c_reuse_freed, 1, RLX);
        if (log) LOG("[vkn] tex id %d of pool %p: texture #%llu replaces #%llu (%s), call site main+%#llx", id, tp, (unsigned long long)(have ? r.serial : 0),
                     (unsigned long long)old_serial, alive ? "the old one still alive" : "the old one finalized", (unsigned long long)etr_vkn_nvn_ra());
    }
}
static int sig_tex(const void *t, int kind) {   // an object signal: the texture's last signal time
    int hit = 0;
    pthread_mutex_lock(&g_tmu);
    const int i = t ? tr_find(t) : -1;
    if (i >= 0) { g_tr[i].sig_ns = vkn_now_ns(); g_tr[i].sigs++; hit = 1; }
    pthread_mutex_unlock(&g_tmu);
    sig_count(kind, hit);
    return hit;
}
// [2.12] the subresources an object signal names: the view's level and layers, moved by the region's z (layers; a 3D level is one subresource)
static void sig_fill(const void *t, const void *v, const void *rg, int kind) {
    if (etr_vkn_texfill_level() <= 0 || !t) return;
    view_t w; const int hv = view_in(v, &w);
    const NVNcopyRegion *r = (const NVNcopyRegion *)rg;
    const unsigned level = hv && w.set_levels ? (unsigned)w.base_level : 0;
    unsigned layer = hv && w.set_layers ? (unsigned)w.min_layer : 0, n = hv && w.set_layers && w.nlayers > 0 ? (unsigned)w.nlayers : 1;
    if (r && r->zoffset >= 0 && r->depth > 0) {
        if (kind == ETR_TF_WRITE) {   // [3.2 29.11] a 3D texture: only the slices WriteTexels wrote (hle_nvn.c write_texels: z = zoffset + k)
            pthread_mutex_t *m = fmu_of(t); pthread_mutex_lock(m);
            etr_tf_tex x;
            if (!tf_get(t, &x)) { atomic_fetch_add_explicit(&c_tf_unknown, 1, memory_order_relaxed); pthread_mutex_unlock(m); return; }
            if (x.d.target == NVN_TEXTURE_TARGET_3D) { const uint64_t t0 = vkn_now_ns(); tf_done(&x, etr_vkn_texfill_z(&x, kind, level, (unsigned)r->zoffset, (unsigned)r->depth)); pthread_mutex_unlock(m); etr_vkn_texfill_sig_time(kind, t0); return; }
            pthread_mutex_unlock(m);
        }
        layer += (unsigned)r->zoffset; n = (unsigned)r->depth;   // (tf: a 3D image ignores layers)
    }
    tf_fill(t, kind, level, layer, n);
}
static void w_wtex(const void *t, const void *v, const void *rg, const void *src) { sig_tex(t, SIG_WRITE); if (o_wtex) o_wtex(t, v, rg, src); sig_fill(t, v, rg, ETR_TF_WRITE); }
static void w_ftex(const void *t, const void *v, const void *rg) { sig_tex(t, SIG_FLUSH); if (o_ftex) o_ftex(t, v, rg); sig_fill(t, v, rg, ETR_TF_FLUSH); }
// [2.12] nvnTextureGetViewOffset: the mark of an engine function's memcpy (see mark())
typedef ptrdiff_t (*fn_gvo)(const void *, const void *);
static fn_gvo o_gvo;
static ptrdiff_t w_gvo(const void *t, const void *v) {
    const ptrdiff_t off = o_gvo ? o_gvo(t, v) : 0;
    if (t && etr_vkn_texfill_level() > 0) {
        view_t w; const int hv = view_in(v, &w);
        mark(t, hv && w.set_levels ? (unsigned)w.base_level : 0, hv && w.set_layers ? (unsigned)w.min_layer : 0, hv && w.set_layers && w.nlayers > 0 ? (unsigned)w.nlayers : 1);
    }
    return off;
}
static void w_frange(const void *pool, ptrdiff_t off, size_t n) {
    if (o_frange) o_frange(pool, off, n);
    const pool_t *p = (const pool_t *)pool;
    if (p && p->mem && off >= 0 && n) rsig_push(p->mem + off, n, SIG_RANGE);
    sig_count(SIG_RANGE, 1);   // (whether it hit a texture: the tex thread counts)
}
typedef struct { void *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, pad; } etr_map_req;
static uint8_t w_mapv(void *pool, int n, const void *rqv) {
    const uint8_t ok = o_mapv ? o_mapv(pool, n, rqv) : 0;
    const pool_t *p = (const pool_t *)pool; const etr_map_req *rq = (const etr_map_req *)rqv;
    for (int k = 0; ok && p && p->mem && rq && k < n; k++) {
        atomic_fetch_add_explicit(&c_mapv_req, 1, RLX); atomic_fetch_add_explicit(&c_mapv_bytes, rq[k].size, RLX);
        if (!rq[k].phys) atomic_fetch_add_explicit(&c_mapv_unmap, 1, RLX);
        if (rq[k].voff >= 0 && rq[k].size) rsig_push(p->mem + rq[k].voff, rq[k].size, SIG_MAPV);
    }
    if (ok) sig_count(SIG_MAPV, 1);
    return ok;
}
static void w_evsig(void *e, int mode, uint32_t v) { if (o_evsig) o_evsig(e, mode, v); sig_count(SIG_EVENT, 1); }

// ---------------------------------------------------------------- the tex thread: range signals, TEXSIG
static tspan *g_ix, *g_ix2; static uint32_t g_nix, g_capix; static uint64_t g_ix_gen = ~0ull;
static int span_cmp(const void *a, const void *b) { const tspan *x = a, *y = b; return x->lo < y->lo ? -1 : x->lo > y->lo; }
// [Р8 2.12] DM_VK_NATIVE_TEXIX (1 default): the index is sorted by hle_etr_vkn_rsort.h (radix, O(n)); 0 = libc qsort as before. The
// rebuild runs after every texture Initialize / Finalize, at the next lookup (a CopyBufferToBuffer / ClearBuffer on a recording thread,
// the tex thread's signals): ~25 000 spans in combat, qsort's ~0.9 ms a frame was the "local_qsort" of the engine threads (Р8).
static int g_ixsort = -1;
static _Atomic uint64_t c_ix_builds, c_ix_spans, c_ix_ns, c_ix_max_ns;
static void ix_build(void) {   // under g_tmu
    const uint64_t gen = atomic_load(&g_tr_gen);
    if (gen == g_ix_gen) return;
    if (g_ixsort < 0) { const char *e = getenv("DM_VK_NATIVE_TEXIX"); g_ixsort = e && *e ? atoi(e) != 0 : 1; }
    const uint64_t t0 = vkn_now_ns();
    if (g_capix < g_nlive + 1) {
        const uint32_t cap = g_nlive + 1024;
        tspan *n = realloc(g_ix, sizeof *n * cap); if (!n) return; g_ix = n;
        tspan *n2 = realloc(g_ix2, sizeof *n2 * cap); if (!n2) return; g_ix2 = n2;
        g_capix = cap;
    }
    g_nix = 0;
    for (uint32_t i = 0; i < g_nlive; i++) if (g_live[i].lo && g_live[i].hi > g_live[i].lo) g_ix[g_nix++] = g_live[i];
    if (g_ixsort) {
        static uint32_t cnt[8][256];   // (under g_tmu)
        tspan *const out = etr_rsort_u64(g_ix, g_ix2, g_nix, sizeof *g_ix, cnt);
        if (out != g_ix) { g_ix2 = g_ix; g_ix = out; }
    } else qsort(g_ix, g_nix, sizeof *g_ix, span_cmp);
    g_ix_gen = gen;
    const uint64_t dt = vkn_now_ns() - t0;
    atomic_fetch_add_explicit(&c_ix_builds, 1, memory_order_relaxed); atomic_fetch_add_explicit(&c_ix_spans, g_nix, memory_order_relaxed);
    atomic_fetch_add_explicit(&c_ix_ns, dt, memory_order_relaxed);
    if (dt > atomic_load_explicit(&c_ix_max_ns, memory_order_relaxed)) atomic_store_explicit(&c_ix_max_ns, dt, memory_order_relaxed);
}
// every texture whose storage overlaps [lo, lo+n): the predecessor of lo (storage does not overlap other storage, aliases aside) and
// every one starting inside; fn(record, overlap start); returns how many
static int ix_each(uintptr_t lo, uint64_t n, void (*fn)(trec *, uintptr_t, void *), void *ctx) {   // under g_tmu
    uint32_t a = 0, b = g_nix;
    while (a < b) { const uint32_t m = (a + b) / 2; if (g_ix[m].lo <= lo) a = m + 1; else b = m; }
    int hits = 0; const uintptr_t hi = lo + n;
    for (uint32_t i = a ? a - 1 : 0; i < g_nix && g_ix[i].lo < hi; i++) {
        if (g_ix[i].hi <= lo) continue;
        const int r = tr_find(g_ix[i].obj);
        if (r < 0 || (uintptr_t)g_tr[r].lo != g_ix[i].lo) continue;   // [Р8] (a span of an older index: the texture is gone / moved)
        fn(&g_tr[r], lo > g_ix[i].lo ? lo : g_ix[i].lo, ctx); hits++;
    }
    return hits;
}
// [bufwr 28.11] DM_VK_NATIVE_BUFWRITE (1 default; 0 = count only): the GPU writes the game makes over texture storage AS A BUFFER -
// nvnCommandBufferClearBuffer / CopyBufferToBuffer (hle_etr_vkn_rec_ops.c) - change the texels the Switch would sample there; the old
// path follows them (xbg_game.cpp invalidate_cpu_range: every image over the written range drops its GPU content and is uploaded from
// the bytes again; a partial write over a GPU-written image is its fatal "readback / merge required"). Here every texture image over the
// range is named; a ClearBuffer of 0 covering a texture's whole storage clears its image to zero right after the fill in the same
// command buffer (exact: zero bytes = zero texels for every format a target / storage image has); other writes (a non-zero fill, a
// copy, a partial cover) are counted by kind (they would need the bytes taken back into the image on the GPU: not done yet).
enum { BW_CLEAR0, BW_CLEARV, BW_COPY, BW_PART, BW_NOGPU, BW_N };
static _Atomic uint64_t c_bw[BW_N], c_bw_calls, c_bw_imgs;
static int g_bw = 1; static _Atomic int g_bw_told;
int etr_vkn_tex_bufwrite_level(void) { return g_bw; }
void etr_vkn_tex_bufwrite_set(int on) { g_bw = on ? 1 : 0; }
typedef struct { uint64_t a, n; int kind; uint32_t v; vkn_img *im[16]; uint64_t serial[16]; uint8_t full[16]; int ni, more; } bwctx;
static void on_bw(trec *r, uintptr_t at, void *cv) {
    (void)at; bwctx *c = cv;
    if (!r->img) return;
    const uint64_t lo = (uint64_t)(uintptr_t)r->lo, hi = lo + r->size;
    const int full = lo >= c->a && hi <= c->a + c->n;
    for (int i = 0; i < c->ni; i++) if (c->im[i] == r->img) { c->full[i] &= (uint8_t)full; return; }   // a shared image: once
    if (c->ni >= 16) { c->more = 1; return; }
    c->im[c->ni] = r->img; c->serial[c->ni] = r->serial; c->full[c->ni] = (uint8_t)full; c->ni++;
}
int etr_vkn_tex_bufwrite(VkCommandBuffer cb, int ctx, uint64_t a, uint64_t n, int is_copy, uint32_t value) {
    if (!g_tr || !n) return 0;
    atomic_fetch_add_explicit(&c_bw_calls, 1, RLX);
    bwctx c; memset(&c, 0, sizeof c); c.a = a; c.n = n; c.kind = is_copy; c.v = value;
    // [Р8 2.12] a copy is only named and counted (nothing is done to its images): it looks up the index as it stands (rebuilt by the next
    // ClearBuffer / the tex thread) instead of sorting it again on the recording thread - textures made since are not counted there
    pthread_mutex_lock(&g_tmu); if (!is_copy || !g_ix || !g_ixsort) ix_build(); ix_each((uintptr_t)a, n, on_bw, &c); pthread_mutex_unlock(&g_tmu);
    int done = 0;
    for (int i = 0; i < c.ni; i++) {
        vkn_img *im = c.im[i]; const int gpu = __atomic_load_n(&im->gpu_written, __ATOMIC_RELAXED) != 0;
        atomic_fetch_add_explicit(&c_bw_imgs, 1, RLX);
        const int k = !c.full[i] ? BW_PART : is_copy ? BW_COPY : value ? BW_CLEARV : BW_CLEAR0;
        atomic_fetch_add_explicit(&c_bw[k], 1, RLX); if (!gpu) atomic_fetch_add_explicit(&c_bw[BW_NOGPU], 1, RLX);
        const int act = g_bw && k == BW_CLEAR0 && cb && im->bound && !vkn_fmt_is_compressed(im->d.format) && (im->d.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && !vkn_rp_use(im);
        if (atomic_fetch_add(&g_bw_told, 1) < 16)
            LOG("[vkn] tex bufwrite [28.11]: ctx %d %s %#llx+%#llx over texture #%llx (image %ux%u fmt %d, %s, %s cover)%s", ctx, is_copy ? "CopyBufferToBuffer into" : "ClearBuffer of",
                (unsigned long long)a, (unsigned long long)n, (unsigned long long)c.serial[i], im->d.w, im->d.h, (int)im->d.format, gpu ? "GPU-written" : "filled from the storage",
                c.full[i] ? "whole" : "PARTIAL", act ? ": its image cleared to zero (DM_VK_NATIVE_BUFWRITE=1)" : k == BW_CLEAR0 ? (g_bw ? ": not cleared (no memory / format)" : ": counted (DM_VK_NATIVE_BUFWRITE=0)") : ": counted (not taken back yet)");
        if (!act) continue;
        const VkImageAspectFlags as = vkn_rp_aspects(im->d.format); const VkImageLayout rest = vkn_rp_rest(im);
        const VkImageSubresourceRange sr = {as, 0, im->d.levels, 0, im->d.layers};
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                  .oldLayout = rest, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = im->img, .subresourceRange = sr};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        if (as & VK_IMAGE_ASPECT_COLOR_BIT) { const VkClearColorValue z = {{0, 0, 0, 0}}; vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr); }
        else { const VkClearDepthStencilValue z = {0, 0}; vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &z, 1, &sr); }
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = rest;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        vkn_img_stamp_by(im, ctx, VKN_WK_CLEAR);
        done++;
    }
    return done;
}
void etr_vkn_tex_bufwrite_stats(uint64_t out[8]) {
    out[0] = atomic_load(&c_bw_calls); out[1] = atomic_load(&c_bw_imgs);
    for (int i = 0; i < BW_N; i++) out[2 + i] = atomic_load(&c_bw[i]);
}
// [2.12] fills a range signal asks for (collected under g_tmu, made after it: the fill takes the frame queue's lock)
typedef struct { const void *obj; uint64_t off, n; } rfill;
enum { RFILL = 1024 };
typedef struct { const rsig *s; rfill *q; uint32_t nq; } rctx;
static _Atomic uint64_t c_tf_rfill_lost;
static void on_range_sig(trec *r, uintptr_t at, void *ctxv) {
    rctx *rc = ctxv; const rsig *s = rc->s;
    if (rc->q && s->kind == SIG_RANGE) {
        const uint64_t off = at - (uintptr_t)r->lo, end = (uint64_t)(s->lo + s->n - (uintptr_t)r->lo);
        if (rc->nq < RFILL) rc->q[rc->nq++] = (rfill){r->obj, off, (end < r->size ? end : r->size) - off};
        else atomic_fetch_add_explicit(&c_tf_rfill_lost, 1, RLX);
    }
    if (s->ns > r->sig_ns) r->sig_ns = s->ns;
    r->sigs++;
    if (s->kind == SIG_MAPV) {   // Н5: which level the mapping starts in
        unsigned lv = 0; const uint64_t off = at - (uintptr_t)r->lo;
        for (unsigned l = 1; l < (unsigned)r->d.levels && l < 16; l++) if (nvn_tex_level_offset(&r->d, l) <= off) lv = l; else break;
        atomic_fetch_add_explicit(&c_mapv_lvl[lv < 3 ? lv : 3], 1, RLX);
    }
}
// TEXSIG state
static uint32_t g_cover_ms = 1000, g_judge_ms = 3000;
void etr_vkn_texsig_set_window_ms(uint32_t cover, uint32_t judge) { g_cover_ms = cover; g_judge_ms = judge; }
typedef struct { uintptr_t lo; size_t len; } etr_dev;   // = nvn_dirty_ev
int nvn_dirty_event_read(uint64_t *cursor, etr_dev *out, int max) __attribute__((weak));
uint64_t nvn_dirty_event_head(void) __attribute__((weak));
int nvn_sparse_phys_users(const void *pp, uint64_t n, uint64_t (*out)[2], int cap) __attribute__((weak));
extern void (*nvn_dirty_fault_tap)(const void *addr, const void *uc) __attribute__((weak));
static uint64_t g_ev_cur; static int g_ev_init;
static _Atomic uint64_t c_ev, c_ev_lost, c_ev_tex, c_ev_notex, c_ev_virt, c_cov, c_cov_late, c_unc, c_unc_tex, c_written;
// the fault tap: a lock-free ring {addr, pc, lr} (written in the signal handler)
enum { TAP_N = 4096 };
typedef struct { _Atomic uint64_t seq; _Atomic uintptr_t addr, pc, lr; } tap_slot;
static tap_slot g_tap[TAP_N]; static _Atomic uint64_t g_tap_head; static uint64_t g_tap_cur;
void etr_vkn_texsig_fault_tap(const void *addr, const void *uc) {
    uintptr_t pc = 0, lr = 0;
#if defined(__aarch64__) && defined(__linux__)
    if (uc) { const ucontext_t *u = (const ucontext_t *)uc; pc = (uintptr_t)u->uc_mcontext.pc; lr = (uintptr_t)u->uc_mcontext.regs[30]; }
#else
    (void)uc; pc = (uintptr_t)t_test_ra;
#endif
    const uint64_t i = atomic_fetch_add_explicit(&g_tap_head, 1, RLX);
    tap_slot *s = &g_tap[i % TAP_N];
    atomic_store_explicit(&s->seq, 0, RLX); atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&s->addr, (uintptr_t)addr, RLX); atomic_store_explicit(&s->pc, pc, RLX); atomic_store_explicit(&s->lr, lr, RLX);
    atomic_store_explicit(&s->seq, i + 1, memory_order_release);
}
enum { RECENT = 1024 };
typedef struct { uintptr_t addr, pc, lr; } tap_ent;
static tap_ent g_recent[RECENT]; static uint32_t g_nrecent, g_recent_at;
static void tap_drain(void) {
    const uint64_t head = atomic_load(&g_tap_head);
    if (head - g_tap_cur > TAP_N) g_tap_cur = head - TAP_N;
    for (; g_tap_cur < head; g_tap_cur++) {
        tap_slot *s = &g_tap[g_tap_cur % TAP_N];
        if (atomic_load_explicit(&s->seq, memory_order_acquire) != g_tap_cur + 1) break;
        tap_ent e = {atomic_load_explicit(&s->addr, RLX), atomic_load_explicit(&s->pc, RLX), atomic_load_explicit(&s->lr, RLX)};
        g_recent[g_recent_at] = e; g_recent_at = (g_recent_at + 1) % RECENT; if (g_nrecent < RECENT) g_nrecent++;
    }
}
static const tap_ent *tap_find(uintptr_t lo, size_t len) {   // newest first
    for (uint32_t k = 0; k < g_nrecent; k++) { const tap_ent *e = &g_recent[(g_recent_at + RECENT - 1 - k) % RECENT]; if (e->addr >= lo && e->addr < lo + len) return e; }
    return NULL;
}
// uncovered writes by site (pc -> count, lr of the first)
enum { SITES = 64 };
typedef struct { uint64_t pc, lr, n, tex; } usite;
static usite g_us[SITES]; static uint32_t g_nus; static uint64_t c_us_lost; static int g_unc_logged;
static uint64_t mainoff(uintptr_t a) { const uintptr_t b = (uintptr_t)g_base; return a >= b && a < b + g_text_end ? (uint64_t)(a - b) : 0; }
typedef struct { uint64_t now; const tap_ent *tap; } ev_ctx;
enum { PEND_N = 8192 };
static const void *g_pend[PEND_N]; static uint32_t g_npend; static _Atomic uint64_t c_pend_lost;   // textures with a write waiting for its signal
static void on_event(trec *r, uintptr_t at, void *ctxv) {
    (void)at; const ev_ctx *c = ctxv;
    atomic_fetch_add_explicit(&c_ev_tex, 1, RLX);
    if (!r->written) { r->written = 1; atomic_fetch_add_explicit(&c_written, 1, RLX); }
    r->writes++;
    const uint64_t cover = (uint64_t)g_cover_ms * 1000000ull;
    if (r->sig_ns && r->sig_ns + cover >= c->now) { atomic_fetch_add_explicit(&c_cov, 1, RLX); return; }   // a signal just before
    if (!r->pend_ns) {
        if (g_npend >= PEND_N) { atomic_fetch_add_explicit(&c_pend_lost, 1, RLX); return; }
        g_pend[g_npend++] = r->obj;
        r->pend_ns = c->now; r->pend_pc = c->tap ? c->tap->pc : 0; r->pend_lr = c->tap ? c->tap->lr : 0;
    }
}
static void judge_pending(uint64_t now) {   // under g_tmu
    const uint64_t cover = (uint64_t)g_cover_ms * 1000000ull, judge = (uint64_t)g_judge_ms * 1000000ull;
    uint32_t keep = 0;
    for (uint32_t q = 0; q < g_npend; q++) {
        const int i = tr_find(g_pend[q]);
        if (i < 0) continue;   // finalized meanwhile
        trec *r = &g_tr[i];
        if (!r->pend_ns) continue;
        if (r->sig_ns + cover >= r->pend_ns) { atomic_fetch_add_explicit(&c_cov_late, 1, RLX); r->pend_ns = 0; continue; }   // a signal after the write
        if (now - r->pend_ns < judge) { g_pend[keep++] = g_pend[q]; continue; }
        atomic_fetch_add_explicit(&c_unc, 1, RLX); if (!r->unc) atomic_fetch_add_explicit(&c_unc_tex, 1, RLX); r->unc++;
        const uint64_t pc = mainoff(r->pend_pc), lr = mainoff(r->pend_lr);
        uint32_t k = 0; while (k < g_nus && g_us[k].pc != pc) k++;
        if (k == g_nus) { if (g_nus < SITES) { g_us[k].pc = pc; g_us[k].lr = lr; g_us[k].tex = r->serial; g_nus++; } else { c_us_lost++; k = SITES; } }
        if (k < SITES) g_us[k].n++;
        if (g_unc_logged < 16) {
            g_unc_logged++;
            char wp[64], wl[64];
            if (!r->pend_pc) snprintf(wp, sizeof wp, "host (no fault: an HLE write)"); else snprintf(wp, sizeof wp, "%s+%#llx", pc ? "main" : "other", (unsigned long long)(pc ? pc : r->pend_pc));
            if (!r->pend_lr) snprintf(wl, sizeof wl, "-"); else snprintf(wl, sizeof wl, "%s+%#llx", lr ? "main" : "other", (unsigned long long)(lr ? lr : r->pend_lr));
            LOG(RED "[vkn] texsig: UNCOVERED write: texture #%llu (format %#x, %ux%ux%u, %u levels, %.1f KB at %p, pool type %d): no engine signal within %u ms of the write; writer pc %s lr %s",
                (unsigned long long)r->serial, r->d.format, r->d.width, r->d.height, r->d.depth, r->d.levels, r->size / 1024.0, (void *)r->lo, r->ptype, g_cover_ms, wp, wl);
        }
        r->pend_ns = 0;
    }
    g_npend = keep;
}
static void texsig_tick_locked(void);
static pthread_mutex_t g_tick_mu = PTHREAD_MUTEX_INITIALIZER;   // one pass at a time (the thread; tests call it too)
void etr_vkn_texsig_tick(void) { pthread_mutex_lock(&g_tick_mu); texsig_tick_locked(); pthread_mutex_unlock(&g_tick_mu); }
static void texsig_tick_locked(void) {
    // range signals first (they are older than the events read below or as old)
    rsig batch[512]; uint32_t nb;
    for (;;) {
        pthread_mutex_lock(&g_rs_mu);
        nb = 0; while (g_rs_tail != g_rs_head && nb < 512) batch[nb++] = g_rs[g_rs_tail++ % RS_N];
        pthread_mutex_unlock(&g_rs_mu);
        if (!nb) break;
        static rfill q[RFILL]; rctx rc = {NULL, etr_vkn_texfill_level() > 0 ? q : NULL, 0};   // (one tick at a time: g_tick_mu)
        pthread_mutex_lock(&g_tmu); ix_build();
        for (uint32_t i = 0; i < nb; i++) {
            rc.s = &batch[i];
            const int hits = ix_each(batch[i].lo, batch[i].n, on_range_sig, &rc);
            if (!hits) atomic_fetch_add_explicit(&c_sig_notex[batch[i].kind], 1, RLX);
            if (batch[i].kind == SIG_MAPV) atomic_fetch_add_explicit(hits ? &c_mapv_tex : &c_mapv_none, 1, RLX);
        }
        pthread_mutex_unlock(&g_tmu);
        for (uint32_t i = 0; i < rc.nq; i++) {   // [2.12] FlushMappedRange over texture storage: the subresources it covers
            const uint64_t t0 = vkn_now_ns();   // [3.4]
            pthread_mutex_t *m = fmu_of(q[i].obj); pthread_mutex_lock(m);   // [2.12b]
            etr_tf_tex t; if (tf_get(q[i].obj, &t)) tf_done(&t, etr_vkn_texfill_range(&t, ETR_TF_RANGE, q[i].off, q[i].n));
            pthread_mutex_unlock(m);
            etr_vkn_texfill_sig_time(ETR_TF_RANGE, t0);
        }
    }
    if (g_sig < 2 || !nvn_dirty_event_read) return;
    if (!g_ev_init) { g_ev_init = 1; g_ev_cur = nvn_dirty_event_head ? nvn_dirty_event_head() : 0; }
    tap_drain();
    etr_dev ev[256];
    const uint64_t now = vkn_now_ns();
    for (;;) {
        const int n = nvn_dirty_event_read(&g_ev_cur, ev, 256);
        if (n < 0) { atomic_fetch_add_explicit(&c_ev_lost, 1, RLX); continue; }
        if (!n) break;
        pthread_mutex_lock(&g_tmu); ix_build();
        for (int i = 0; i < n; i++) {
            atomic_fetch_add_explicit(&c_ev, 1, RLX);
            ev_ctx c = {now, tap_find(ev[i].lo, ev[i].len)};
            int hits = ix_each(ev[i].lo, ev[i].len, on_event, &c);
            if (nvn_sparse_phys_users) {   // virtual-pool textures over a written physical page
                uint64_t out[16][2]; ETR_NU(ETR_NU_PHYS_USERS); const int k = nvn_sparse_phys_users((const void *)ev[i].lo, ev[i].len, out, 16);
                for (int j = 0; j < k; j++) { const int h = ix_each((uintptr_t)out[j][0], out[j][1], on_event, &c); hits += h; if (h) atomic_fetch_add_explicit(&c_ev_virt, 1, RLX); }
            }
            if (!hits) atomic_fetch_add_explicit(&c_ev_notex, 1, RLX);
        }
        pthread_mutex_unlock(&g_tmu);
    }
    pthread_mutex_lock(&g_tmu); judge_pending(now); pthread_mutex_unlock(&g_tmu);
}
static void *tex_thread(void *arg) { (void)arg; for (;;) { usleep(100000); etr_vkn_texsig_tick(); } return NULL; }

// ---------------------------------------------------------------- census
static uint64_t sum6(_Atomic uint64_t *a, int n) { uint64_t s = 0; for (int i = 0; i < n; i++) s += atomic_load(&a[i]); return s; }
// [2.12] the textures a draw may sample (in a heap, or fetched by a draw / dispatch as a per-number view) whose image no fill ever reached:
// not GPU-written (no attachment / storage usage), registered at least 2 s ago. Count + the first 16.
// [2.12b 26.11] + the census fallback (DM_VK_NATIVE_TEXFILL_FALLBACK=1, default): each of them (at most FB_N a census) is filled whole from
// its storage now (ETR_TF_CENSUS; all-zero ASTC blocks -> transparent black, DM_VK_NATIVE_TEXFILL_ASTC0), so a signal we do not hook yet
// leaves the storage's state or a neutral block, never magenta. The census line still counts and names them (the missing signal is a bug).
// [3.3 29.11] #55 (BC6H 128x128, 7 levels, 1536 layers = the env-probe cube array, 36 MB in pool type 2), the only census-fallback texture of
// every run since f27: its real data come at a level load through nvnTextureWriteTexels (g6b-1-wide: WriteTexels +5647 / +5283 subresources
// around loads #1 / #2, signals we fill), but the shell's deferred composite samples it before any write - NOBODY has written it then, its
// storage is zero, and NVN samples the storage: zero texels. That is not a missing signal, it is the texture's initial state. So
// (DM_VK_NATIVE_FLUSHRANGE >= 1) a never-filled sampled texture whose storage is ALL ZERO is filled from it (= zero texels, the same fill)
// and counted "never written (zero storage)", not red; only one whose storage holds data no signal named stays the red census fallback and
// in the "NEVER filled but sampled" list. =0: as before (every one red).
enum { FB_N = 256 };
typedef struct { const void *obj; uint64_t serial; nvn_texdesc d; int8_t ptype; uint8_t lazy, drawn, zero; } fbcand;
static fbcand g_fb[FB_N]; static uint32_t g_nfb;   // (the census runs on one thread at a time: g_census_mu)
static pthread_mutex_t g_census_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_tf_fb_tex, c_tf_fb_sub, c_tf_fb_empty, c_tf_fb_zero, c_tf_fb_zero_sub; static int g_fb_red;
static uint64_t never_filled(void) {   // the candidates -> g_fb (at most FB_N), their count
    uint64_t n = 0;
    const uint64_t now = vkn_now_ns();
    g_nfb = 0;
    pthread_mutex_lock(&g_tmu);
    for (uint32_t i = 0; i < TR_N && g_tr; i++) {
        const trec *r = &g_tr[i];
        if (!r->obj || !r->img || r->fills || !(r->in_heap || r->used_draw) || !r->reg_ns || now - r->reg_ns < 2000000000ull) continue;
        if (r->img->d.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) continue;
        if (g_nfb < FB_N) g_fb[g_nfb++] = (fbcand){r->obj, r->serial, r->d, r->ptype, (uint8_t)!r->img->bound, r->used_draw, 0};
        n++;
    }
    pthread_mutex_unlock(&g_tmu);
    return n;
}
static int all_zero(const uint8_t *p, uint64_t n) {
    uint64_t i = 0; for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); if (w) return 0; }
    for (; i < n; i++) if (p[i]) return 0;
    return 1;
}
// [2.12b] the census fallback over the candidates never_filled collected (still never filled, same texture: checked under its stripe); -> the
// candidates whose storage was all zero ([3.3]: their zero flag set)
static uint32_t fallback_fill(void) {
    uint32_t zeros = 0;
    for (uint32_t k = 0; k < g_nfb; k++) {
        pthread_mutex_t *m = fmu_of(g_fb[k].obj); pthread_mutex_lock(m);
        etr_tf_tex t; int still = 0, tried = 0;
        pthread_mutex_lock(&g_tmu);
        const int i = tr_find(g_fb[k].obj);
        still = i >= 0 && g_tr[i].serial == g_fb[k].serial && !g_tr[i].fills;
        tried = still && g_tr[i].fb;
        pthread_mutex_unlock(&g_tmu);
        if (still && tf_get(g_fb[k].obj, &t) && t.serial == g_fb[k].serial) {
            const int zero = g_frange && t.mem && t.size && all_zero(t.mem, t.size);   // [3.3]
            if (zero) { g_fb[k].zero = 1; zeros++; }
            if (!tried && etr_vkn_texfill_fallback()) {
                pthread_mutex_lock(&g_tmu); const int j = tr_find(g_fb[k].obj); if (j >= 0 && g_tr[j].serial == t.serial) g_tr[j].fb = 1; pthread_mutex_unlock(&g_tmu);
                const int n = tf_whole(&t, ETR_TF_CENSUS);
                tf_done(&t, n);
                if (zero) { atomic_fetch_add_explicit(&c_tf_fb_zero, 1, RLX); atomic_fetch_add_explicit(&c_tf_fb_zero_sub, (uint64_t)n, RLX); }
                else { atomic_fetch_add_explicit(&c_tf_fb_tex, 1, RLX); atomic_fetch_add_explicit(&c_tf_fb_sub, (uint64_t)n, RLX); }
                if (!n) atomic_fetch_add_explicit(&c_tf_fb_empty, 1, RLX);
                if (g_fb_red < 16) {
                    g_fb_red++;
                    LOG("%s[vkn] texfill: census%s: texture #%llu (format %#x %ux%ux%u, %u levels, %s, pool type %d, storage %p+%#llx) sampled but no fill signal reached it: %s, %d subresources",
                        zero ? "" : RED, zero ? " (never written)" : " fallback", (unsigned long long)t.serial, t.d.format, t.d.width, t.d.height, t.d.depth, t.d.levels,
                        (t.d.flags & NVN_TEXTURE_FLAGS_LINEAR) ? "LINEAR" : "block-linear", t.ptype, (const void *)t.mem, (unsigned long long)t.size,
                        zero ? "its storage is all zero (nobody wrote it: NVN samples zero texels), filled as zero" : "filled from its storage (its bytes came by a signal we do not hook)", n);
                }
            }
        }
        pthread_mutex_unlock(m);
    }
    return zeros;
}
static void never_list(char *b, size_t cap) {   // the first 16 candidates that are not "never written (zero storage)"
    int o = 0, shown = 0; b[0] = 0;
    for (uint32_t k = 0; k < g_nfb && shown < 16 && o < (int)cap - 120; k++) {
        const fbcand *r = &g_fb[k]; if (r->zero) continue;
        o += snprintf(b + o, cap - (size_t)o, "%s#%llu fmt %#x %ux%ux%u lv %u %s pool type %d%s%s", shown ? ", " : "", (unsigned long long)r->serial, r->d.format, r->d.width, r->d.height,
                      r->d.depth, r->d.levels, (r->d.flags & NVN_TEXTURE_FLAGS_LINEAR) ? "LINEAR" : "BL", r->ptype, r->lazy ? " lazy" : "", r->drawn ? " drawn" : "");
        shown++;
    }
}
// [0.7 27.11] DM_VK_NATIVE_TEXMEM: a copy of the records (under g_tmu, nothing else held) -> the "[vkn] tex mem" lines (hle_etr_vkn_texmem.c)
static void texmem_line(const char *ln, void *u) { (void)u; LOG("%s", ln); }
static void texmem_census(void) {
    if (!g_tr) return;
    pthread_mutex_lock(&g_tmu);
    const uint32_t cap = g_ntr + 16; etr_texmem_rec *t = calloc(cap, sizeof *t); uint32_t n = 0;
    for (uint32_t i = 0; t && i < TR_N && n < cap; i++) {
        const trec *r = &g_tr[i]; if (!r->obj) continue;
        etr_texmem_rec *x = &t[n++];
        x->serial = r->serial; x->storage = r->size; x->ptype = r->ptype; x->sub = r->sub; x->alias = r->al; x->in_heap = r->in_heap; x->drawn = r->used_draw; x->fills = r->fills;
        x->w = r->d.width; x->h = r->d.height; x->d = 1; x->levels = r->d.levels; x->layers = 1; x->vf = (int32_t)r->vf;
        if (r->img) {
            const vkn_img *im = r->img;
            x->has_img = 1; x->bytes = r->al ? 0 : im->grp ? vkn_img_grp_charge(im) : im->need; x->grp = im->grp != NULL;   // [3.1] a group's bytes charged once (its newest image) x->bound = im->bound != 0; x->vf = (int32_t)im->d.format;
            x->w = im->d.w; x->h = im->d.h; x->d = im->d.d ? im->d.d : 1; x->levels = im->d.levels; x->layers = im->d.layers ? im->d.layers : 1;
            x->rt = (im->d.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
            x->storage_img = (im->d.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
        }
    }
    pthread_mutex_unlock(&g_tmu);
    if (!t) return;
    etr_vkn_texmem_report(t, n, texmem_line, NULL);
    free(t);
}
void etr_vkn_tex_census(void) {
    if (!g_installed) return;
    {   // [Р8 2.12] the address index rebuilds of the last window
        static uint64_t lb, ls, ln; const uint64_t b = atomic_load(&c_ix_builds), sp = atomic_load(&c_ix_spans), ns = atomic_load(&c_ix_ns);
        if (b != lb) {
            const uint64_t db = b - lb;
            LOG("[vkn] tex index/10s [Р8]: address index rebuilt %llu times (after texture Initialize / Finalize, at the next lookup: CopyBufferToBuffer / "
                "ClearBuffer on a recording thread, the tex thread), %.0f spans each, %.3f ms each, %.2f ms in all, max %.3f ms (under the texture lock); "
                "buffer writes looked up since start %llu; DM_VK_NATIVE_TEXIX=%d (%s)",
                (unsigned long long)db, (double)(sp - ls) / (double)db, (double)(ns - ln) / 1e6 / (double)db, (double)(ns - ln) / 1e6,
                atomic_exchange(&c_ix_max_ns, 0) / 1e6, (unsigned long long)atomic_load(&c_bw_calls), g_ixsort, g_ixsort == 0 ? "libc qsort" : "radix sort");
            lb = b; ls = sp; ln = ns;
        }
    }
    {   // [bufwr 28.11]
        static uint64_t last; const uint64_t imgs = atomic_load(&c_bw_imgs);
        if (imgs != last) {
            LOG("[vkn] tex bufwrite [28.11]: ClearBuffer / CopyBufferToBuffer over texture storage: calls %llu, images over the range %llu: whole + ClearBuffer 0 %llu (cleared to zero), "
                "whole + ClearBuffer of a value %llu, whole + copy %llu, partial %llu; of them filled from the storage (not GPU-written) %llu; DM_VK_NATIVE_BUFWRITE=%d",
                (unsigned long long)atomic_load(&c_bw_calls), (unsigned long long)imgs, (unsigned long long)atomic_load(&c_bw[BW_CLEAR0]), (unsigned long long)atomic_load(&c_bw[BW_CLEARV]),
                (unsigned long long)atomic_load(&c_bw[BW_COPY]), (unsigned long long)atomic_load(&c_bw[BW_PART]), (unsigned long long)atomic_load(&c_bw[BW_NOGPU]), g_bw);
            last = imgs;
        }
    }
    if (etr_vkn_texmem_period()) { vkn_heap_stats hs; vkn_heap_stats_get(&hs); if (etr_vkn_texmem_due(vkn_now_ns(), hs.imgs_live)) texmem_census(); }   // [0.7 27.11]
    if (etr_vkn_texfill_level() > 0) {   // [2.12] every 10 s
        static char nb[2400];
        pthread_mutex_lock(&g_census_mu);
        const uint64_t nf = never_filled();
        const uint32_t nz = fallback_fill();   // [2.12b] / [3.3] (zero-storage ones: not in the red list)
        never_list(nb, sizeof nb);
        etr_vkn_texfill_census(nf - nz, nb);
        pthread_mutex_unlock(&g_census_mu);
        const uint64_t a = atomic_load(&c_tf_noview_out), q = atomic_load(&c_tf_fo_queued), u = atomic_load(&c_tf_unknown), ml = atomic_load(&c_tf_marks_lost), rl = atomic_load(&c_tf_rfill_lost);
        const uint64_t fo_whole = atomic_load(&c_tf_fo_whole), fb = atomic_load(&c_tf_fb_tex), fvb = atomic_load(&c_fv_bad), fvn = atomic_load(&c_fv_never);
        char fv[256] = "";
        if (g_frange == 2) snprintf(fv, sizeof fv, "; =2 check (against what =1 fills: the range + never-filled subresources): signals %llu, subresources %llu (not filled by =1 %llu; never filled, outside the range, filled by =1 %llu), RANGE MISSED changed subresources: %llu signal(s)",
                                    (unsigned long long)atomic_load(&c_fv_sig), (unsigned long long)atomic_load(&c_fv_sub), (unsigned long long)atomic_load(&c_fv_saved), (unsigned long long)fvn, (unsigned long long)fvb);
        LOG("%s[vkn] texfill signals: GetViewOffset outside the upload functions (a level pointer handed out) %llu, TexFlushOnly to the engine's upload queue %llu, "
            "TexFlushOnly fills (DM_VK_NATIVE_FLUSHRANGE=%d): by the written range %llu (of them through the physical pages, pointer outside the storage: %llu), "
            "whole texture %llu (not a virtual range of ours %llu, written pages not mapped into the storage %llu, fewer than 16 bytes %llu, FLUSHRANGE=0 %llu), subresources %llu "
            "(of them never filled before, outside the range: %llu)%s; "
            "census fallback: textures %llu (subresources %llu, nothing fillable %llu), never written (zero storage, filled as zero) %llu (subresources %llu); "
            "signals on textures we do not know %llu; marks lost %llu (merged %llu, collapsed to the whole texture %llu), range fills lost %llu",
            ml || rl || fo_whole || fb || fvb ? RED : "", (unsigned long long)a, (unsigned long long)q, g_frange,
            (unsigned long long)atomic_load(&c_tf_fo_range), (unsigned long long)atomic_load(&c_tf_fo_phys), (unsigned long long)fo_whole,
            (unsigned long long)atomic_load(&c_tf_fo_why[FO_NOTVIRT]), (unsigned long long)atomic_load(&c_tf_fo_why[FO_UNMAPPED]), (unsigned long long)atomic_load(&c_tf_fo_why[FO_SMALL]),
            (unsigned long long)atomic_load(&c_tf_fo_why[FO_OLD]), (unsigned long long)atomic_load(&c_tf_fo_subres), (unsigned long long)atomic_load(&c_tf_fo_first), fv,
            (unsigned long long)fb, (unsigned long long)atomic_load(&c_tf_fb_sub), (unsigned long long)atomic_load(&c_tf_fb_empty),
            (unsigned long long)atomic_load(&c_tf_fb_zero), (unsigned long long)atomic_load(&c_tf_fb_zero_sub),
            (unsigned long long)u, (unsigned long long)ml, (unsigned long long)atomic_load(&c_tf_marks_merged), (unsigned long long)atomic_load(&c_tf_marks_collapsed), (unsigned long long)rl);
    }
    etr_vkn_rtalias_census();   // [3.1 29.11]
    etr_vkn_alias_census();   // [С4/1 fast30]
    if (etr_vkn_ghost_census) etr_vkn_ghost_census();   // [fast33]
    vkn_heap_collect(0);
    vkn_heap_stats s; vkn_heap_stats_get(&s);
    static uint64_t last; const uint64_t key = atomic_load(&c_made) * 31 + atomic_load(&c_fin) * 7 + atomic_load(&c_reg) * 3 + sum6(c_sig, SIG_N) + s.views_made + atomic_load(&c_ev) + atomic_load(&c_unc);
    if (key == last) return;
    last = key;
    uint32_t heaps = 0, hi = 0, hcap = 0; pthread_mutex_lock(&g_reg_mu); for (int i = 0; i < TPOOLS; i++) if (g_tp[i].tp) { heaps++; if (g_tp[i].hi > hi) hi = g_tp[i].hi; hcap += vkn_heap_cap(g_tp[i].h); } pthread_mutex_unlock(&g_reg_mu);
    pthread_mutex_lock(&g_tmu); const uint32_t live = g_ntr; pthread_mutex_unlock(&g_tmu);
    long rss_kb = -1; { FILE *f = fopen("/proc/self/status", "r"); char ln[128]; while (f && fgets(ln, sizeof ln, f)) if (!strncmp(ln, "VmRSS:", 6)) { rss_kb = strtol(ln + 6, NULL, 10); break; } if (f) fclose(f); }
    LOG("[vkn] textures: live %u (made %llu, finalized %llu, initialised again %llu, table full %llu); images %llu (bound %llu = %.1f MB of the %.0f MB cap in %llu chunks %.0f MB + %llu own %.1f MB; lazy %llu = %.1f MB: over the cap %llu, no memory %llu); "
        "ALL images would cost %.1f MB; none: buffer textures %llu, format unknown / unsupported %llu, refused %llu; substitutes BC %llu ASTC %llu RGB %llu depth %llu usage %llu; targets %llu, storage %llu; "
        "storage pool types 0:%llu 1:%llu 2:%llu 3:%llu 4:%llu 5:%llu 6:%llu 7:%llu virtual:%llu unknown:%llu; process RSS %.0f MB (route B's tables %.1f MB)",
        live, (unsigned long long)atomic_load(&c_made), (unsigned long long)atomic_load(&c_fin), (unsigned long long)atomic_load(&c_reinit), (unsigned long long)atomic_load(&c_full),
        (unsigned long long)s.imgs_live, (unsigned long long)s.bound_live, s.bound_bytes / 1048576.0, s.mem_cap / 1048576.0, (unsigned long long)s.chunks, s.chunk_bytes / 1048576.0,
        (unsigned long long)s.dedicated, s.dedicated_bytes / 1048576.0, (unsigned long long)s.lazy_live, s.lazy_bytes / 1048576.0, (unsigned long long)s.lazy_cap, (unsigned long long)s.lazy_nomem,
        s.need_bytes / 1048576.0, (unsigned long long)atomic_load(&c_buffer_tex), (unsigned long long)atomic_load(&c_unsup), (unsigned long long)atomic_load(&c_noimg),
        (unsigned long long)atomic_load(&c_sub[SUB_BC]), (unsigned long long)atomic_load(&c_sub[SUB_ASTC]), (unsigned long long)atomic_load(&c_sub[SUB_RGB]), (unsigned long long)atomic_load(&c_sub[SUB_DEPTH]),
        (unsigned long long)atomic_load(&c_sub[SUB_USAGE]), (unsigned long long)atomic_load(&c_rt), (unsigned long long)atomic_load(&c_storage),
        (unsigned long long)atomic_load(&c_ptype[0]), (unsigned long long)atomic_load(&c_ptype[1]), (unsigned long long)atomic_load(&c_ptype[2]), (unsigned long long)atomic_load(&c_ptype[3]),
        (unsigned long long)atomic_load(&c_ptype[4]), (unsigned long long)atomic_load(&c_ptype[5]), (unsigned long long)atomic_load(&c_ptype[6]), (unsigned long long)atomic_load(&c_ptype[7]),
        (unsigned long long)atomic_load(&c_ptype[8]), (unsigned long long)atomic_load(&c_ptype[9]), rss_kb / 1024.0,
        (TR_N * sizeof(trec) + (uint64_t)(g_caplive + g_capix) * sizeof(tspan)) / 1048576.0);
    LOG("[vkn] tex heap: %u texture pools, %u entries, highest number %u; views live %llu (made %llu, refused %llu, per-image limit %llu); registrations %llu: new number %llu, same texture again %llu, "
        "REUSED after finalize %llu / while the old one lived %llu; entry = placeholder: lazy image %llu, no view %llu, unknown texture %llu; out of the heap %llu, no pool %llu",
        heaps, hcap, hi, (unsigned long long)s.views_live, (unsigned long long)s.views_made, (unsigned long long)s.views_refused, (unsigned long long)s.views_full,
        (unsigned long long)atomic_load(&c_reg), (unsigned long long)atomic_load(&c_reg_new), (unsigned long long)atomic_load(&c_reg_same), (unsigned long long)atomic_load(&c_reuse_freed),
        (unsigned long long)atomic_load(&c_reuse_alive), (unsigned long long)atomic_load(&c_reg_lazy), (unsigned long long)atomic_load(&c_reg_noview), (unsigned long long)atomic_load(&c_reg_unknown),
        (unsigned long long)atomic_load(&c_reg_out), (unsigned long long)atomic_load(&c_reg_nopool));
    char b[1024]; int o = 0;
    for (int k = 0; k < SIG_N; k++) {
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu (", k ? "; " : "", k_sig_name[k], (unsigned long long)atomic_load(&c_sig[k]));
        for (int h = 0; h <= ETR_TEXH_N; h++) { const uint64_t v = atomic_load(&c_sig_in[h][k]); if (v) o += snprintf(b + o, sizeof b - (size_t)o, "%s %llu ", h < ETR_TEXH_N ? k_hook_name[h] : "outside", (unsigned long long)v); }
        o += snprintf(b + o, sizeof b - (size_t)o, "| no texture %llu)", (unsigned long long)atomic_load(&c_sig_notex[k]));
        if (o > (int)sizeof b - 160) break;
    }
    LOG("[vkn] tex signals: %s; MapVirtual requests %llu (%.1f MB, unmaps %llu): into texture storage %llu (starting in level 0 %llu, 1 %llu, 2 %llu, 3+ %llu), into no texture %llu; range-signal ring lost %llu",
        b, (unsigned long long)atomic_load(&c_mapv_req), atomic_load(&c_mapv_bytes) / 1048576.0, (unsigned long long)atomic_load(&c_mapv_unmap), (unsigned long long)atomic_load(&c_mapv_tex),
        (unsigned long long)atomic_load(&c_mapv_lvl[0]), (unsigned long long)atomic_load(&c_mapv_lvl[1]), (unsigned long long)atomic_load(&c_mapv_lvl[2]), (unsigned long long)atomic_load(&c_mapv_lvl[3]),
        (unsigned long long)atomic_load(&c_mapv_none), (unsigned long long)atomic_load(&c_sigring_lost));
    o = 0;
    for (int k = 0; k < ETR_TEXH_N; k++) {
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu (no signal %llu", k ? "; " : "", k_hook_name[k], (unsigned long long)atomic_load(&c_hcall[k]), (unsigned long long)atomic_load(&c_hnosig[k]));
        int shown = 0;
        for (int i = 0; i < CALLERS && shown < 4 && k != ETR_TEXH_CREATE; i++) {   // the callers with calls that signalled nothing
            const uint64_t key = atomic_load(&g_callers[k][i].key), ns = atomic_load(&g_callers[k][i].nosig);
            if (key && ns) { o += snprintf(b + o, sizeof b - (size_t)o, "%s main+%#llx %llu/%llu", shown ? "," : ":", (unsigned long long)(key - 1), (unsigned long long)ns, (unsigned long long)atomic_load(&g_callers[k][i].calls)); shown++; }
        }
        o += snprintf(b + o, sizeof b - (size_t)o, ")");
        if (o > (int)sizeof b - 160) break;
    }
    LOG("[vkn] tex engine functions: %s; callers not tracked %llu", b, (unsigned long long)atomic_load(&c_callers_lost));
    if (g_sig >= 2) {
        o = 0;
        pthread_mutex_lock(&g_tmu);
        for (uint32_t k = 0; k < g_nus && k < 8; k++) {
            char l[40]; if (g_us[k].lr) snprintf(l, sizeof l, "main+%#llx", (unsigned long long)g_us[k].lr); else snprintf(l, sizeof l, "-");
            if (g_us[k].pc) o += snprintf(b + o, sizeof b - (size_t)o, "%smain+%#llx (lr %s) %llu", k ? ", " : "", (unsigned long long)g_us[k].pc, l, (unsigned long long)g_us[k].n);
            else o += snprintf(b + o, sizeof b - (size_t)o, "%shost or another module (lr %s) %llu", k ? ", " : "", l, (unsigned long long)g_us[k].n);
        }
        pthread_mutex_unlock(&g_tmu);
        if (!o) snprintf(b, sizeof b, "none");
        LOG("%s[vkn] texsig: page-watch events %llu (lost %llu), in texture storage %llu (virtual-pool textures %llu), in no texture %llu; textures written %llu: writes covered by a signal already there %llu / arriving later %llu, "
            "UNCOVERED %llu (%llu textures; not judged, list full %llu); by site: %s%s", atomic_load(&c_unc) ? RED : "", (unsigned long long)atomic_load(&c_ev), (unsigned long long)atomic_load(&c_ev_lost),
            (unsigned long long)atomic_load(&c_ev_tex), (unsigned long long)atomic_load(&c_ev_virt), (unsigned long long)atomic_load(&c_ev_notex), (unsigned long long)atomic_load(&c_written),
            (unsigned long long)atomic_load(&c_cov), (unsigned long long)atomic_load(&c_cov_late), (unsigned long long)atomic_load(&c_unc), (unsigned long long)atomic_load(&c_unc_tex), (unsigned long long)atomic_load(&c_pend_lost), b,
            c_us_lost ? " (more sites not listed)" : "");
    }
}

// ---------------------------------------------------------------- install
static int patch(uint64_t off, const uint32_t *repl, unsigned n) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)(g_base + off) & ~(pg - 1), hi = ((uintptr_t)(g_base + off + 4 * n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[vkn] tex hook: mprotect RW errno %d at main+%#llx", errno, (unsigned long long)off); return -1; }
    memcpy(g_base + off, repl, 4 * n);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[vkn] tex hook: cannot restore RX of patched game text");
    __builtin___clear_cache((char *)(g_base + off), (char *)(g_base + off + 4 * n));
    return 0;
}
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
extern int dm_vk_descriptor_indexing __attribute__((weak));
void etr_vkn_tex_install(uint8_t *base, uint64_t size, uint64_t text_end) {
    g_bw = env_int("DM_VK_NATIVE_BUFWRITE", 1) != 0;   // [bufwr 28.11]
    { const int fr = env_int("DM_VK_NATIVE_FLUSHRANGE", 1); g_frange = fr == 0 || fr == 2 ? fr : 1; }   // [3.3 29.11]
    if (g_installed) return;
    const char *e = getenv("DM_VK_NATIVE_TEX"), *es = getenv("DM_VK_NATIVE_TEXSIG");
    g_level = !e || !*e ? 1 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : -1;
    g_sig = !es || !*es || !strcmp(es, "0") ? 0 : !strcmp(es, "2") ? 2 : -1;
    if (g_level < 0 || g_sig < 0) { LOG(RED "[vkn] DM_VK_NATIVE_TEX=%s / DM_VK_NATIVE_TEXSIG=%s: not 0 / 1 and 0 / 2: textures off", e ? e : "", es ? es : ""); g_level = g_sig = 0; return; }
    if (!g_level && !g_sig) { LOG("[vkn] DM_VK_NATIVE_TEX=0: route B textures off"); return; }
    g_base = base; g_text_end = text_end;
    if (!base || size < 0x80d0000 || text_end < 0x33c9ba4 + 16) { LOG(RED "[vkn] tex: main image too small: not this build, textures off"); g_level = g_sig = 0; return; }
    for (int k = 0; k < ETR_TEXH_N; k++)
        if (memcmp(base + k_hook_at[k], k_hook_words[k], 16)) {
            const uint32_t *w = (const uint32_t *)(base + k_hook_at[k]);
            LOG(RED "[vkn] tex: main+%#x (%s) = %08x %08x %08x %08x: not the expected build, nothing patched, textures off", k_hook_at[k], k_hook_name[k], w[0], w[1], w[2], w[3]);
            g_level = g_sig = 0; return;
        }
    const vkn_dev *d = vkn_device();
    if (!d) { LOG(RED "[vkn] tex: no Vulkan device yet: textures off"); g_level = g_sig = 0; return; }
    uint64_t heap = 0; for (uint32_t i = 0; i < d->mem.memoryHeapCount; i++) if ((d->mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && d->mem.memoryHeaps[i].size > heap) heap = d->mem.memoryHeaps[i].size;
    uint64_t cap = heap / 32; if (cap > (256ull << 20)) cap = 256ull << 20;
    // [2.1] DM_VK_NATIVE=1: our images are THE images (the old path translates nothing). [2.12 26.11] all of the device-local heap (was half:
    // C4/1 left 2 723 images = 295 MB lazy over a 5 688 MB cap with 5 982 MB wanted; the old path binds every image it makes, no cap)
    if (etr_vkn_mode() == VKN_NATIVE) cap = heap;
    const int mb = env_int("DM_VK_NATIVE_TEXMEM_MB", -1); if (mb >= 0) cap = (uint64_t)mb << 20;
    g_heap_max = (uint32_t)env_int("DM_VK_NATIVE_HEAP_MAX", 65536);
    vkn_heap_cfg cfg = {.mem_cap = g_level ? cap : 0, .chunk_mb = 32, .uab = &dm_vk_descriptor_indexing && dm_vk_descriptor_indexing > 0, .max_samplers = 0, .placeholder_clear = 1};
    if (vkn_heap_init(&cfg)) { g_level = g_sig = 0; return; }
    if (g_level) etr_vkn_texfill_install();   // [2.12] (DM_VK_NATIVE=1 only; before the wrappers below decide on GetViewOffset)
    if (etr_vkn_texfill_level() > 0)
        LOG("[vkn] texfill (3.3): DM_VK_NATIVE_FLUSHRANGE=%d (%s); census: never-written textures (storage all zero) apart from the red fallback; fill marks merged by layer runs, a full list collapses to whole textures; census line \"[vkn] texfill signals:\"",
            g_frange, g_frange == 0 ? "as before: a TexFlushOnly pointer outside the storage fills the whole texture" : g_frange == 2 ? "check: the range derived and compared with the changed subresources, the whole texture filled"
                      : "TexFlushOnly fills the written range, a physical pointer through our page map");
    if (g_level) etr_vkn_rtalias_install(etr_vkn_mode() == VKN_NATIVE);   // [3.1 29.11] DM_VK_NATIVE_RTALIAS (1 at =1, 0 at =2)
    if (g_level) etr_vkn_alias_install(etr_vkn_mode() == VKN_NATIVE);   // [С4/1 fast30] DM_VK_NATIVE_ALIAS (1 at =1, census only at =2)
    g_tr = calloc(TR_N, sizeof *g_tr);
    if (!g_tr) { LOG(RED "[vkn] tex: no memory for the texture table: textures off"); g_level = g_sig = 0; return; }
    // the alongside wrappers (resolved later by the game's NVN loader)
    int bad = etr_vkn_alongside("nvnTextureInitialize", (void *)w_tinit, (void **)&o_tinit) | etr_vkn_alongside("nvnTextureFinalize", (void *)w_tfini, (void **)&o_tfini) |
              etr_vkn_alongside("nvnTexturePoolInitialize", (void *)w_tpinit, (void **)&o_tpinit) | etr_vkn_alongside("nvnTexturePoolRegisterTexture", (void *)w_treg, (void **)&o_treg) |
              etr_vkn_alongside("nvnTextureWriteTexels", (void *)w_wtex, (void **)&o_wtex) | etr_vkn_alongside("nvnTextureFlushTexels", (void *)w_ftex, (void **)&o_ftex) |
              etr_vkn_alongside("nvnMemoryPoolFlushMappedRange", (void *)w_frange, (void **)&o_frange) | etr_vkn_alongside("nvnMemoryPoolMapVirtual", (void *)w_mapv, (void **)&o_mapv) |
              etr_vkn_alongside("nvnEventSignal", (void *)w_evsig, (void **)&o_evsig);
    if (etr_vkn_texfill_level() > 0) bad |= etr_vkn_alongside("nvnTextureGetViewOffset", (void *)w_gvo, (void **)&o_gvo);   // [2.12] the fill marks
    if (bad) LOG(RED "[vkn] tex: an NVN entry wrapper could not be registered (its signals are not counted)");
    // the engine functions: trampolines (4 words + jump to +16), then the entries
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) { LOG(RED "[vkn] tex: no page for the trampolines: engine functions not hooked"); goto thread; }
    for (int k = 0; k < ETR_TEXH_N; k++) {
        uint32_t *w = t + 8 * k; const uint64_t cont = (uint64_t)(uintptr_t)(base + k_hook_at[k] + 16);
        memcpy(w, k_hook_words[k], 16); w[4] = 0x58000050; w[5] = 0xd61f0200; w[6] = (uint32_t)cont; w[7] = (uint32_t)(cont >> 32);   // ldr x16, #8; br x16; .quad
    }
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG(RED "[vkn] tex: trampoline mprotect errno %d: engine functions not hooked", errno); goto thread; }
    __builtin___clear_cache((char *)t, (char *)(t + 8 * ETR_TEXH_N));
    for (int k = 0; k < ETR_TEXH_N; k++) {
#if defined(__aarch64__) && defined(__ELF__)
        if (!g_orig[k]) g_orig[k] = (etr_texh_fn)(void *)(t + 8 * k);
#endif
        void *stub = etr_vkn_direct_hook ? etr_vkn_direct_hook((void *)k_hook_fn[k]) : etr_vkn_stack_stub((void *)k_hook_fn[k]);   // [1.1b] the hook itself at DIRECT=1
        if (!stub) { LOG(RED "[vkn] tex: no host-stack stub for %s: not hooked", k_hook_name[k]); continue; }
        const uint64_t sc = (uint64_t)(uintptr_t)stub;
        const uint32_t ent[4] = {0x58000050, 0xd61f0200, (uint32_t)sc, (uint32_t)(sc >> 32)};
        if (patch(k_hook_at[k], ent, 4)) continue;
    }
thread:
    if (g_sig >= 2) { if (&nvn_dirty_fault_tap) nvn_dirty_fault_tap = etr_vkn_texsig_fault_tap; else LOG(RED "[vkn] texsig: no fault tap in nvn_dirty: uncovered writes without their writer"); }
    if (g_sig >= 2 && !nvn_dirty_event_read) LOG(RED "[vkn] texsig: no page-watch event ring: DM_VK_NATIVE_TEXSIG=2 counts signals only");
    { pthread_t th_; if (!pthread_create(&th_, NULL, tex_thread, NULL)) pthread_detach(th_); }
    g_installed = 1;
    LOG("[vkn] textures: DM_VK_NATIVE_TEX=%d DM_VK_NATIVE_TEXSIG=%d: hooks %s %s %s %s %s (main+%#x/%#x/%#x/%#x/%#x), image memory cap %.0f MB (device-local heap %.0f MB; DM_VK_NATIVE_TEXMEM_MB), heap max %u",
        g_level, g_sig, k_hook_name[0], k_hook_name[1], k_hook_name[2], k_hook_name[3], k_hook_name[4], k_hook_at[0], k_hook_at[1], k_hook_at[2], k_hook_at[3], k_hook_at[4],
        cfg.mem_cap / 1048576.0, heap / 1048576.0, g_heap_max);
}
// [3.3 26.11] the warm-up (hle_etr_vkn_warm.c): the VkFormat a 2D render target of NVN format nvn renders in on this device - image_desc's
// choice for a colour target (COMPRESSIBLE, no IMAGE flag) or a depth / stencil one, kept in step with it; VK_FORMAT_UNDEFINED = no
// attachment of that format here. The replay builds its render passes from it; a pass of other formats is not listed.
VkFormat etr_vkn_tex_target_format(int nvn) {
    VkFormat f = nvn_vk_format(nvn);
    if (f == VK_FORMAT_UNDEFINED) return f;
    const int depth = vkn_fmt_is_depth(f) != 0;
    const VkImageUsageFlags att = depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | att;
    if (vkn_fmt_image_ok(f, VK_IMAGE_TYPE_2D, u, 0)) return f;
    int cls; const VkFormat s = substitute(f, &cls);
    if (s != VK_FORMAT_UNDEFINED && vkn_fmt_image_ok(s, VK_IMAGE_TYPE_2D, u, 0)) return s;
    return VK_FORMAT_UNDEFINED;   // (image_desc drops a colour attachment usage then, or makes no image: no target of this format)
}
#endif
