// [ETERNAL route B] Package 3.7 (docs/NATIVE_PLAN_2026-11-25.md stage 3 table row 3.7): the 16 bytes per draw as push constants.
// The SPIR-V rewrite of a graphics module (hle_etr_vkn_pc16.c) and the push-constant layout the draws use (hle_etr_vkn_draw.c).
#ifndef DM_HLE_ETR_VKN_PC16_H
#define DM_HLE_ETR_VKN_PC16_H
#include <stddef.h>
#include <stdint.h>

// The push-constant range of every graphics program layout at DM_VK_NATIVE_PC16=1: VS | FS, bytes 0..31. The vertex stage's block 8
// reads bytes 0..15, the fragment stage's bytes 16..31 (each stage gets the 16 bytes ITS slot-8 binding names; the engine binds the
// same buffer to both, W_UBOtab 0x328c070 / 0x328c098, but the draw does not rely on that). Other stages reading block 8 (geometry,
// tessellation: none in the pack) keep the uniform block.
enum { ETR_PC16_BYTES = 32, ETR_PC16_VS_OFF = 0, ETR_PC16_FS_OFF = 16 };

enum {
    ETR_PC16_W_NONE, ETR_PC16_W_MALFORMED, ETR_PC16_W_VERSION, ETR_PC16_W_MANYVAR, ETR_PC16_W_TYPE, ETR_PC16_W_USE, ETR_PC16_W_CHAIN,
    ETR_PC16_W_LOADUSE, ETR_PC16_W_PUSHEXISTS, ETR_PC16_W_STAGE, ETR_PC16_W_N
};
typedef struct {
    int why;             // ETR_PC16_W_* of a refusal (-1)
    uint32_t moved;      // access chains of row 0 (constant) moved to the push-constant block
    uint32_t selects;    // loads through a chain of a dynamic row: row 0 from the push constants, any other row from the block (OpSelect)
    uint32_t kept;       // access chains of a constant row > 0 (stay on the block)
    int ubo_left;        // 1 = the block is still read (dynamic / other rows): its binding stays, bound to the game's memory itself
} etr_vkn_pc16_res;

// The block of `binding` (a Uniform variable { vec4 data[N]; } - the translator's constant buffer) becomes a push-constant block
// { vec4 } at byte `pc_offset` for row 0: chains V[0][0][c] -> P[0][c]; a load through V[0][i][c] with i not constant ->
// select(i == 0, P[0][c], V[0][i][c]); a block left without readers is removed (its variable and decorations).
// 1 = rewritten (*w / *n replaced, malloc'ed), 0 = the module has no block at `binding` or does not read it, -1 = refused (res->why).
int etr_vkn_pc16_rewrite(uint32_t **w, size_t *n, uint32_t binding, uint32_t pc_offset, etr_vkn_pc16_res *res);
const char *etr_vkn_pc16_why(int why);
#endif
