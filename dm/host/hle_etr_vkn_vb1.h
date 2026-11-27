// [ETERNAL route B] Roadmap step 1.4 (docs/NATIVE_ROADMAP_2026-11-27.md «1.4», plan docs/NATIVE_PLAN_2026-11-25.md «[1.4 27.11]»):
// a vertex stream bound once per buffer, the draw's place in it given as vertexOffset.
//
// Why. The engine binds every stream of a draw by address (nvnCommandBufferBindVertexBuffers, the mesh's vertices inside a big pool), so
// the exact binding (buffer, offset of the mesh) changed at 96-98 % of the draws - 2.4 vkCmdBindVertexBuffers a draw (С11 / fast35). A
// stream of stride S read per vertex fetches base + (index + vertexOffset) x S + attribute offset: the same address the exact binding
// fetches with vertexOffset 0 when base = offset - vertexOffset x S. So a draw whose streams all sit at "bound base + V x stride" for one
// V needs no bind at all, only vkCmdDrawIndexed(..., vertexOffset = V, ...).
//
// Exactness. The fetched addresses are bit for bit those of the exact binding (the planner proves base + V x stride = offset for every
// folded stream; =2 checks it at every draw). The binding range grows from "offset .. end" to "base .. end" of the same buffer: a fetch
// the exact binding had inside its range is inside the new one (robustBufferAccess changes nothing for a draw that reads its own mesh).
// Never folded (the exact binding of today): an indirect draw (the GPU's command has its own vertexOffset), a program whose vertex stage
// reads VertexIndex / BaseVertex (it would see V; the SPIR-V scan of its final module, unknown = reads), an instance-rate stream
// (vertexOffset does not move it), a stride-0 stream. A merged run of 3.6б (hle_etr_vkn_merge.h) folds as well: its commands carry
// V0 + k (k = the run's own vertexOffset of each draw), and its merged vertex stage subtracts the record word, which then holds V0 + k.
//
// Streams the pipeline does not declare (no enabled attribute of the engine's layout reads them; vkn_pso.c leaves such a binding out of
// the pipeline) are not bound at =1 at all - the old path bound every stream of the engine's layout (C_NSTREAM).
//
// Switch DM_VK_NATIVE_VB1 (read at install, DM_VK_NATIVE=1 only): 1 (default) = fold; 2 = verify: the plan is made and checked at every
// draw (and counted as if folded), the draws bind exactly as before; 0 = off (byte for byte the path before 1.4). The census line every
// 10 s: `[vkn] vb1/10s [1.4]` (hle_etr_vkn_draw.c).
#ifndef DM_HLE_ETR_VKN_VB1_H
#define DM_HLE_ETR_VKN_VB1_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

enum { ETR_VB1_NVB = 16 };
int etr_vkn_vb1_mode(void);       // DM_VK_NATIVE_VB1 in effect (0 before install / at DM_VK_NATIVE != 1)
void etr_vkn_vb1_install(void);   // reads the switch (hle_etr_vkn_draw.c's install calls it); logs one line
void etr_vkn_vb1_test_set(int m); // the host test only

// The plan of one draw (pure). fmask: the streams to fold (bit s; stride[s] > 0, per-vertex rate). buf / off: where each must read from
// (the exact binding). bmask / bbuf / boff: what is bound now (bit s of bmask = binding s is bound in this recording). kmin..kmax: the
// extra vertexOffsets the draw adds on top of V (a merged run: its draws' own k; 0..0 for one draw); every V + k must lie in
// 0..INT32_MAX. Out: base[s] for each folded stream, *v. Returns the streams whose binding must change (base[s] != boff[s] or another
// buffer or not bound: a mask, 0 = nothing to bind), or -1 when no common vertexOffset exists (bind exactly). V is the one most bound
// streams already agree with (fewest binds), else the smallest that keeps every base >= 0 (one stream: base = offset mod stride - the
// lowest base of its residue class, so every later mesh of that buffer with the same residue reuses the binding).
int etr_vkn_vb1_plan(uint32_t fmask, const VkBuffer *buf, const uint64_t *off, const uint16_t *stride, uint32_t bmask, const VkBuffer *bbuf,
                     const uint64_t *boff, int64_t kmin, int64_t kmax, uint64_t *base, int32_t *v);
// 0 = every folded stream reads where the exact binding reads (base[s] + v x stride[s] == off[s], base[s] <= off[s]); else 1 + the first
// stream that does not (the =2 check, and the tests').
int etr_vkn_vb1_check(uint32_t fmask, const uint64_t *off, const uint16_t *stride, const uint64_t *base, int32_t v);
// Where the VertexIndex / BaseVertex inputs of a vertex module go (pure; a vertexOffset changes both). ETR_VB1_VI_NONE: not read;
// DEAD: read, nothing observable depends on it; OUT: only into the output locations *locs (bit l) - observable only when a later stage
// reads one of them; ANY: anything else (gl_Position, memory, a branch, a call, an op the analysis does not know, a malformed module).
// [1.4 27.11] the pre-pass VS of the pack all read VertexIndex: only into its output location 0 (vertex id << 16 | ..., for the culling
// geometry stage that 3.15 drops) - so without the geometry stage nothing sees it and the draw folds.
enum { ETR_VB1_VI_NONE = 0, ETR_VB1_VI_DEAD = 1, ETR_VB1_VI_OUT = 2, ETR_VB1_VI_ANY = 3 };
int etr_vkn_vb1_vs_vindex(const uint32_t *w, size_t n, uint64_t *locs);
#endif
