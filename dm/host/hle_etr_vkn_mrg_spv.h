// [ETERNAL route B] Package 3.6б (docs/NATIVE_PLAN_2026-11-25.md stage 3 row 3.6, "3.6б"): the SPIR-V half of merging runs of draws into
// one indirect multi-draw. hle_etr_vkn_mrg_spv.c; the CPU half (runs, records, the multi-draw) is hle_etr_vkn_merge.c.
//
// A merged run is one vkCmdDrawIndexedIndirect of n commands; what differs between its draws lives in a RECORD per draw: uvec4 vectors
// fetched as vertex attributes of an INSTANCE-rate binding (the command j has firstInstance = j: the attribute fetch indexes the records;
// no descriptor set - 4-set devices stay at 4 -, no shaderDrawParameters). Record vector 0 = the vertex stage's 16 push-constant bytes
// (package 3.7), vector 1 = the fragment stage's 16 bytes (a "в" writer: x = the bracket's stamp), then the delta words of the dynamic
// uniform blocks: low 16 bits = rows (16 bytes) from the run's bound dynamic offset to this draw's, high 16 bits = this draw's range in rows.
// The vertex stage forwards vectors 1..fwd_n to flat outputs; the fragment stage reads them as flat inputs.
//
// The rewrite of one stage (after the graphics chain and package 3.7's pc16 rewrite - their final form):
//   - a load through a chain of the push-constant block P[0][c] -> bitcast(record[pc_vec][c]) (an Input uint load);
//   - a chain V[0][row][c] of a planned dynamic block (set, binding) -> V[0][row + (d & 0xffff)][c], and each load L of it ->
//     select(row < (d >> 16), L, 0.0): a row outside this draw's range reads 0, as robustBufferAccess gives the unmerged draw on Turnip;
//   - VS: at the entry point's first block, the forwarded vectors are stored to their flat outputs; a load of the VertexIndex input ->
//     VertexIndex - the record's vertexOffset word (the merged command carries the stream offset as vertexOffset; 616 of 1760 VS read it);
//   - the new Input / Output variables (Location, Flat) join the entry point's interface (SPIR-V <= 1.3).
// Anything else (another use of a block or of a chain, a load of another type, a row that is not a 32-bit integer, SPIR-V 1.4+) refuses
// the stage: its program is never merged (counted by reason). Pure C, no Vulkan: the host test runs it on the whole pack + spirv-val.
#ifndef DM_HLE_ETR_VKN_MRG_SPV_H
#define DM_HLE_ETR_VKN_MRG_SPV_H
#include <stddef.h>
#include <stdint.h>

enum { ETR_MRG_VECS = 12, ETR_MRG_VECS_OLD = 8, ETR_MRG_BLKS = 24 };   // [5.15д 1.12] 12 record vectors for a pulled VS (its game inputs free their locations); the others 8 as before
enum { ETR_MRG_B_VERTEX = 1, ETR_MRG_B_INSTANCE = 2, ETR_MRG_B_BASEV = 4, ETR_MRG_B_BASEI = 8, ETR_MRG_B_DRAW = 16 };   // built-ins read
enum { ETR_MRG_W_NONE, ETR_MRG_W_MALFORMED, ETR_MRG_W_VERSION, ETR_MRG_W_ENTRY, ETR_MRG_W_TYPE, ETR_MRG_W_USE, ETR_MRG_W_CHAIN,
       ETR_MRG_W_LOADUSE, ETR_MRG_W_ROWTYPE, ETR_MRG_W_PLAN, ETR_MRG_W_POSITION, ETR_MRG_W_TEX, ETR_MRG_W_PULL, ETR_MRG_W_N };   // [5.15д] W_PULL

typedef struct { uint32_t set, binding; uint8_t vec, comp, q; } etr_mrg_blk;   // a dynamic uniform block and its delta word in the record (q: the CPU side's
                                                                             // dynamic-offset index, the rewrite ignores it)
typedef struct {
    int stage;                                         // 0 vertex, 4 fragment
    uint32_t pc_vec;                                   // record vector of the stage's 16 push-constant bytes (VS 0, FS 1)
    uint32_t in_first, in_n, in_loc[ETR_MRG_VECS];     // record vectors in_first..in_first+in_n-1 read as inputs at in_loc[] (FS: flat)
    uint32_t fwd_n, fwd_loc[ETR_MRG_VECS];             // VS: record vectors 1..fwd_n stored to flat outputs at fwd_loc[]
    etr_mrg_blk blk[ETR_MRG_BLKS]; uint32_t nblk;      // the stage's dynamic uniform blocks (a block the module does not declare: skipped)
    uint8_t vid, vid_vec, vid_comp;                    // VS, vid = 1: every load of the VertexIndex input minus the record word (vid_vec, vid_comp)
                                                       // = the command's vertexOffset (the unmerged draw has vertexOffset 0: VertexIndex = the index)
    // [3.6б-2 27.11] VS, cond = 1: the draw's "в" condition is the record word (cond_vec, cond_comp): 0 = none, else (pred slot + 1) | inverted << 31.
    // First thing of the entry point: the predicate word pred[slot] is read from a storage block at (cond_set, binding 0) (uint[]), and a draw
    // the condition discards writes gl_Position = (2, 2, 2, 1) - outside the clip volume, every vertex the same point: no primitive, no
    // fragment, as vkCmdBeginConditionalRenderingEXT gives the unmerged draw - and returns (the entry block is split: its label moves to
    // the rest of the block, the new entry block holds the variables and the test; refused with ETR_MRG_W_POSITION when gl_Position is
    // not an Output variable / a member of an Output block).
    uint8_t cond, cond_vec, cond_comp; uint32_t cond_set;
    // [3.6б-2 27.11] bindless textures: combined image-samplers (set, binding) whose every OpLoad is used in its own block read the heap
    // instead: image = heap_tex[h & 0xfffff] (set tex_set, binding 0, an array of tex_cap images of the variable's image type), sampler =
    // heap_samp[h >> 20] (set samp_set, binding 0, samp_cap samplers), OpSampledImage of the two; h = the record word (vec, comp) - the
    // NVN handle the draw resolved. Any other use of such a variable / its loads refuses the stage (ETR_MRG_W_TEX).
    etr_mrg_blk tex[ETR_MRG_BLKS]; uint32_t ntex, tex_set, samp_set, tex_cap, samp_cap;
    // [5.15в 30.11] bda = 1: every planned block is read through its DEVICE ADDRESS, not through its descriptor: the record holds two words
    // per block - (vec, comp) = the address bits 0..31, the next word = bits 32..47 | the draw's range in rows << 16 (the address is
    // 16-byte aligned, below 2^48). A chain V[0][row][c] -> PhysicalStorageBuffer chain from bitcast(uvec2(lo, hi & 0xffff)) to a pointer to
    // the block's own struct type, each load of it Aligned 4 and select(row < (hi >> 16), L, 0.0) as before. The module gets the
    // PhysicalStorageBufferAddresses capability, SPV_KHR_physical_storage_buffer and the PhysicalStorageBuffer64 addressing model (no
    // Int64: the uvec2 bitcast). The block variable stays declared but unused: the window set may hold any buffer there.
    uint8_t bda;
    // [5.15д 1.12] pull = 1 (VS): VERTEX PULLING (hle_etr_vkn_vtx.h). Every vertex input (an Input vec4 of floats with a Location) becomes a
    // Private variable stored at the entry point's start (after the condition and the forwarded vectors) from a function of the module:
    // pull(VertexIndex, the address of its stream slot, its format) - the attribute's 32-bit words through PhysicalStorageBuffer pointers
    // (Aligned 4; an unaligned attribute: the words around it funnel-shifted, never a word past its last byte; [2.12] each word's load in a
    // selection on "k < the format's words" - specialization constants only, folded by the driver: no load the format does not need, none
    // for an absent location), decoded by kind. What each
    // location reads are specialization constants (SpecId pull_spec + ETR_VTX_SPEC_PER x location + j, default 0 = zeros). The slots'
    // addresses are record words from (pull_vec, pull_comp): slot 0's bits 0..31, its bits 32..47, then slots 1..pull_n-1 as signed 32-bit
    // offsets from slot 0. The input's decorations go (Location ...; RelaxedPrecision stays), it leaves the entry point's interface; the access
    // chains into it become Private pointers. A VertexIndex input is added when the module has none. Refused (ETR_MRG_W_PULL): an input of
    // another type, a Component decoration, a location past 15, another use of an input / its chains, spec ids of ours already taken.
    uint8_t pull, pull_vec, pull_comp, pull_n; uint32_t pull_spec;
} etr_mrg_plan;
// [5.15д] the specialization words of one pulled location, in this order (= hle_etr_vkn_vtx.h ETR_VTX_J_*): kind, slot, bytes, aligned, stride,
// offset, components 0..3 (bits | bit offset << 8)
enum { ETR_MRG_PULL_PER = 10, ETR_MRG_PULL_SLOTS = 4, ETR_MRG_PULL_SPEC = 0x4400 };   // (= ETR_VTX_SPEC_PER, ETR_VTX_SLOTS, ETR_VTX_SPEC_BASE)
typedef struct {
    int ok;                    // parsed
    uint32_t version;
    uint32_t in_locs;          // input locations in use (bit l; locations 0..31)
    uint32_t in_end, out_end;  // the first location above every input / output with a Location
    uint32_t builtins;         // ETR_MRG_B_* the module declares as inputs
    int has_pc;                // a PushConstant variable (package 3.7's block)
} etr_mrg_scan_t;
// [3.6б-2 27.11] foot[k]: the rows of plan block k the stage reads - the highest constant row + 1 (0 = never read, ETR_MRG_FOOT_ANY = a row
// computed at run time: any row of the block). The run's window must hold a draw's delta + its footprint (not its bound range: the engine
// binds every per-draw block at 64 KB, so a window of 64 KB held no second draw - С11 "delta outside the window" ~30 %, runs 0).
enum { ETR_MRG_FOOT_ANY = 0xffff };
typedef struct { int why; uint32_t pc_loads, blk_chains, blk_loads, fwd, vid_loads; uint16_t foot[ETR_MRG_BLKS]; uint32_t cond_kill, tex_loads, tex_used;
                 uint16_t pull_locs; uint32_t pull_chains; } etr_mrg_res;   // tex_used: bit k = plan texture k is read; [5.15д] pull_locs: the inputs pulled (bit = location)

int etr_vkn_mrg_scan(const uint32_t *w, size_t n, etr_mrg_scan_t *s);   // 0 = ok
// 1 = rewritten (*w replaced, the old array freed), 0 = nothing of the plan in the module (unchanged; VS with fwd_n still rewritten), -1 = refused
int etr_vkn_mrg_rewrite(uint32_t **w, size_t *n, const etr_mrg_plan *p, etr_mrg_res *res);
const char *etr_vkn_mrg_why(int why);
// The merged "в" writer fragment module (kind 0 store / 1 check / 2 one a subgroup): the stamp from x of the flat input at location loc,
// the writer's set at set index set. Returns the words written into out (0 = cap too small / bad kind). [5.20 V0 1.12] kinds 3..5 = the same
// with the id output of DM_VK_NATIVE_VISBUF=3 (colour location 0 = stamp << 18 | primitive id; Capability Geometry).
size_t etr_vkn_mrg_flag_spv(int kind, uint32_t set, uint32_t loc, uint32_t *out, size_t cap);
#endif
