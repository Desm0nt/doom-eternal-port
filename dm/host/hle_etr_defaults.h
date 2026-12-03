// [ETERNAL defaults 3.12] The player has no dm/env (owner rule: players never edit flags). Every key of our test env files
// (work/ab/play-fast44.env = the owner's games, work/ab/f36-base.env = the run base) is listed in hle_etr_defaults.c with what it does in
// this build (route B only: no translator, no HLE NVN), its category and the value the code takes when the key is unset:
//   а  checked behaviour: the code's default is our value (ETR_DEF_SAME: it already was; ETR_DEF_NEW: made the default 3.12, =0 / the old
//      value gives the old behaviour back)
//   б  diagnostics / census / logs / run tooling: off for the player, not carried over
//   в  obsolete: the translator (route A) or the old HLE NVN reads it, and neither is in this build - nothing to do
//   г  disputed: the owner decides (the reasons are in the row), not changed
// The parsers of the keys made default here are pure and inline (their readers call them, so a host test that links a reader alone needs
// nothing more): DM_ETERNAL_BINK (hle_args.c), DM_RENDER_ACQUIRE_MS (hle_svc.c), DM_GFX_LIGHTING_WARP32 (hle_etr_vkn_spv.cpp), DM_GAME_PATCH
// (loader.c), DM_FRAME_PACING and the descriptor-indexing feature route B's heap needs (android/vulkan_present.cpp).
// Check: dm/host/tests/etr_defaults_test.sh prints every key's effective value with an empty environment (the player: only the front end's
// own keys) and with our env files, and fails when a key of category а differs or a key of the env files has no row.
// At boot (etr_vkn_boot): "[defaults] ..." lines with the effective values, so a run with an empty dm/env can be compared with ours.
#ifndef DM_HLE_ETR_DEFAULTS_H
#define DM_HLE_ETR_DEFAULTS_H
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif

// DM_ETERNAL_BINK: 1 = Bink videos play (the boot video, level-start cinematics); unset = 1 since 3.12 (every run and game of the owner had
// =1 since 2.11; before: unset = bink_disable 1 + com_skipIntroVideo 1). "0" = the old default (videos skipped).
static inline int etr_def_bink(const char *v) { return !(v && *v == '0'); }
// DM_RENDER_ACQUIRE_MS: the time limit of the render-context acquire (hle_svc.c eternal_render_acquire_patch); 0 = the game's own wait,
// unpatched. Unset = 0 since 3.12 (every run since 2.11; the TELEPORTING deadlock it bounded is gone with DM_RENDER_HANDOFF_FIX, default on;
// on a timeout the caller went on as if the render thread had yielded). Before: unset = 2000.
static inline long etr_def_acquire_ms(const char *v) { return v && *v ? atol(v) : 0; }
// DM_GFX_LIGHTING_WARP32: the exact warp32 rewrite for the light-binning compute module 035b70bc3c9a5591 where the wide ballot did not take
// it (subgroup > 32, compute subgroup operations: Adreno; never on Mali 16 / 32-wide GPUs). Unset = 1 since 3.12 ("1" before), "0" = off.
static inline int etr_def_lighting_warp32(const char *v) { return !(v && *v == '0'); }
// DM_GAME_PATCH: the game-code patches by name (loader.c gp_patches). Unset = "fwd_direct" since 3.12 (every run: the six culled-list
// sites draw the full lists, so the pass-through culling GS leaves the pre-pass, 3.15 / 2.5 gsdead; not applied while route B's compute
// cull writes the records, DM_VK_NATIVE_CULL 1 / 2). "0" or "" = none (the old default).
static inline const char *etr_def_game_patch(const char *v) { return v ? v : "fwd_direct"; }
// DM_FRAME_PACING (android/vulkan_present.cpp namespace pace, VK_GOOGLE_display_timing where listed): ETR_PACING_FORCED = every present
// carries a present id / desired time (0 = none while no limit holds the frames) and the presented times come from the display;
// ETR_PACING_AUTO (the fps-limit 3.12 default) = only under the gear's frame rate limit; ETR_PACING_OFF = the extension stays off.
// Unset = FORCED since 3.12 (=1 in every run and game); "auto" or "" = AUTO; "0" = OFF.
enum { ETR_PACING_OFF = 0, ETR_PACING_FORCED = 1, ETR_PACING_AUTO = 2 };
static inline int etr_def_frame_pacing(const char *v) {
    if (!v) return ETR_PACING_FORCED;
    if (!*v || !strcmp(v, "auto")) return ETR_PACING_AUTO;
    return atoi(v) > 0 ? ETR_PACING_FORCED : ETR_PACING_OFF;
}
// descriptorBindingUpdateUnusedWhilePending: route B's texture / sampler heaps (dm/gfx/vkn/vkn_heap.c) are made with
// UPDATE_UNUSED_WHILE_PENDING whenever descriptor indexing is on, which needs this feature; before 3.12 only DM_GFX_PARTS=1 or
// DM_GFX_BINDLESS_HEAP=1 (the translator's switches, both in every env of ours) asked for it. 1 = ask for it (when the device has it).
static inline int etr_def_unused_pending(const char *parts, const char *heap, const char *native) {
    return (parts && atoi(parts) > 0) || (heap && atoi(heap) > 0) || (native && !strcmp(native, "1"));
}

// ---- the table of keys (hle_etr_defaults.c)
enum { ETR_DEF_SAME = 0, ETR_DEF_NEW = 1, ETR_DEF_DIAG = 2, ETR_DEF_OLD = 3, ETR_DEF_ASK = 4 };
typedef const char *(*etr_def_get)(const char *key, void *ctx);   // the value of a key (NULL = unset)
typedef struct {
    const char *key;
    int cat;                 // ETR_DEF_*
    const char *was;         // the code's default before 3.12 (unset)
    const char *what;        // what it does in this build / why this category
    void (*eff)(etr_def_get get, void *ctx, char *out, size_t n);   // the effective behaviour as text (equal text = equal behaviour)
} etr_def_row;
const etr_def_row *etr_def_rows(int *n);
const etr_def_row *etr_def_find(const char *key);
const char *etr_def_cat_name(int cat);       // "а (same)", "а (new)", "б", "в", "г"
// The effective value of a row with the values get gives; the front end's own keys (DM_VK_DRIVER, TU_DM_OPT, DM_PRESENT_MAX_HZ, the
// opmode pick) take the front end's defaults when get says unset.
void etr_def_effective(const etr_def_row *r, etr_def_get get, void *ctx, char *out, size_t n);
// "[defaults] ..." lines at boot (getenv): the category а values, then the keys of other categories the environment sets
void etr_defaults_log(void);

#ifdef __cplusplus
}
#endif
#endif
