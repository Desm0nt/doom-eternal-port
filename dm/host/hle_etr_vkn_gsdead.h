// [ETERNAL route B] Roadmap step 2.5 (docs/NATIVE_ROADMAP_2026-11-27.md "2.5", plan 4.4 "[2.5 28.11]"): what only the Switch's culling
// geometry shader needed, gone when nobody uses it (hle_etr_vkn_gsdead.c). DM_VK_NATIVE=1 only.
//
// The Switch's GPU triangle culling (plan 4.4 "[3.15 26.11]"): 0x32f46bc allocates the compacted index buffer s1 (18 MB, its own
// non-pooled NVN pool, memset at init) and two record buffers s0 (2 x 16384 x 20 bytes); the culling GS of the pre-pass appends the
// visible triangles of a surface to s1 and counts them in its s0 record; RB_DrawModelSurfaces' six RB_DrawElementsIndirect_A sites draw
// s1 by those records. With fwd_direct (dm/host/loader.c) the six sites draw the full lists, nobody reads s0 / s1; with 3.15
// (DM_VK_NATIVE_TRICULL=1) the pass-through GS leaves the pipelines, so nobody writes s1 either - except a GS that STAYS (in the pack's
// runs 8 programs of 6ae81cfa08766279, "fragment interface"; rare draws). The CPU side (0x331f420: slot, firstIndex, the record words,
// the query slot) is NOT dead: the slot is the occlusion-query report index of the surface, and its overflow limit (0x900000 indices,
// set at 0x326b970) is a constant, not the buffer's size - it stays as it is.
//
// DM_VK_NATIVE_GSDEAD (read by the loader before the game runs):
//   1 (default): when s1 is dead in this run - DM_VK_NATIVE=1, DM_VK_NATIVE_TRICULL 1 (unset = 1), no compute cull (DM_VK_NATIVE_CULL
//      0 / unset: fwd_direct applies), fwd_direct applied by the loader in this run - the game allocates s1 with 64 KB instead of 18 MB
//      (three immediate words of 0x32f46bc: the size the buffer object keeps, the allocation and the memset; each checked); a geometry
//      stage that stays in its pipelines gets every access to s1 removed from its final SPIR-V (etr_vkn_gsdead_sink: loads -> null,
//      stores dropped, atomics -> null / the CAS's comparator, so the 16-bit insert loop ends at once) - its outputs do not depend on s1,
//      nobody reads s1: exact, and no write past the small buffer. s0 is untouched (full size, the same writes).
//   0: as before (18 MB, every GS as the pack has it).
// Census every 10 s: "[vkn] gsdead/10s [2.5]".
#ifndef DM_HLE_ETR_VKN_GSDEAD_H
#define DM_HLE_ETR_VKN_GSDEAD_H
#include <stddef.h>
#include <stdint.h>

enum { ETR_GSDEAD_SMALL = 0x10000 };   // the compacted index buffer's size at =1 (bytes)

// ---- pure (host-tested) ----
// Is s1 dead in this run? native / tricull / gsdead = the values of DM_VK_NATIVE, DM_VK_NATIVE_TRICULL, DM_VK_NATIVE_GSDEAD (NULL =
// unset); cull_on = the compute cull runs (etr_vkn_ncull_loader_skip); fwd_applied = the loader patched the six sites in this run.
// 1 = shrink, 0 = no; *why = the reason (a static text).
int etr_vkn_gsdead_want(const char *native, const char *tricull, const char *gsdead, int cull_on, int fwd_applied, const char **why);
// Every access to the storage block at `binding` (an OpVariable of storage class Uniform / StorageBuffer decorated Binding `binding`)
// removed from a module: OpLoad / OpAtomicLoad / the read-modify-write atomics -> OpCopyObject of an OpConstantNull of the result type
// (added before the first function), OpAtomicCompareExchange(Weak) -> OpCopyObject of its comparator, OpStore / OpAtomicStore dropped.
// Pointers into the block: OpAccessChain / OpInBoundsAccessChain / OpPtrAccessChain / OpInBoundsPtrAccessChain / OpCopyObject of one.
// Returns the number of instructions changed (>= 1: *out / *on = a new module, malloc'd), 0 = the block is declared but never accessed
// (*out NULL), -1 = refused (*why): no such variable, malformed, or a pointer into the block used by anything else (a function call,
// OpPhi / OpSelect, OpArrayLength, OpCopyMemory, ...).
int etr_vkn_gsdead_sink(const uint32_t *w, size_t n, uint32_t binding, uint32_t **out, size_t *on, const char **why);

// ---- the run ----
void etr_vkn_gsdead_note_applied(int applied, const char *why);   // dm/host/loader.c: the shrink went in (1) or not (0, why)
int etr_vkn_gsdead_applied(void);                                   // 1 = s1 is 64 KB in this run: every geometry stage that stays needs the sink
void etr_vkn_gsdead_note_kept(int rc);                              // hle_etr_vkn_draw.c: a kept geometry stage's sink result (rc as above)
void etr_vkn_gsdead_census(void);                                   // (from etr_vkn_tricull_census, every 10 s)
uint64_t etr_vkn_gsdead_stat(const char *name);                     // host-test door: "sunk", "unused", "refused"
void etr_vkn_gsdead_test_reset(int applied);
#endif
