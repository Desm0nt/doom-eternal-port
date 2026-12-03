// [ETERNAL route B 4.3 27.11] BC textures on a device that cannot sample BC (hle_etr_vkn_bc.c; docs/NATIVE_PLAN_2026-11-25.md §8 row 4.3,
// §3.6 "[4.3 27.11]"). Before 4.3 route B looked only at the device's format properties: a modelled class without BC (DM_GFX_SIM_GPU=mali /
// powervr / xclipse hides textureCompressionBC, 4.1) still got native BC images on the Mi 14, and where BC really was missing every BC
// texture was decoded on the CPU into RGBA8 at each fill (2.12). Now, at DM_VK_NATIVE=1:
//   creation  (hle_etr_vkn_tex.c image_desc) a BC format counts as missing when the model hides BC (or DM_GFX_SIM_GPU has the old token
//             `nobc`), else by its format properties as before (a real driver without the textureCompressionBC feature may still sample
//             some BC formats - stock Xclipse BC1-3 - and its properties are the authority, Vulkan spec). A missing BC texture asks the DOS2
//             core's GPU BC route (dm/gfx/vkn/vkn_bcgpu.c, now built here; decoder and encoder self-tested on the device at the first BC
//             texture) for its image format, in this order:
//               2. ASTC 4x4 (GPU decode + GPU ASTC 4x4 encode, KB TEX-18): BC1 / BC1A / BC2 / BC3 / BC7, 2D / array / cube, not storage,
//                  not a VT-cache shape; DM_GFX_BC_ASTC auto (on, except on a Qualcomm GPU - where this path only runs under a model:
//                  =1 forces it there), 1 force, 0 off;
//               3. RGBA8 by the GPU decoder (the same formats when route 2 is off or kept RGBA8 by its rules);
//               4. the CPU decode of 2.12 (BC4 / BC5 SNORM, 3D, multisampled, a format whose decoder failed its self-test,
//                  DM_GFX_BC_DECODE=cpu, DM_VK_NATIVE_BCGPU=0, DM_GFX_BC_ASTC_BC45=0 / _BC6H=0 for those classes).
//             [bcx 3.12] BC4 / BC5 UNORM and BC6H too (vkn_bcgpu.h): route 2 = BC4 -> ASTC 4x4 L, BC5 -> ASTC 4x4 LA (the views get the
//             swizzle back to (R, 0, 0, 1) / (R, G, 0, 1): hle_etr_vkn_tex.c view_of), unsigned BC6H -> ASTC 4x4 HDR (only with
//             VK_EXT_texture_compression_astc_hdr enabled); route 3 = R8 / RG8 / RGBA16F by the GPU decoder (signed BC6H; a kind off, kept
//             by shape, or switched to 2); the census line adds "by class" (ASTC images and MB, what uncompressed would take).
//             The setup ASTC pack (vkn_astc, DOS2's "1.") is NOT used: its key is a CRC of the texture's storage at creation, and Eternal's
//             textures are created empty and streamed later (2.12): no bytes to key at creation, and no pack tool for Eternal's resources.
//   fill      (hle_etr_vkn_texfill.c fill_one) a BC subresource of an ASTC 4x4 image, or of an RGBA8 image whose format has a GPU decoder,
//             goes as one GPU job: the CPU de-swizzles the BC blocks into tight rows (the storage snapshot), the job stages them, the frame
//             prologue records "image -> TRANSFER_DST, decode (+ encode) batches, copies, -> its resting layout"; the job is freed when the
//             GPU finished that submission. Anything else returns to the CPU route. An ASTC image has no CPU route: a refused job (no
//             staging / no encoder) is counted and the subresource stays as it was (red line, first 8).
//   =2 verify (DM_VK_NATIVE_TEXFILL=2) does not read GPU BC fills back: the decoder (2048 known-answer blocks per format) and the encoder
//             (285 blocks against the host's MSE bound) prove themselves on the device at start; their verdicts are in the census line.
// One census line "[vkn] bc (4.3):" every 10 s when something moved: BC textures native / by route, why not a GPU route, why kept RGBA8,
// self-test verdicts, fills by route and MB, refusals, jobs in flight.
#ifndef DM_HLE_ETR_VKN_BC_H
#define DM_HLE_ETR_VKN_BC_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/nvn/nvn_tex.h"
#include "hle_etr_vkn_texfill.h"
#ifdef __cplusplus
extern "C" {
#endif

// 1 = BC format f must not be used as such by our images (the model hides BC); counts every BC texture asked about. Not a BC format: 0.
int etr_vkn_bc_hidden(VkFormat f) __attribute__((weak));
// The image format of a BC texture the device cannot sample (d: the engine's description, layers incl. cube faces, storage = it has the
// IMAGE flag): the GPU routes' (ASTC 4x4 / RGBA8), else cpu_fmt (the CPU decode's substitute). *route (non-NULL): ETR_BC_*. May run the
// device self-tests (first BC texture: one submission and a wait on this thread).
enum { ETR_BC_CPU = 0, ETR_BC_ASTC = 1, ETR_BC_RGBA8 = 2 };
VkFormat etr_vkn_bc_pick(const nvn_texdesc *d, uint32_t layers, int storage, VkFormat cpu_fmt, int *route) __attribute__((weak));
// One BC subresource of t (sub = ETR_TF_SUB_BC; the caller checked the image, its level / layer and put it into its resting layout):
// 1 = queued as a GPU job (*bytes: what it writes into the image), 0 = refused (counted), -1 = not a GPU route (the CPU decodes).
int etr_vkn_bc_fill(const etr_tf_tex *t, unsigned level, unsigned layer, uint64_t *bytes) __attribute__((weak));
void etr_vkn_bc_reap(void) __attribute__((weak));     // jobs of finished submissions freed (fills and the census call it)
void etr_vkn_bc_census(void) __attribute__((weak));   // the 10 s census (hle_etr_vkn.c)

typedef struct etr_bc_stats {
    uint64_t asked, hidden;                     // BC textures seen at creation; of them hidden by the model
    uint64_t picked[3];                         // substituted BC textures by ETR_BC_*
    uint64_t fills[3], fill_bytes[3];           // subresources filled: GPU ASTC / GPU RGBA8 (fills[ETR_BC_CPU] = sent back to the CPU route)
    uint64_t refused_job, refused_stage, refused_rec, refused_geom;   // ASTC / GPU fills refused: no job (no pipeline / encoder), staging, recording, geometry
    uint64_t pending, done;                     // jobs in flight / freed
    uint64_t cache_hits, cache_hit_bytes, cache_keyed, cache_put, cache_lost;   // [acache 3.12] ASTC fills from the cache / keyed / sent to it / no read-back
} etr_bc_stats;
void etr_vkn_bc_stats(etr_bc_stats *s) __attribute__((weak));
void etr_vkn_bc_test_reset(void) __attribute__((weak));   // host tests: counters, the cached switches (the jobs must be reaped first)

#ifdef __cplusplus
}
#endif
#endif
