// [ETERNAL route B 5.3b 30.11] The G-buffer census of OPAQUE against the tile budget (docs/NATIVE_ROADMAP_2026-11-27.md, stage 5, row 5.3b;
// the full study: docs/STAGE5_3B_HANDOFF.md).
// What the G-buffer holds (the live pack's SPIR-V + the rtdump bindings of f37b-r14): location 0 #270 B10G11R11F albedo (alpha none),
// 1 #1cd R16G16F object motion vectors (written only by the 221 programs of moving / skinned objects; drawvelocity 9f136549 fills the rest
// in place, TAA 878e6df8 reads it), 2 #21f R16G16F octahedral normal, 3 #da R8G8B8A8 sqrt(specular RGB) + signed sqrt(roughness),
// 4 #12b B10G11R11F indirect light + emissive; + D24S8 = 5 x 32 = 160 colour bits a pixel. The light 4d47d50a reads 0, 2, 3, 4 + depth.
// Arm's GPU table (2024): a 16x16 tile holds 128 colour bits a pixel on Mali-G71 only, 256 on every later Mali (G31 / G51 / G52 / G57 /
// G72 ... G720): the 160-bit G-buffer is inside the budget on every Mali a player can run route B on; PowerVR (IMG): 128 on low-end, 256 on
// high-end. Adreno: the driver sizes its bins (no fixed budget; Turnip renders sysmem).
// This file counts, per OPAQUE draw (the engine's context 7 and the chunk recorders of its shading split): the colour bits of the open
// pass (the widest pass named with its formats), the draws whose fragment stage writes location 1 (the motion vector writers: the size
// of route R1 of the handoff - moving the vector target out of the G-buffer pass costs drawing these again), direct-draw indices.
// DM_VK_NATIVE_GBUF: 1 (default) = count, the line "[vkn] gbuf [5.3b]" every 10 s while OPAQUE draws; 0 = nothing. Reserved for the
// packing / route R1 of the handoff: 2 = the GPU compare, 3.. = the routes (not built).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../gfx/vkn/vkn_rpass.h"
#ifdef __cplusplus
extern "C" {
#endif

void etr_vkn_gbuf_install(void);   // reads DM_VK_NATIVE_GBUF once (later calls do nothing)
int etr_vkn_gbuf_on(void);
// Colour bits a pixel of a pass (the sum of its colour attachments' texel bits; unknown formats count 0), depth / stencil not counted
// (Mali and PowerVR keep them apart from the colour budget).
uint32_t etr_vkn_gbuf_pass_bits(const vkn_rp_info *pi);
// The colour bits a pixel a 16x16 tile (Mali) / the on-chip store (PowerVR) holds for a GPU family (VKN_FAM_*) and its device name;
// 0 = no fixed budget (Adreno and others). *exact = 1 when the name settles it, 0 when it is the class's assumption.
uint32_t etr_vkn_gbuf_budget(int family, const char *name, int *exact);
// A draw of recorder ctx (0..12; the chunk recorders of P3 13.. count as their pass) into the open pass pi; out_mask = its fragment
// module's colour output locations (etr_vkn_fsout_mask; 0 = no fragment stage); count = direct indices / vertices (0 for indirect).
void etr_vkn_gbuf_note(int ctx, const vkn_rp_info *pi, uint32_t out_mask, int indirect, uint32_t count);
void etr_vkn_gbuf_census(void);    // the 10 s line (hle_etr_vkn_draw.c's census)
// Host tests: the switch after the install, counters cleared; the family / device name the census uses (NULL = the policy's).
void etr_vkn_gbuf_test_set(int on, int family, const char *name);
uint64_t etr_vkn_gbuf_stat(const char *n);   // "draws", "vel", "nofs", "ind", "idx", "vel_idx", "bits"

#ifdef __cplusplus
}
#endif
