// [ETERNAL occbatch] SPIR-V for counted draws without occlusion queries (DM_GFX_OCC_BATCH, namespace occb of xbg_game.cpp). The engine uses
// the counting fragment shader and the replaceability check; xbg_spirv_occb_vs (per-draw uniforms by gl_DrawID for multi-draw batches) is
// kept for a later batched mode (see xbg_spirv_occb.cpp: the first batched mode broke the depth pre-pass and is gone).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// One uniform block of the proxy's vertex shader whose contents move into the per-proxy record: the block at (set, binding) is read
// from the batch block instead, starting at vec4 row `row` of the proxy's record.
struct XbgOccbRedirect{uint32_t set,binding,row;};
struct XbgOccbVsInfo{uint32_t location=0;   // the flat uint output that carries the proxy's counter index (the counting FS reads it)
    uint32_t chains=0;                         // access chains redirected
    const char *why=nullptr;};                 // refusal reason

// Vertex shader of a batched proxy. Adds
//   push constant block { uint counter_base; uint local_base; } (offsets 0 / 4, VS stage),
//   local = local_base + gl_DrawID; flat out uint slot (Location info.location) = counter_base + local;
//   row base = local * rows (+ each redirected block's row), kept in Private variables;
// and turns every OpAccessChain / OpInBoundsAccessChain into a redirected block, `block[0][i]...`, into `batch[0][i + row base]...`, where
// batch is a new uniform variable of the same block type at (occ_set, occ_binding). The block type must be struct { vec4 a[N]; } with
// ArrayStride 16 (what the translator declares for every constant buffer). Refused (false, info->why): no vertex entry point, a module
// that already uses DrawIndex, a redirected block used other than through such access chains, a block of another shape, an index that
// is neither a 32-bit int nor uint, side effects (stores outside Output / Function / Private, atomics, image writes), no free output
// location. Deterministic.
bool xbg_spirv_occb_vs(const uint32_t *words,size_t count,const XbgOccbRedirect *redirect,size_t nredirect,uint32_t rows,
                       uint32_t occ_set,uint32_t occ_binding,std::vector<uint32_t> &out,XbgOccbVsInfo *info);

// True when a fragment shader can be replaced by the counting one without changing which samples pass: no discard / demote /
// terminate, no FragDepth / SampleMask / stencil-reference output, no depth-replacing execution mode, no side effects.
bool xbg_spirv_occb_fs_replaceable(const uint32_t *words,size_t count,const char **why);

// The counting fragment shader (EarlyFragmentTests; atomicAdd(counts[slot], 1) per fragment that passed the depth / stencil tests, or with
// subgroup=true one atomic per subgroup) with its counts buffer at (set, binding); slot = push constant 0 (fragment stage, 4 bytes).
bool xbg_spirv_occb_fs(uint32_t set,uint32_t binding,bool subgroup,std::vector<uint32_t> &out);
