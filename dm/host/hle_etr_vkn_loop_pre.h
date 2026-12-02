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
//
// [5.14 30.11] DM_VK_NATIVE_PREORDER (roadmap 5.14; at OWNLOOP_PRE=1 only - the 2.3 verify compares against the game's order):
//   1 (default)  a call's records are drawn by program: grouped by what picks the Vulkan pipeline (the program, the vertex format of the
//                bind in force, the view-slot validity, an occlusion slot or not), the groups in the order they first appear, each in the
//                engine's order. The engine's per-record results are kept: the view slot, ctx+0x6b8 as the engine's order gives it at
//                that draw, the binding the engine would have in force; at the end ctx+0x6b8 / +0x6bc and the bound program as the
//                engine's order leaves them. Exact for depth when every draw of the call is one depth class "min" (LESS / LEQUAL with
//                writes) or "max", stencil off, no colour (the order of a min over samples does not matter); the "в" writer / query of a
//                bracket may then differ only where two surfaces have exactly the same depth (the SORT=3 rule: a visible surface keeps
//                its flag). Each draw of a checked call reports its class from the draw path (etr_vkn_lpre_po_class); a kind (A / B / C)
//                is grouped only after DM_VK_NATIVE_PREORDER_PROBE (30) clean checked calls in the engine's order, and goes back to the
//                engine's order for good at the first call with a draw of another class (red line). [5.5f.12 2.12] (review 14) The
//                class is decided BEFORE a call is recorded: pass 1 predicts every draw's class from what the draw path will see - the state
//                word of the binding in force (W_VtxLayout writes ctx+0x128 = the bound program's word [P]; before the call's first bind:
//                ctx+0x128 as it is) and the colour targets ctx+0x140 (etr_vkn_sort_class, mode 3) - and a call with a draw predicted not
//                "min" / "max", or with both, is drawn in the engine's order (counted; the kind stays on). The draws still report their
//                class: one predicted fine that is not (a fragment stage writing storage - not predicted -, a word other than the model's)
//                turns the kind off for good as before (red: "mispredicted"); calls predicted bad whose draws all report fine (the model
//                wrong the safe way) switch the prediction of that kind off after 16 (red line; then as before 5.5f.12). A call where two records share an
//                occlusion slot and grouping would change which comes last (the later bracket decides the slot's predicate, as the
//                Switch's last report) is drawn in the engine's order.
//   2            verify: the engine's order, every draw's class checked, the grouping counted (pipeline-key changes engine -> grouped).
//   0            the engine's order.
// Census "[vkn] loop pre [5.14]/10s".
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
// [5.14 30.11] the grouping: checked calls, grouped calls, surfaces grouped, probation calls, pipeline-key changes in the engine's order /
// grouped, draws checked, order-dependent draws, end rebinds, calls with too many groups (> 64: the engine's order), no memory, calls
// left in the engine's order because a shared occlusion slot's last bracket would change (the later report decides the predicate)
// [5.5f.12] calls kept in the engine's order by the class prediction, draws whose reported class differed from the prediction
enum { ETR_PO_CALLS, ETR_PO_GROUPED, ETR_PO_SURF, ETR_PO_PROBE, ETR_PO_CH_ENG, ETR_PO_CH_GRP, ETR_PO_CHECKED, ETR_PO_BAD, ETR_PO_REBIND, ETR_PO_MANY, ETR_PO_NOMEM, ETR_PO_SLOT,
       ETR_PO_PRED, ETR_PO_MISPRED, ETR_PO_N };
void etr_vkn_lpre_po_stats(uint64_t out[ETR_PO_N]);
int etr_vkn_lpre_po_on(void);            // hle_etr_vkn_draw.c: 1 = this thread draws a checked loop call now (report each draw's class)
void etr_vkn_lpre_po_class(int cls);     // its ETR_SORT_C_* (hle_etr_vkn_sort.h etr_vkn_sort_class, mode 3)
void etr_vkn_lpre_test_preorder(int mode, uint32_t probe);   // host tests: the mode and the probation, the kinds' verdicts forgotten
// host tests: the image base, the mode, the real callees (NULL = the device's)
void etr_vkn_lpre_test_set(uint8_t *base, int mode, const etr_lpre_ops *real);
// the trampoline / stub words for a page at `at` (host tests print them for a disassembly check); -> words written
int etr_vkn_lpre_build(uint32_t *out, uint64_t at, uint64_t base, uint64_t stub_entry, uint64_t stub_exit, uint32_t off[6]);
#ifdef __cplusplus
}
#endif
#endif
