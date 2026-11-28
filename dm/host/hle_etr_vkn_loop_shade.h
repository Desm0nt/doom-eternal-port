// [ETERNAL route B 2.4 28.11] Our own surface loops of the shading pass instead of the engine's (docs/NATIVE_ROADMAP_2026-11-27.md
// step 2.4, audit Д3). main = main.raw of update v983040.
//
// What the image does (work/re-native, capstone; the loop body is in the header of hle_etr_vkn_loop_shade.c): RB_DrawModelSurfaces
// 0x334cb80 (the job 0x326c720) walks three lists of 32-byte entries under [arg+0xc8] - L1 (+0, count +0x80000) and L2 (+0x100010,
// count +0x180010) in chunk 0 only, L3 (+0x80008, count +0x100008) the chunked one (its range code 0x334ceb4 is PARREC's) - each with one
// of two copies of the loop chosen by the byte [[arg+8]+0x29]: 0 = "Q" (per model a CPU occlusion query: ring slot of 0x788a888,
// ResetCounter, the slot into the model table [arg+0x118]+0x201f8, the end 0x3302870 at the next model; a chunk of L3 starts past the
// model of the record before it and runs on over the model it ends in), else "N" (none). Byte [[arg+8]+8] != 0 skips all six.
// Per surface: the word ctx+0x6b8, the view slot (ctx+0x6bc / +0x410), the draw entry (12 bytes, 4 direct tables or a per-index one),
// on a program change the bind 0x328a7fc, the 16 bytes, then W_Draw_B 0x328b0d0 after SetRenderEnable(1) (occlusion slot 0x4000) or
// W_DrawInd 0x328b898 (20-byte indirect record of the slot) after SetRenderEnableConditional(1, [0x76a2978] + 32 slot); after the list
// SetRenderEnable(1) (+ the last model's query end).
//
// What we do (DM_VK_NATIVE_OWNLOOP_SHADE, route B DM_VK_NATIVE=1 only; read once at install):
//   1 (default)  the first 4 words of each of the six loop heads jump to a trampoline that calls ours on the host stack (the range of L3
//                as the range code left it: PARREC's chunks run ours too), the loop in C with the same reads and writes, the 2.1 twins of
//                W_Draw_B / W_DrawInd called directly (etr_vkn_wrap_draw_b / _ind; the engine's own at DM_VK_NATIVE_WRAP=0), the bind
//                0x328a7fc and the query end 0x3302870 as engine code, the counter / condition entries through the game's NVN cells;
//                then on to the list's continuation (0x334ce84 / 0x334ceb0 / 0x334cf00). The engine's debug print (cvar
//                [[0x78d07c0]+8] != 0) -> the game's loop.
//   2            verify: ours on a copy of the context with a journal (ring slots and the model table not touched: journalled), then the
//                GAME'S loop in place on a second copy (the frame's st / command-buffer slots pointed at it); its W_Draw_B / W_DrawInd
//                (wrap.c's hooks), 0x328a7fc (2.2's / 2.3's hook or ours), 0x3302870 (hooked) and the three cells (shims) journal and
//                swallow; its ring slots are real (=2 spends two a model). At the loop's exit block (six more patches) the journals
//                (query slots by their order), the two copies and the model table are compared, then ours runs for real.
//   0            nothing patched.
// Census "[vkn] loop shade (2.4)/10s" when it changes.
#ifndef DM_HLE_ETR_VKN_LOOP_SHADE_H
#define DM_HLE_ETR_VKN_LOOP_SHADE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { ETR_LS_L1Q, ETR_LS_L2Q, ETR_LS_L3Q, ETR_LS_L1N, ETR_LS_L2N, ETR_LS_L3N, ETR_LS_W };
int etr_vkn_lshd_install(uint8_t *base, uint64_t size, uint64_t text_end);   // hle_etr_vkn.c, mode 1, after the 2.3 install
void etr_vkn_lshd_census(void);
int etr_vkn_lshd_mode(void);
// the trampolines' targets (host stack). entry: 0 = done (to the continuation), 1 = run the game's loop, else the context copy the game's
// loop runs on (=2); fsp = the function's sp. exit (=2): -> the context for x25
uint64_t etr_vkn_lshd_entry(uint8_t *ctx, uint8_t *arg, uint32_t w, int32_t s, int32_t e, uint8_t *fsp);
uint64_t etr_vkn_lshd_exit(uint8_t *x25, uint32_t w, uint64_t x27, uint64_t x28, uint8_t *fsp);
// the hooks' capture points at =2: 1 = a call of the game's loop under verify, journalled and swallowed (a[] = x0..x7, the 4 stack slots)
int etr_vkn_lshd_cap_draw(int ind, const uint64_t a[12]);
int etr_vkn_lshd_cap_prog(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3);

typedef struct etr_lshd_ops {
    void (*draw)(int ind, uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7,
                 uint64_t s0, uint32_t s1, uint64_t s2);   // ind 0: W_Draw_B (s0..s2 = 0), 1: W_DrawInd (indirect buffer, offset, index buffer)
    void (*prog)(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3);
    void (*reset)(void *cb, int k);
    void (*ren)(void *cb, int k);
    void (*renc)(void *cb, int k, uint64_t addr);
    void (*flush)(uint8_t *ctx, int64_t ring);
    int virt;   // 1: the ring and the model table untouched (verify's journal run): allocations journalled, indices by order
} etr_lshd_ops;
// the loop (w = ETR_LS_*) with its exit block; s / e: L3's range (L1 / L2: the whole list)
void etr_vkn_lshd_run(const etr_lshd_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int32_t s, int32_t e);
// the same without the exit block: the last model's query state out (host tests: a stand-in of the game's loop before the exit stub)
void etr_vkn_lshd_run_body(const etr_lshd_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int32_t s, int32_t e, uint64_t *pend, int64_t *ring);
const etr_lshd_ops *etr_vkn_lshd_cap_ops(void);   // the callees as the game's loop reaches them under verify
// counters: [0..5] loop calls per w, then:
enum { ETR_LSC_SURF = ETR_LS_W, ETR_LSC_B, ETR_LSC_IND, ETR_LSC_PROG, ETR_LSC_QUERY, ETR_LSC_GAME, ETR_LSC_CMP, ETR_LSC_JBAD, ETR_LSC_CBAD,
       ETR_LSC_TBAD, ETR_LSC_SKIP, ETR_LSC_FULL, ETR_LSC_N };   // [cull4 28.11] FULL: W_DrawInd surfaces drawn as W_Draw_B by the cull's safety latch
void etr_vkn_lshd_stats(uint64_t out[ETR_LSC_N]);
// host tests: the image base, the mode, the real callees (NULL = the device's)
void etr_vkn_lshd_test_set(uint8_t *base, int mode, const etr_lshd_ops *real);
void etr_vkn_lshd_test_fwd(int on);   // [2.4b] the loader's fwd_direct as the image words would say (all six loops)
// the trampoline / stub words for a page at `at` (host tests print them); off[0..5] heads, [6..11] exits (word indexes); -> words written
int etr_vkn_lshd_build(uint32_t *out, uint64_t at, uint64_t base, uint64_t stub_entry, uint64_t stub_exit, uint32_t off[12]);
#ifdef __cplusplus
}
#endif
#endif
