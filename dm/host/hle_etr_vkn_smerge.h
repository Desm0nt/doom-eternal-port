// [ETERNAL route B, 5.4а 30.11] Census for "merging the level's static geometry" (docs/NATIVE_ROADMAP_2026-11-27.md row 5.4а,
// work/staticmerge-study/NOTES.md): how many draws of a frame are the same mesh under the same program (instancing), how many surfaces keep
// their constant blocks and contents from one census to the next (static), how many of those belong to entities with one level of detail
// (bakeable at load). Read-only: no draw changes. hle_etr_vkn_smerge.c.
#pragma once
#include <stdint.h>

typedef struct {
    uint32_t surfs, pieces, progs, meshes;      // surfaces with a record in this table, their draws (pieces), distinct programs (+ vertex format), meshes
    uint32_t groups, in_groups, cut, cut_win;   // same program + mesh: groups of 2+, draws in them, draws instancing would cut, of them in groups
                                                // whose blocks fit one 64 KB window (the merged modules' delta rule)
    uint32_t cut_small, ident;                  // cut draws of meshes under 256 indices; draws equal to another in program, mesh AND blocks
    uint32_t top_n[4], top_pieces[4], top_idx[4];   // the four biggest groups: surfaces, pieces a surface, indices a piece
} etr_vkn_sm_pass;
typedef struct {
    uint32_t ents, ents_one, ents_bad, surfs, pieces, queries, nogeo, skipped;   // visible entities (one level of detail; bad index), surfaces, draws, with an occlusion slot, no geometry
    etr_vkn_sm_pass p[2];                       // 0 = the pre-pass table (world+0x24b0), 1 = the shading table (world+0x2498)
    uint32_t prev, same_addr, same_content, same_mesh, content_read;   // against the previous census: surfaces found there, same pre-pass block, same 128 bytes, same mesh
    uint32_t bake_surfs, bake_pieces, bake_cut, bake_query;   // one-level entities, block and content unchanged: surfaces, draws, draws a bake into one draw a program could
                                                              // cut (upper bound), of them with their own occlusion slot
} etr_vkn_sm_res;

int etr_vkn_smerge_install(void);              // hle_etr_vkn.c: DM_VK_NATIVE_STATICCENSUS (0 default = off; 1 the line every 10 s; 2 + the biggest groups)
void etr_vkn_smerge_census(void);              // "[vkn] smerge [5.4а]" every 10 s (needs the LOD census slot: DM_VK_NATIVE_LODCENSUS != 0)
// host tests: one census of a LOD job parameter block (layout: hle_etr_vkn_lod.c header and hle_etr_vkn_smerge.c), against the previous
// call's snapshot; returns the surfaces counted (-1: no world)
int etr_vkn_smerge_scan(uint64_t param, etr_vkn_sm_res *r, char *out, unsigned cap, int detail);
void etr_vkn_smerge_reset(void);               // forget the previous snapshot
