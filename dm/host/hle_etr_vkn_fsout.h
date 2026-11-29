// [ETERNAL route B 5.3 30.11] Draws whose fragment stage writes colour targets the pass does not have (docs/NATIVE_ROADMAP_2026-11-27.md,
// stage 5, row 5.3). Found by the s50-12 run: "r_deferred 0" typed on a loaded level switches the game's pass setup at once (OPAQUE gets
// one colour target + one, the full-screen light 4d47d50a is gone, the composite 8cf3c350 comes in), but every entity keeps the programs
// the game picked when it built the entity's draw records (main+0x3331e4c reads r_deferred at +0x3332688 and stores the program per pass;
// the records are rebuilt only for entities marked changed, main+0x3334efc) - so the G-buffer programs (665dc837 ..., five outputs) keep
// drawing into the forward pass's two targets: their albedo lands in the lit colour, the white / bleached walls and black edges of the
// s50-12 frames. Vulkan drops the writes to missing attachments (no fault, no validation error), so nothing else in the log showed it.
// This census counts such draws by context and names the first programs: on the base (r_deferred 1) and with r_deferred 0 set before
// the level loads (DM_ETR_FORWARD=1, hle_args.c / hle_eternal_ui.c) OPAQUE must show none.
//
// DM_VK_NATIVE_FSOUT: 1 (default) = count; the line "[vkn] fsout [5.3]" every 10 s only when some draw was counted (red when OPAQUE /
// EMISSIVE_BLEND have them); 0 = nothing (no SPIR-V scan, no compare). One compare per draw with an own fragment stage.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// The colour output locations a fragment module writes, as a bit mask (bit L = an Output variable decorated Location L, L < 32;
// an array output covers its length when the length is a constant the module declares). Built-ins (FragDepth, SampleMask) are not
// colour outputs. 0 = none / not a module.
uint32_t etr_vkn_fsout_mask(const uint32_t *w, size_t n);
void etr_vkn_fsout_install(void);   // reads DM_VK_NATIVE_FSOUT once (later calls do nothing)
int etr_vkn_fsout_on(void);
// A draw of context ctx (0..12) whose program's fragment key is fs_key, its outputs out_mask, the pass's colour target count nrt
// (the engine's ctx+0x140). Counted when out_mask has a bit at or above nrt.
void etr_vkn_fsout_note(int ctx, uint64_t fs_key, uint32_t out_mask, uint32_t nrt);
uint64_t etr_vkn_fsout_count(int ctx);   // draws counted in ctx since start (-1 = all contexts)
void etr_vkn_fsout_census(void);         // the 10 s line (hle_etr_vkn_draw.c's census)
void etr_vkn_fsout_test_set(int on);     // host tests: the switch after the install, counters cleared

#ifdef __cplusplus
}
#endif
