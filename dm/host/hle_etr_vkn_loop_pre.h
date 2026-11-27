// [ETERNAL route B 2.3 27.11] Our own surface loop of the pre-pass instead of the engine's (docs/NATIVE_ROADMAP_2026-11-27.md step 2.3,
// audit Д3). main = main.raw of update v983040.
//
// What the image does (work/re-native, capstone; the loop body is in the header of hle_etr_vkn_loop_pre.c): RB_Draw_3313f20 has three
// copies of one surface loop, each over its own list of 32-byte records under arg+0x68 (A +0x280030 the chunked list, B +0x200028 and
// C +0x300038 in chunk 0 only, each after its own SetRenderTargets / viewport / scissor). Per surface: the view slot (ctx+0x6bc / +0x410),
// on a program change the program + vertex-state bind 0x328a7fc, the 16 bytes, the word ctx+0x6b8, then W_Draw_C 0x328b4c0, bracketed by
// ResetCounter / ReportCounter(*(0x76a2978) + slot * 32) when the record has an occlusion slot. W_Draw_C is called from these six sites
// only.
//
// What we do (DM_VK_NATIVE_OWNLOOP_PRE, route B DM_VK_NATIVE=1 only; read once at install):
//   1 (default)  the first 4 words of each loop head (0x3314834 / 0x3314b6c / 0x3314e8c) jump to a trampoline that calls ours on the
//                host stack: the range (A: etr_vkn_parrec_range when PARREC is on, so the chunks split as before; else the image's
//                [n i, n (i + 1)) clamp; B / C: the whole list), then the loop in C: the same reads and writes, the 2.1 twin of W_Draw_C
//                called directly (etr_vkn_wrap_draw_c: no hook entry, no stack marshalling per surface; the engine's own W_Draw_C when
//                DM_VK_NATIVE_WRAP=0), the bind 0x328a7fc as engine code, the counters through the game's NVN cells (the natives with
//                DM_VK_NATIVE_DIRECT); back to the loop's exit. Chunks (PARREC) run ours too: each chunk's call gets its range there.
//   2            verify: per loop call ours runs on a copy of the context with its calls journalled and swallowed, then the GAME'S loop
//                runs in place on a second copy (the trampoline enters it after its range code, with that range): W_Draw_C (wrap.c's
//                hook), 0x328a7fc (hooked at its first instruction) and the two counter cells (shims) journal and swallow its calls;
//                at the loop's exit (three more patches) the journals (callee, arguments; pointers into the copies as offsets: the
//                context pointer artifact of 2.1's verify) and the two copies are compared, then ours runs for real. Needs the 2.1 hooks
//                (else runs as 1).
//   0            nothing patched (the engine's loops).
// Census "[vkn] loop pre (2.3)/10s" when it changes.
#ifndef DM_HLE_ETR_VKN_LOOP_PRE_H
#define DM_HLE_ETR_VKN_LOOP_PRE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int etr_vkn_lpre_install(uint8_t *base, uint64_t size, uint64_t text_end);   // hle_etr_vkn.c, mode 1, after the wrap (2.1) and parrec installs
void etr_vkn_lpre_census(void);
int etr_vkn_lpre_mode(void);
// the trampolines' targets (host stack). entry: 0 = done (to the loop's exit), else the block the trampoline enters the game's loop with
uint64_t etr_vkn_lpre_entry(uint8_t *job, uint8_t *arg, uint8_t *ctx, uint32_t i, uint32_t w);
uint64_t etr_vkn_lpre_exit(uint8_t *x22, uint32_t w);   // -> the context for x22 (the real one after a verified reference run)
// wrap.c's W_Draw_C hook at =2: 1 = a call of the game's loop under verify, journalled and swallowed (a[] = x0..x7, the 4 stack slots)
int etr_vkn_lpre_cap_drawc(const uint64_t a[12]);

// the loop's callees (the real ones on the device; the tests give their own)
typedef struct etr_lpre_ops {
    void (*drawc)(uint8_t *st, const uint8_t *rec, const uint8_t *P, const uint8_t *par, int32_t n, const uint8_t *geo, uint64_t x7, uint32_t base);
    void (*prog)(uint8_t *st, const uint8_t *P, const void *fmt, uint64_t x3);
    void (*reset)(void *cb, int k);
    void (*report)(void *cb, int k, uint64_t addr);
} etr_lpre_ops;
// the loop body itself (w 0 A / 1 B / 2 C) over [s, e)
void etr_vkn_lpre_run(const etr_lpre_ops *o, int w, uint8_t *ctx, const uint8_t *arg, int64_t s, int64_t e);
// the callees the game's loop reaches under verify, as ops (the host test's stand-in "game loop" calls them)
const etr_lpre_ops *etr_vkn_lpre_cap_ops(void);
// counters: [0..2] loop calls A, B, C; [3] surfaces, [4] program binds, [5] counter pairs, [6] verify compared, [7] journal apart,
// [8] context apart, [9] verify skipped (no memory / not armed)
enum { ETR_LP_A, ETR_LP_B, ETR_LP_C, ETR_LP_SURF, ETR_LP_PROG, ETR_LP_CNT, ETR_LP_CMP, ETR_LP_JBAD, ETR_LP_CBAD, ETR_LP_SKIP, ETR_LP_N };
void etr_vkn_lpre_stats(uint64_t out[ETR_LP_N]);
// host tests: the image base, the mode, the real callees (NULL = the device's)
void etr_vkn_lpre_test_set(uint8_t *base, int mode, const etr_lpre_ops *real);
// the trampoline / stub words for a page at `at` (host tests print them for a disassembly check); -> words written
int etr_vkn_lpre_build(uint32_t *out, uint64_t at, uint64_t base, uint64_t stub_entry, uint64_t stub_exit, uint32_t off[6]);
#ifdef __cplusplus
}
#endif
#endif
