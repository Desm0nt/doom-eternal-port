// [ETERNAL route B 5.3а 30.11] The input-attachment variant of a full-screen fragment module (docs/NATIVE_ROADMAP_2026-11-27.md 5.3а,
// docs/STAGE5_3A_HANDOFF.md "subpasses"): the building block of the G-buffer -> light subpass merge. NOT wired into the draw path yet (the merge
// itself waits for the frame reorder of the handoff); the host test proves it on the live light 4d47d50a08522a1c and on a fixture.
//
// What it does: every texelFetch(lod 0) of a combined 2D sampled image at set 0 / binding in[i].binding whose coordinate is PROVEN to be the
// fragment's own pixel becomes subpassLoad of a new input attachment variable (Dim SubpassData, the same set / binding, InputAttachmentIndex
// in[i].index); the old variable and its decorations go. Anything else that touches such a variable (a sample, a gather, a size query, a fetch
// at another texel, a second use of the loaded image) refuses the whole module: nothing is rewritten.
//
// The proof of "own pixel" (the translator's form: ivec2(F(int(trunc(gl_FragCoord.x / s)), k, 0), F(int(trunc(gl_FragCoord.y / s)), k, 1))
// with s = support._m5[0] and F the texel-scale helper: support._m5[1 + k] == 1.0 ? x : scaled x) is a small symbolic evaluation of the
// coordinate's slice:
//   - a function-local variable stored exactly once in its function is the value it was stored (the translator's register variables);
//   - a load of the support block's member 5 (any index) is 1.0: route B writes 1.0 to all 73 render scales (hle_etr_vkn_draw.c support_of,
//     the support binding of the bundle); a load of gl_FragCoord.x / .y is FRAG(axis);
//   - FRAG / 1.0 = FRAG, trunc(FRAG) = PIX (gl_FragCoord is the pixel centre, or a sample inside the pixel), int(PIX) = PIXI;
//   - a call is executed path by path with its parameters bound to the caller's values (branches on proven constants only), its return
//     value is the call's: the helper returns its first parameter when the scale it loads is 1.0;
//   - ivec2(PIXI(0), PIXI(1)) is OWN. Any operand the evaluation cannot settle = not proven (the module is refused).
// What the run time must still hold for the variant to be exact (the merge's job, not this file's): the support block bound at
// support_binding is route B's (scales 1.0); the input attachment IS the texture the descriptor would have named (the same image, level 0,
// the attachment's view); the pass is single-sampled.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct etr_onchip_in { uint32_t binding, index; } etr_onchip_in;   // set 0 binding -> InputAttachmentIndex
enum { ETR_OCS_OK, ETR_OCS_BADSPV, ETR_OCS_NOVAR, ETR_OCS_VARTYPE, ETR_OCS_USE, ETR_OCS_COORD, ETR_OCS_OPERANDS, ETR_OCS_NOFRAG, ETR_OCS_NOMEM, ETR_OCS_N };
const char *etr_vkn_onchip_spv_why(int why);
extern size_t etr_vkn_onchip_spv_at;   // the word offset of the instruction the last refusal names (diagnostics; 0 = none)
// The rewrite. w / n: a fragment module (SPIR-V words). Returns the new word count and *out (malloc'ed; free() it), or 0 with *why set
// (*out NULL). fetches (may be NULL): the texelFetch instructions rewritten, per entry of in (nin entries).
size_t etr_vkn_onchip_spv(const uint32_t *w, size_t n, const etr_onchip_in *in, uint32_t nin, uint32_t support_binding, uint32_t **out, int *why, uint32_t *fetches);

#ifdef __cplusplus
}
#endif
