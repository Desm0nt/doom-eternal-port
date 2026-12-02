// [ETERNAL route B, 5.9 2.12] Triangles a pixel: the census of the level-of-detail (LOD) geometry the frame draws, and a far-only LOD bias
// for the owner's side-by-side frames (docs/NATIVE_ROADMAP_2026-11-27.md row 5.9, work/lod-study/NOTES.md). hle_etr_vkn_tpp.c.
//
// The census (DM_VK_NATIVE_TPP=1, off by default: a diagnostic; =2 + a longer top list): every 10 s one walk of the LOD job's last block
// (hle_etr_vkn_lod.c notes it; only when the job ran since the previous walk) - for every visible entity: its level (the engine's byte), the
// triangles of its surfaces at that level (the geometry pieces' index counts, pre-pass table and shading table apart), its screen size from
// its bounds (the circumscribed sphere through the game's fov on the 1280x720 scene: an UPPER bound of its pixels), pixels a triangle, and the
// replica of the job's level choice (distance to the bounds x thresholds x k, the nearest existing level) - with the game's inputs, with
// the Switch dock's (r_lodScale 1.0, r_lodModeWidth 1920, the same fov) and with the bias +1 / +2. Lines "[vkn] tpp [5.9]": inputs and the
// replica's agreement; triangles by pixels a triangle, by level; what the bias would take; the models that eat triangles small on screen.
// The draw side: the walk also maps the pieces' index addresses to their level; hle_etr_vkn_prebig.c (DM_VK_NATIVE_PREBIG_COUNT=1) asks it
// for every sampled pre-pass draw whose screen size it measured (the "[vkn] prebig [5.9 tris/px]" line: measured pixels a triangle by level).
//
// The bias (DM_VK_NATIVE_LODBIAS=1 / 2, default 0): in both LOD jobs (0x33223f0, 0x3322e10) the threshold of level j+N is read where the
// threshold of level j lies (a NOP over "fmul s1, s8, s2" keeps T1 for level 2; "ldp s1, s2, [x8, #0x1c]" reads #0x18 (+1) / #0x14 (+2)).
// So an entity past its first threshold (already a far / small one) goes N levels coarser (to the nearest existing one); an entity before
// it keeps level 0. Nothing is dropped (level 5 needs an empty mask). Patched once at install; checked against the expected words.
#pragma once
#include <stdint.h>

enum { ETR_TPP_PC = 7,       // pixels a triangle: < 0.25, < 1, < 4, < 16, < 64, >= 64, near (the camera inside the sphere)
       ETR_TPP_NEAR = 6,
       ETR_TPP_LV = 6 };     // levels 0..4, 5 = unknown (the draw side)

// ---- pure (host-tested) ----
// The job's choice: the level its thresholds t[0..3] (x k) say for the distance d, shifted by bias (0..2) the way the patched code reads them.
int etr_vkn_tpp_want(const float t[4], float k, float d, int bias);
// The nearest existing level of mask to want (ties to the finer one); 5 = none (the job drops the entity).
int etr_vkn_tpp_pick(unsigned mask, int want);
int etr_vkn_tpp_pcls(double px_per_tri, int near);
// Distance from point c to the box b (min xyz, max xyz) as the job computes it.
float etr_vkn_tpp_box_dist(const float b[6], const float c[3]);
// Pixels of a sphere (centre distance D, radius r) through focal length f (pixels), cut to the screen; *near = the camera inside.
double etr_vkn_tpp_sphere_px(double D, double r, double f, double screen, int *near);

typedef struct {
    uint64_t param;              // the LOD job block (etr_vkn_lod_param(0))
    const uint8_t *pooltab;      // the game's pool table (main + 0x78e4518: 8 bytes a pool, pool + 8 = its memory), NULL = no draw map
    int mode_width;              // r_lodModeWidth (0 = not read)
    float lod_scale;             // r_lodScale
    float g_fov;                 // g_fov (for the line only)
    int bias;                    // the active DM_VK_NATIVE_LODBIAS
    int w, h;                    // the scene (1280 x 720)
    float pxt;                   // "small on screen": pixels a triangle below this
    int detail;                  // 2: top 16 instead of 8
} etr_vkn_tpp_in;
typedef struct {
    uint32_t ents, multi, bad, nogeo, near;           // visible entities, with > 1 level, bad index, without geometry at their level, camera inside
    uint32_t agree, agree_n, sw_heavier, sw_lighter;  // replica = engine level (multi-level), compared; engine finer / coarser than the Switch-dock replica
    double tri_pre, tri_sh, px;                       // triangles of the pre-pass table / of the shading table at the engine's level; sum of the upper-bound pixels
    double pc_tri[ETR_TPP_PC], pc_ent[ETR_TPP_PC];    // pre-pass triangles / entities by pixels a triangle
    double lv_tri[5], lv_ent[5], lv_sh[5];            // by the engine's level
    double small_tri, small_sh;                        // triangles on entities below pxt pixels a triangle
    double b_pre[3], b_sh[3]; uint32_t b_ent[3], b_empty[3];   // bias 0 / 1 / 2 against the unbiased replica: triangles, entities moved, moved to a level without geometry
    uint32_t mapped, map_full;                         // draw-map pieces (index address -> level), not stored (table full)
    float fov, k, k_sw;                                // the view's fov (deg), the job's k, the Switch dock's k
    uint32_t models;                                   // distinct models among the small ones
} etr_vkn_tpp_res;
// One walk: fills r and up to 4 lines into out[0..3] (cap each). Returns the visible count, -1 = no world / block.
int etr_vkn_tpp_scan(const etr_vkn_tpp_in *in, etr_vkn_tpp_res *r, char out[4][2048]);

// ---- the game ----
int etr_vkn_tpp_install(uint8_t *base, uint64_t size);   // hle_etr_vkn.c after etr_vkn_lod_install: DM_VK_NATIVE_TPP, DM_VK_NATIVE_LODBIAS
void etr_vkn_tpp_census(void);                           // the 10 s census thread
int etr_vkn_tpp_bias(void);                              // the active bias (0 = none)
// The draw side: the level of the piece drawn with this index address and count at the last walk, -1 = not known.
int etr_vkn_tpp_level_of(uint64_t ib, uint32_t count);

// ---- host-test doors ----
int etr_vkn_tpp_patch_words(uint32_t *a_fmul, uint32_t *a_ldp, int bias);   // the words written over the two sites (0 = bias not 1 / 2)
