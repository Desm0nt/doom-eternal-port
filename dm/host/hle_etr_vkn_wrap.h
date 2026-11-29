// [ETERNAL route B 2.1 27.11] Our own draw wrappers: one call of ours per draw instead of the game's NVN sequence
// (docs/NATIVE_ROADMAP_2026-11-27.md step 2.1, audit Д2). main = main.raw of update v983040.
//
// The five engine draw wrappers are hooked at their first instruction (as the six state wrappers of hle_etr_vkn_state.c; the prologues
// are checked word for word at install, tools/etr_vkn_check.py proves them position independent with no branch into the patched
// window) and replaced by C twins (hle_etr_vkn_wrap.c: the disassembly line by line, inner W_BindUBOs 0x328ae24 / W_BindVB 0x328a46c
// included):
//   W_Draw_A   0x328abd4 (st, prog, geo, word, push16*)                         one direct draw, binds the program itself
//   W_Draw_B   0x328b0d0 (st, rec, P, params*, -, n, geo, -)                    n direct draws of a surface record (+ the six fwd_direct sites)
//   W_Draw_C   0x328b4c0 (st, rec, P, params*, -, n, geo, -, -, -, -, base)     the pre-pass loop 0x3313f20
//   W_DrawInd  0x328b898 (st, rec, P, params*, -, n, geo, -, ind, off, ib)      the shading loop 0x334cb80 (indirect)
//   W_DrawInd2 0x328bb84 (st, prog, geo, ind, off, ib, word, push16*)          one indirect draw, binds the program itself
// A twin writes the engine's cache exactly as the original (the 16 bytes at st+8, the block table st+0x308.., the vertex ranges
// st+0x270.., the program fields st+0x20 / 0x28 / 0x6d, the byte [cb+0x10]) and reads the two getters inline (pool_t.mem,
// vs_st.stride: what both our native and the HLE functions return). Per draw it makes ONE call: etr_vkn_draw_wrapped (hle_etr_vkn_draw.c:
// the 16-byte UpdateUniformBuffer + BindVertexBuffers + DrawElements / DrawElementsIndirect of that draw, one recorder lookup) when the
// game's NVN table cells of those entries hold the draw package's native functions; otherwise the same calls through the cells, in the
// original's order (DM_NVN_COUNT / _PROF / _TRACE thunks, another package's wrapper, the old path). BindUniformBuffers (once per
// wrapper call), BindProgram (A / Ind2) go through the cells; RB_GL_State and W_VB2 (A / Ind2) are called as the engine's code.
// nvnPrivate0's word non-zero (the Switch's direct method path; never in this port) -> the original runs.
// Thread-safe: no shared state but relaxed per-thread counters; every hook is per draw-wrapper call (parallel recording, src-parrec,
// calls the wrappers from several threads - each on its own context).
//
// DM_VK_NATIVE_WRAP (route B, DM_VK_NATIVE=1 only; read once at install):
//   1 (default)  the twins;
//   2            verify: the twin runs for real with a journal, then the ORIGINAL runs on a copy of the context with its command-buffer
//                calls journalled and swallowed (shims in the NVN table cells of the 8 entries the wrappers and W_VB2 call); journals
//                (entry, arguments, hash of the bytes pointed at; pointers into the context as offsets) and the cache bytes after are
//                compared; the getters' inline values against the cells; mismatches red, the first ones in full;
//   0            nothing patched (the engine's wrappers and the NVN entries, as before 2.1).
// Census "[vkn] wrap/10s (2.1)" when it changes: calls per wrapper, draws, one-call draws, NVN table calls the twins made, fallbacks,
// verify counts.
#ifndef DM_HLE_ETR_VKN_WRAP_H
#define DM_HLE_ETR_VKN_WRAP_H
#include <stdint.h>

enum { ETR_WR_A, ETR_WR_B, ETR_WR_C, ETR_WR_IND, ETR_WR_IND2, ETR_WR_N };
enum { ETR_WR_A_GLSTATE = 0x32899d4, ETR_WR_A_VB2 = 0x328a014 };   // engine functions the twins call as engine code

void etr_vkn_wrap_install(uint8_t *base, uint64_t size, uint64_t text_end);   // hle_etr_vkn.c, mode 1, after etr_vkn_draw_install
void etr_vkn_wrap_census(void);                                                 // the 10 s census thread
int etr_vkn_wrap_mode(void);                                                    // 0 / 1 / 2 (after install)

// counters (sums over threads): [k] calls of wrapper k (ETR_WR_*), then:
enum { ETR_WRC_DRAWS = ETR_WR_N, ETR_WRC_FUSED, ETR_WRC_TABLE, ETR_WRC_NP0, ETR_WRC_CMP, ETR_WRC_JBAD, ETR_WRC_CBAD, ETR_WRC_GBAD,
       ETR_WRC_DDRAW, ETR_WRC_DUBOS, ETR_WRC_DDCMP, ETR_WRC_DDBAD, ETR_WRC_N };   // [dl 28.11] DIRECTDRAW: draws / BindUniformBuffers written directly; =2 compared / apart
void etr_vkn_wrap_stats(uint64_t out[ETR_WRC_N]);

// host tests (not aarch64 ELF: nothing is patched; the test calls the hooks and sets what the device takes from the image)
void *etr_vkn_wrap_hook(int k);
void etr_vkn_wrap_set_original(int k, void *fn);
void etr_vkn_wrap_set_engine(void *glstate, void *vb2);
void etr_vkn_wrap_test_mode(uint8_t *base, int mode);   // the image base the twins read (cells, pools, globals) and DM_VK_NATIVE_WRAP
#endif
