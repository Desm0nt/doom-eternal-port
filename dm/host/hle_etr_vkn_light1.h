// [ETERNAL route B, roadmap 4.4 29.11] DM_VK_NATIVE_LIGHT1: the full-screen light and the fog application of the context
// LIGHTATLAS_FOG_DEFERRED in ONE render pass, and (=3) the light skipping the pixels the fog draw overwrites. docs/NATIVE_ROADMAP_2026-11-27.md
// step 4.4 (what the three passes are, why the velocity pass and the fog volume compute are not merged); the logic is in hle_etr_vkn_light1.c.
//
// What the context records (rtdump f37e-r28-map.log, PASSLOG f37b-r17, gpu by pass f43-4-c1p3; the shaders work/s4/fs/*.glsl):
//   velocity 9f13654986ffa0f3 (RG16F #1cd + depth) | light atlas 5e38222d (1024x512) | fog volumes: compute 4a6a3db4.. (3 dispatches, 80x45x64
//   froxels #f6c #f1b #180a) | barrier | LIGHT 4d47d50a08522a1c: one full-screen triangle into #38 + #1eb8 (R11G11B10F) + depth #1768, no depth /
//   stencil test, no blending, writes all channels | (no barrier: 5.3в) | FOG APPLICATION d4f5bd4c496610c3 (deferredcompositeresolveforward): one
//   full-screen triangle into the same set, stencil EQUAL (the engine's reference / mask), depth test ALWAYS, no blending, writes all channels
//   of both targets; it reads the depth, a noise, the three fog volumes and #270 (the forward colour of OPAQUE) - nothing the light wrote.
//   Before 4.4 the light pass ends between them: the fog pass LOADs and STOREs the three attachments again (10.55 + 10.55 MB a frame on a
//   tile GPU; 0.056 ms on the Mi 14 Ultra). [5.3в 30.11] What ends it is NOT an engine barrier (4.4 read the "why barrier" of PASSLOG /
//   rtdump so; that name also covers the feedback reads): the fog samples the depth #1768 of its own pass in place, and FBDEPTH (ghost5,
//   vkn_rp_feedback) ends a pass at such a read when the pass holds a draw it does not count as a reader of that depth - the phone's
//   light is one (s49 / s53: "taken 2.00" for "light draws 1.00": the fog draw, forwarded by pre(), was held as a "light" in the reopened
//   pass, and the barrier after it was refused "work recorded outside the pass since the last barrier" with the fog's key).
// The rule (every condition checked at run time; anything else = the stream as it was):
//   1. The light draw (a key of DM_VK_NATIVE_LIGHT1_L) that is the FIRST draw of its pass, 3 vertices, direct, its fragment stage without
//      storage writes, is TAKEN as a packet (hle_etr_vkn_sort.h etr_vkn_pkt, everything it binds by value) instead of being recorded.
//      [5.3в] Its state word without a depth write and without a stencil test (its pipeline is built from it: it writes neither) tells the
//      pass layer so (vkn_rp_note_no_ds_write): FBDEPTH then lets the fog read the depth in place in the same pass (memory = the begin, as
//      for any first draw). A light that writes the depth: the read ends the pass as before, the fog is recorded as always (named).
//   2. The engine barrier that follows is HELD (vkn_rp_hold: recorded right after the pass ends) when the pass holds only that draw and
//      nothing was recorded outside the pass since the last barrier (vkn_rp_work = the last barrier + this pass's begin): the barrier then
//      orders only the light's attachment writes, and the next draws are checked not to read them.
//   3. The next draw of the context: a fog key (DM_VK_NATIVE_LIGHT1_F), 3 vertices, direct, no storage writes, sampling none of the colour
//      targets of the set (the memo's images) -> taken too; =1: light, fog emitted into the SAME pass (raster order keeps the fog's writes
//      after the light's; the held barrier after the pass covers every later command exactly as before). Any other draw / command: the
//      light is emitted where it was, the pass ends with the barrier recorded right there, as before (exact by construction).
//   =3 also: the light is emitted with the COMPLEMENT of the fog draw's stencil test (same reference / compare mask, KEEP), so its pixels
//      are exactly those the fog draw does not write: final = fog where its test passes, light elsewhere - the same picture, fewer light
//      fragments. Needs: the fog draw writes every channel of every target wherever its stencil test passes (no blend, full write mask,
//      depth test off / ALWAYS, KEEP ops, no cull, A2C off, fill; front = back stencil values; the same viewport; its scissor holds the
//      light's), the light has no stencil test of its own. What the run-time cannot see - that the fog triangle covers its viewport and its
//      fragment shader writes both outputs on every path (read in the decompiled shader: yes) - is what =2 checks on the GPU.
//   =2 verify: the real targets get the stream of =0 (light pass, barrier, fog pass); then a scratch pair of the targets' formats (cleared
//      to a sentinel) gets the stream of =3 (light with the complement + fog, one pass, the same depth / stencil) and a compute pass compares
//      them texel by texel, bit by bit; the census names the keys of every difference in red.
// Switches (read once): DM_VK_NATIVE_LIGHT1 0 = as before / 1 = one pass (default) / 2 = verify / 3 = one pass + the light skips the fog's
// pixels (default after a =2 run with 0 differences on the phone); DM_VK_NATIVE_LIGHT1_L / _F: comma-separated fragment keys (hex).
// Census [vkn] light1 [4.4] every 10 s. Threads: one recording per context at a time (the engine's job order): the per-context state
// needs no lock; the census reads relaxed atomics; the =2 scratch images / compare objects are made under one mutex.
#ifndef DM_HLE_ETR_VKN_LIGHT1_H
#define DM_HLE_ETR_VKN_LIGHT1_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "hle_etr_vkn_sort.h"   // etr_vkn_pkt
#include "hle_etr_vkn_state.h"  // etr_vkn_state_bind
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "../gfx/vkn/vkn_sync.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct etr_vkn_rec etr_vkn_rec;

enum { ETR_L1_OFF = 0, ETR_L1_JOIN = 1, ETR_L1_VERIFY = 2, ETR_L1_SKIP = 3 };
void etr_vkn_light1_install(void);   // hle_etr_vkn.c at =1 (after the sort: its flush hook calls etr_vkn_light1_flush)
void etr_vkn_light1_census(void);    // every 10 s
int etr_vkn_light1_mode(void);       // in force (0 before the install / without the sort's hook)

// ---- the draw path (hle_etr_vkn_draw.c) ----
typedef struct etr_vkn_l1_draw {
    uint64_t fs_key;    // the program's fragment key (0 = none)
    uint64_t word;      // the engine's state word (ctx+0x128) as RB_GL_State wrote it
    int count, indirect;
    int reads_colour;   // 1 = it samples / binds a colour target of the current set, 0 = none, -1 = not known (no memo)
    int fs_storage;     // its fragment stage writes storage
} etr_vkn_l1_draw;
// Every draw of context ctx, after its bindings resolved and before anything of its pass: 1 = hand its packet to etr_vkn_light1_take
// (a light draw, or the fog draw after a held light); 0 = record it as always (a held light is emitted first, and a held barrier ends
// the pass first: the stream as it was).
int etr_vkn_light1_pre(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_l1_draw *d);
// The packet of a draw pre() asked for, inside its open pass: 1 = taken (the caller records nothing), 0 = record it (anything held was
// emitted first). b: the draw's pipeline inputs (modules, layout); pk: its pipeline key; pi: the open pass.
int etr_vkn_light1_take(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const etr_vkn_pkt *q, const vkn_pso_key *pk, const etr_vkn_state_bind *b,
                        const vkn_rp_info *pi);
// A held light emitted where it is (the pass layer's flush hook through the sort's, and the draw path before a draw it records itself).
void etr_vkn_light1_flush(int ctx);
// ---- the barriers (hle_etr_vkn_rec_ops.c n_barrier) ----
int etr_vkn_light1_barrier(int ctx, etr_vkn_rec *r, VkCommandBuffer cb, const vkn_dep *d);   // 1 = held (nothing recorded now)
void etr_vkn_light1_dep_done(int ctx, etr_vkn_rec *r);   // a barrier was recorded (the next pass may be "the only work since it")

// ---- pure (tests) ----
// The light's state word with the complement of the fog draw's stencil test (func inverted, KEEP ops, the fog's reference / mask bits);
// a fog draw without a stencil test (= ALWAYS) gives NEVER: the light writes nothing the fog does not overwrite.
uint64_t etr_vkn_light1_cword(uint64_t light_word, uint64_t fog_word);
// =3 rules on the two state words: 0 = ok, else the reason (ETR_L1_W_*)
enum { ETR_L1_W_OK, ETR_L1_W_LSTENCIL, ETR_L1_W_FBLEND, ETR_L1_W_FMASK, ETR_L1_W_FDEPTH, ETR_L1_W_FOPS, ETR_L1_W_FRASTER, ETR_L1_W_N };
int etr_vkn_light1_words_ok(uint64_t light_word, uint64_t fog_word);
// The Vulkan stencil test (ref & mask) OP (s & mask) with an NVN compare (1 NEVER .. 8 ALWAYS); the CPU model of the tests.
int etr_vkn_light1_stencil_pass(uint32_t nvn_func, uint32_t ref, uint32_t mask, uint32_t s);
// host tests
void etr_vkn_light1_test_reset(int mode);
uint64_t etr_vkn_light1_stat(const char *name);
void etr_vkn_light1_test_result(const uint32_t *r);   // the words a =2 comparison is read as (the mock runs no shader)
void etr_vkn_light1_test_pso(VkPipeline (*fn)(const vkn_pso_key *k, const vkn_pso_src *s, int *built, uint64_t *ns));   // NULL = vkn_pso_get
#ifdef __cplusplus
}
#endif
#endif
