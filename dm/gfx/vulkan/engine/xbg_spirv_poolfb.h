// [ETERNAL p3/P4] GPU texture-use feedback for the bindless pool arrays (DM_GFX_BINDLESS_FEEDBACK, see xbg_spirv_poolfb.cpp and the
// bindless namespace of xbg_game.cpp): every access into a texture pool array also sets the id's bit in a shared usage bitmap.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

struct XbgPoolFbStats{uint32_t accesses=0,deduped=0;const char *why=nullptr;};

// `words`: a module after bindless::rewrite (pool arrays decorated DescriptorSet pool_set, Binding = the mirror binding).
// Every OpAccessChain into a pool array whose binding is in `tex_mask` (bit per binding number) gets, right after it:
//   p = &bitmap[idx >> 5]; m = 1 << (idx & 31); if((*p & m) == 0) atomicOr(*p, m);
// with the bitmap a new Uniform BufferBlock { uint bits[]; } at (pool_set, fb_binding). The same index used again in the same
// block is instrumented once. A fragment shader with discard / demote / terminate, a FragDepth / SampleMask write or a
// depth-replacing mode is refused (stores there would keep late depth testing; the others get EarlyFragmentTests here,
// the pass runs after early_tests_rewrite), as is any access in a loop header block (the block cannot be split there) or with an
// index count other than 1, and fs_ok=false refuses every fragment shader.
// Returns the number of accesses instrumented (> 0: `out` is the new module); 0: no access into a listed array (out empty, the
// module stays as it is); -1: refused (st->why, out empty). Deterministic: the warm-up and runtime loaders produce the same words.
int xbg_spirv_pool_feedback(const uint32_t *words,size_t count,uint32_t stage,uint32_t pool_set,uint32_t tex_mask,uint32_t fb_binding,
                            bool fs_ok,std::vector<uint32_t> &out,XbgPoolFbStats *st);
