// [ETERNAL route B] Package 2.12: texture fill (hle_etr_vkn_texfill.c; docs/NATIVE_PLAN_2026-11-25.md 3.6, row 2.12). At DM_VK_NATIVE=1 our
// VkImage of an NVN texture (hle_etr_vkn_tex.c, package 1.5) IS the texture; the engine writes texels into the texture's STORAGE in its pool
// (the Switch GPU samples that storage). This module copies the storage into the image when the engine signals a write; the signals are
// found and decoded by hle_etr_vkn_tex.c (they need its records and its engine-function frames) and handed here as "fill these
// subresources of this texture".
#ifndef DM_HLE_ETR_VKN_TEXFILL_H
#define DM_HLE_ETR_VKN_TEXFILL_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/nvn/nvn_tex.h"
#include "../gfx/vkn/vkn_heap.h"

// What hle_etr_vkn_tex.c knows of a texture (a copy of its record, taken under its lock).
enum { ETR_TF_SUB_NONE, ETR_TF_SUB_BC, ETR_TF_SUB_ASTC, ETR_TF_SUB_RGB, ETR_TF_SUB_DEPTH, ETR_TF_SUB_USAGE };   // = hle_etr_vkn_tex.c SUB_*
typedef struct etr_tf_tex {
    const void *obj; uint64_t serial;
    vkn_img *img;                 // our image (NULL = none); its format is vf
    nvn_texdesc d;                // the engine's description (format, target, size, levels, flags: LINEAR, stride)
    const uint8_t *mem; uint64_t size;   // the storage (host pointer into the pool / the virtual range) and its bytes
    const void *pool;             // the NVNmemoryPool of the storage (DM_VK_NATIVE_TEXFILL_SRC=1: our pool's VkBuffer)
    VkFormat vf; uint8_t sub;     // our image's format, the substitute class (ETR_TF_SUB_*)
    int8_t ptype;                 // the engine's pool type of the storage (7 = virtual)
} etr_tf_tex;

// The signal a fill comes from (the census counts by it).
// [2.12b 26.11] ETR_TF_CENSUS: the census fallback (hle_etr_vkn_tex.c never_filled: a sampled texture no signal reached is filled whole
// from its storage, DM_VK_NATIVE_TEXFILL_FALLBACK).
enum { ETR_TF_WRITE, ETR_TF_FLUSH, ETR_TF_UPLOAD, ETR_TF_UPLOAD2, ETR_TF_STREAM, ETR_TF_FLUSHONLY, ETR_TF_RANGE, ETR_TF_OTHER, ETR_TF_CENSUS, ETR_TF_KINDS };
const char *etr_vkn_texfill_kind_name(int kind);

// DM_VK_NATIVE_TEXFILL as decided at install: 0 off, 1 fill (default at DM_VK_NATIVE=1), 2 fill + verify. 0 before the install / at =0 / =2.
int etr_vkn_texfill_level(void);
// hle_etr_vkn_tex.c etr_vkn_tex_install at DM_VK_NATIVE=1: the switches (Vulkan objects come at the first fill).
void etr_vkn_texfill_install(void);
// Fill level `level`, layers [layer0, layer0 + nlayers) of t (3D: the whole level) from its storage: the bytes are read NOW (a snapshot in
// staging memory, or the pool's own buffer with DM_VK_NATIVE_TEXFILL_SRC=1), the copy goes into the frame prologue (vkn_mtf_prologue: before
// every command buffer submitted after this call). Returns the subresources queued (0 = none: skipped or failed, counted by reason).
int etr_vkn_texfill(const etr_tf_tex *t, int kind, unsigned level, unsigned layer0, unsigned nlayers);
// [3.2 29.11] DM_VK_NATIVE_FILL_GPU >= 1: slices [z0, z0 + nz) of level `level` of a 3D texture only (WriteTexels names them); at =0, or
// for a texture that is not 3D, = etr_vkn_texfill(t, kind, level, z0, nz).
int etr_vkn_texfill_z(const etr_tf_tex *t, int kind, unsigned level, unsigned z0, unsigned nz);
// [3.2] host tests: {3D slice parts, slices, their bytes, rows padded to 4 bytes, =2 equal, =2 MISMATCH, WriteTexels naming slices, CPU route fills}
void etr_vkn_texfill_fg_stats(uint64_t out[8]);
// The subresources of t whose storage overlaps bytes [off, off + n) of the storage (a FlushMappedRange over it).
int etr_vkn_texfill_range(const etr_tf_tex *t, int kind, uint64_t off, uint64_t n);
// Staging memory of finished fills back; verify (=2) comparisons of finished read-backs. Census and fills call it; tests too.
void etr_vkn_texfill_reap(void);
// [3.4 29.11] DM_VK_NATIVE_FILL_BATCH: the fills between begin and end (one signal's subresources of ONE texture, inside its fill stripe)
// go into one prologue record; scopes nest (the outermost end records). end returns the fills that a record refused (the calls inside
// counted them as queued): a caller that marks subresources as filled marks none when it is not 0.
void etr_vkn_texfill_batch_begin(void);
int etr_vkn_texfill_batch_end(void);
// [3.4] the whole handling of one signal's fill in hle_etr_vkn_tex.c (fill stripe, texture record, the fills) took vkn_now_ns() - t0
void etr_vkn_texfill_sig_time(int kind, uint64_t t0);
// [3.4] host tests: {batches, their subresources, prologue records, =2 equal, =2 MISMATCH, refused, early "again", early "single" | "another image" << 32}
void etr_vkn_texfill_bt_stats(uint64_t out[8]);
// The 10 s census line (hle_etr_vkn_tex.c etr_vkn_tex_census): fills by signal, bytes, routes, skips; `never` = the never-filled report of
// hle_etr_vkn_tex.c (count + first textures), printed red when nonzero.
void etr_vkn_texfill_census(uint64_t never, const char *never_list);

// [2.12b 26.11] the sites of a "geometry" skip: level / layer outside the image, a LINEAR texture asked for level > 0 / layer > 0 / a 3D
// level, a LINEAR stride or span outside the storage, block-linear geometry not matching the image, the level starting beyond the
// storage, the CPU route's de-swizzle refusing it. (Phone run С4/1 fast27: all 5338 were LEVEL, from TexFlushOnly - see hle_etr_vkn_tex.c.)
enum { ETR_TF_GEOM_LEVEL, ETR_TF_GEOM_LAYER, ETR_TF_GEOM_LINSUB, ETR_TF_GEOM_LINSPAN, ETR_TF_GEOM_BL, ETR_TF_GEOM_BEYOND, ETR_TF_GEOM_CPU, ETR_TF_GEOM_N };
typedef struct etr_tf_stats {
    uint64_t fills[ETR_TF_KINDS], subres, bytes;            // subresources queued by signal; total; bytes copied into images
    uint64_t gpu, gpu_bytes, cpu, cpu_bytes, linear, decoded, expanded, src_pool;   // routes: GPU / CPU deswizzle, LINEAR copy, BC decode, RGB expand; source = pool buffer
    uint64_t skip_noimg, skip_lazy, skip_fmt, skip_ms, skip_geom, skip_mem, skip_rec;   // no image, lazy, format (depth, ASTC substitute, unknown), multisample, geometry, staging memory, recording
    uint64_t geom[ETR_TF_GEOM_N];                           // [2.12b] skip_geom by site (ETR_TF_GEOM_*)
    uint64_t astc_fills, astc_zero, astc_empty;             // [2.12b] ASTC subresources filled; all-zero 16-byte pieces replaced (DM_VK_NATIVE_TEXFILL_ASTC0,
                                                            // GOB padding included); subresources whose storage was all zero
    uint64_t verify_ok, verify_bad, verify_pending, staging_live, staging_peak, over_cap;
} etr_tf_stats;
void etr_vkn_texfill_stats(etr_tf_stats *s);
// [2.12b] DM_VK_NATIVE_TEXFILL_FALLBACK as decided at install: 1 (default) the census fills every never-filled sampled texture whole from
// its storage (hle_etr_vkn_tex.c never_filled), 0 = only report it.
int etr_vkn_texfill_fallback(void);
// [2.12b] every all-zero 16-byte ASTC block in b -> the void extent of transparent black (vkn_astc_sanitize; KB "Mali black squares": an
// all-zero ASTC block decodes to the error colour, magenta). Returns the blocks replaced.
unsigned etr_vkn_texfill_astc0(uint8_t *b, uint64_t n);
// Host tests: forget the Vulkan objects (after vkn_mtf_fini / before the device goes).
void etr_vkn_texfill_reset(void);
#endif
