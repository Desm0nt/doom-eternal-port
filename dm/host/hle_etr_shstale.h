// [ETERNAL shad 3.12] Far shadow levels updated less often - by the engine's own throttle (hle_etr_shstale.c has the RE and the rule).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { ETR_SHSTALE_SPOT_N = 5, ETR_SHSTALE_SUN_N = 4 };   // r_shadowMaxStaleFrames: per mip of spot / point lights; r_shadowParallelMaxStaleFrames: per sun cascade
enum { ETR_SHSTALE_GAME = 0, ETR_SHSTALE_PARITY = 1, ETR_SHSTALE_STRONG = 2, ETR_SHSTALE_LIST = 3 };

typedef struct {
    int mode;                                                  // ETR_SHSTALE_*
    int spot[ETR_SHSTALE_SPOT_N], sun[ETR_SHSTALE_SUN_N];      // LIST: the lists (also what the command line sets)
    int ab_s;                                                  // DM_ETR_SHSTALE_AB: > 0 = the rule on / off every ab_s seconds (an A/B inside one play)
} etr_shstale_cfg;

// DM_ETR_SHSTALE (unset = 1) and DM_ETR_SHSTALE_AB parsed (pure: the strings are passed in)
void etr_shstale_parse(const char *mode, const char *ab, etr_shstale_cfg *c);
// The rule (pure): the stale frames a level may wait at frame rate fps, never fewer than the game's own (base). PARITY: as often in real
// time as the Switch docked build (30 fps with the game's 0,0,1,2,2 / 0,0,1,2) and never less often; STRONG: PARITY + 1 for every level but
// the nearest; GAME: base; LIST: the list (or base where base is higher). Level 0 (the nearest / biggest shadows) is never made staler.
void etr_shstale_rule(const etr_shstale_cfg *c, double fps, const int *base, const int *sw, int n, int *out);
// The command line (hle_args.c): "+set r_shadowMaxStaleFrames <list>" and the sun's - always written (archive cvar: a saved config
// could carry another value); GAME / PARITY / STRONG write the game's own values (the rule is applied live), LIST its list.
void etr_shstale_args(void (*add)(const char *));
// Once a frame on the game main thread (hle_eternal_ui.c dm_eternal_frame_hook)
void etr_shstale_tick(void);
// tests: the same tick with the clock given and the image (base, size) given
void etr_shstale_tick_at(int64_t now_ns, uint8_t *base, size_t size);
void etr_shstale_test_reset(void);
int etr_shstale_test_state(int *spot, int *sun, int *on, uint64_t *writes, uint64_t *reparses);
