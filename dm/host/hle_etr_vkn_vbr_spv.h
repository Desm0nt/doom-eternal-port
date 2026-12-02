// [ETERNAL route B 5.20 V1 2.12] The visibility buffer's RESOLVE module (docs/NATIVE_ROADMAP_2026-11-27.md step 5.20, work/v1-brief.md):
// one fragment module made automatically from a program's MERGED vertex and fragment modules (package 3.6б / 5.15 / 5.15в / 5.15д:
// everything a draw reads is in its record - push constants, delta blocks by device address, bindless texture handles, the vertex
// streams by device address, so a vertex stage can run anywhere) and a fixed glue (hle_etr_vkn_vbr_glue.frag). Per pixel:
//   1. glue A: the id the pre-pass wrote (the R32UI image at our set's binding 1: the bracket's stamp << 17 | triangle) -> its occlusion
//      slot (the stamp map) -> the frame's table (push constants: its device address, the bucket) -> this draw's entry (bucket, index count, firstIndex, index size, index buffer
//      address, its record) -> the triangle's 3 indices; no id / another bucket / no entry: the fragment is killed;
//   2. the program's VERTEX STAGE three times as a function (its inputs: the record vectors and VertexIndex as Private variables, its
//      outputs read back: gl_Position and the varyings by location);
//   3. glue B: perspective-correct barycentrics of the pixel from the three clip-space positions (the homogeneous form - no division by a
//      vertex's w, right for vertices behind the eye too) and their EXACT derivatives in x and y; the varyings interpolated with their
//      derivatives; gl_FragCoord.z / .w as the rasterizer gives them; gl_FragDepth = z pushed by a small margin TOWARDS the eye: the
//      resolve's depth test (GEQUAL for reverse depth) keeps only a triangle that IS the visible surface (a stale id under a pre-pass draw
//      that wrote none is behind it: rejected);
//   4. the program's FRAGMENT STAGE as a function: its varying inputs are Private variables set from 3; every implicit-LOD sample becomes
//      an explicit one with Grad(d/dx, d/dy) of its coordinate and every OpDPdx / OpDPdy / OpFwidth the derivative of its operand - both
//      by FORWARD-MODE DIFFERENTIATION of the fragment stage (each float value on the way from an input to a coordinate / a derivative gets
//      its two derivatives; Function variables on the way get two shadow variables). Hardware derivatives across a 2x2 quad would mix
//      triangles here (1.5 px a triangle on the owner's point): never used. A value on the way the rules do not know refuses the program.
// The colour outputs stay the fragment stage's own (the same G-buffer targets as OPAQUE). The module is SPIR-V 1.3, PhysicalStorageBuffer64.
// Pure C, no Vulkan: the host test (tests/etr_vkn_vbr_spv_test.cpp) fuses the pack's programs, runs spirv-val and compares the module with
// the separate stages in the SPIR-V interpreter.
#ifndef DM_HLE_ETR_VKN_VBR_SPV_H
#define DM_HLE_ETR_VKN_VBR_SPV_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_VBR_SLOTS = 8, ETR_VBR_RECV = 12 };   // varying slots (the glue's arrays), record vectors (= ETR_MRG_VECS)
// The table the glue reads (one per frame of OPAQUE, host-visible, by device address): ETR_VBR_HDR words of header ([0] / [1] the address of
// the stamp map: 32768 words, the pre-pass bracket of stamp s (s & 32767) -> its occlusion slot + 1, 0 = none), then ETR_VBR_SLOTN words
// "slot -> entry" (bucket << 16 | entry + 1; 0 = none), then the entries of ETR_VBR_ENT_W words: [0] bucket, [1] index count, [2] firstIndex
// (in indices from the address, which is 4-aligned), [3] 1 = 32-bit indices, [4] / [5] the index buffer's address, [6] vertexOffset, [7] 0,
// [8..] the record (4 words a vector). The pre-pass id: (stamp & 0x7fff) << 17 | triangle & 0x1ffff (0xffffffff = none).
enum { ETR_VBR_HDR = 16, ETR_VBR_SLOTN = 16384, ETR_VBR_ENT_W = 64, ETR_VBR_ENT_REC = 8, ETR_VBR_PC_BYTES = 32, ETR_VBR_MAPN = 32768, ETR_VBR_TRI_BITS = 17 };
typedef struct {
    uint32_t nvec;                    // the program's record vectors (<= ETR_VBR_RECV)
    uint8_t vs_loc[ETR_VBR_RECV];     // the merged VS's input location of record vector v (0xff: the VS does not read it)
    uint8_t fs_loc[ETR_VBR_RECV];     // the merged FS's flat input location of record vector v (0xff: not read)
    uint32_t set;                     // the descriptor set of ours (the program's set + 1: binding 0 the predicate's storage buffer the merged VS
                                      // declares, binding 1 the id image)
    int reverse;                      // the depth convention: 1 = reverse (closer = greater: gl_FragDepth pushed up), 0 = forward
} etr_vbr_plan;
enum { ETR_VBR_W_OK, ETR_VBR_W_MALFORMED, ETR_VBR_W_OPCODE, ETR_VBR_W_VSIO, ETR_VBR_W_FSIO, ETR_VBR_W_SLOTS, ETR_VBR_W_TYPE, ETR_VBR_W_AD_OP,
       ETR_VBR_W_AD_CALL, ETR_VBR_W_AD_VAR, ETR_VBR_W_SAMPLE, ETR_VBR_W_SPEC, ETR_VBR_W_GLUE, ETR_VBR_W_DECOR, ETR_VBR_W_MODE, ETR_VBR_W_N };
typedef struct {
    int why; uint32_t why_op;         // the reason (ETR_VBR_W_*) and the opcode it is about (0 = none)
    uint32_t samples, derivs;         // implicit-LOD samples made explicit, derivative instructions replaced
    uint32_t ad_values, ad_vars;      // values / Function variables differentiated
    uint32_t tex_zero;                // values on the way taken as constant: a texture's result (a dependent read: its derivative 0 - counted)
    uint32_t varyings, words;         // the fragment stage's varying inputs; the module's words
} etr_vbr_res;
// 0 = made (*out malloc'd, *nout words), else the reason (also in r->why). vs / fs: the merged modules (after every rewrite of the program).
int etr_vkn_vbr_fuse(const uint32_t *vs, size_t nvs, const uint32_t *fs, size_t nfs, const etr_vbr_plan *p, uint32_t **out, size_t *nout, etr_vbr_res *r);
const char *etr_vkn_vbr_why(int why);
// The glue alone (host tests): its words (set patched), 0 = none
size_t etr_vkn_vbr_glue(uint32_t set, int reverse, uint32_t *out, size_t cap);
size_t etr_vkn_vbr_vs(const uint32_t **w);   // the resolve's vertex stage (one triangle over the target): its words

#ifdef __cplusplus
}
#endif
#endif
