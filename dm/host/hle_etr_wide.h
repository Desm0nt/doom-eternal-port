// [ETERNAL wide 3.12] Hor+ output for 20:9 and narrower screens (4:3 / 16:10 / foldables): the game renders W x 720 instead of 1280 x 720.
// The RE and the rule live in hle_etr_wide.c; this header is the pure part (host test dm/host/tests/etr_wide_test.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { ETR_WIDE_169 = 0, ETR_WIDE_AUTO = 1, ETR_WIDE_FIXED = 2 };   // what the width was picked from
enum { ETR_WIDE_H = 720, ETR_WIDE_MIN = 720, ETR_WIDE_AUTO_MIN = 960, ETR_WIDE_MAX = 2160, ETR_WIDE_ALIGN = 8 };

// The output width at height 720 (pure). aspect = DM_ETERNAL_ASPECT (NULL / "" = auto, the default: the new behaviour is on):
//   auto            the screen's aspect (sw x sh, either orientation: the long side is the width); unknown screen -> 1280; within 5 % of
//                   16:9 -> 1280 (a 16:9 phone whose view lost a few pixels to a bar); clamped to [960 (4:3), 2160 (3:1)]
//   16:9 / 0        1280 (the Switch's output; "=0" = the old behaviour)
//   4:3             960
//   <a>:<b> / a/b   720 x a / b, clamped to [720, 2160]
//   <width>         a width >= 720 (rounded, clamped)
// game_res = DM_GAME_RES "<w>x<h>" (a developer override of the screen, as front_game_res; only its aspect is used) or NULL.
// The result is a multiple of 8 (the game's half / quarter / eighth targets stay whole). *choice = ETR_WIDE_*; *bad = 1: aspect not understood (auto).
unsigned etr_wide_pick(const char *aspect, const char *game_res, int sw, int sh, int *choice, int *bad);
// r_lodModeWidth for an output width (pure): the game's LOD jobs (main+0x33223f0 / +0x3322e10) scale their thresholds by
// r_lodModeWidth * 0.5 / tan(fovX / 2), and Hor+ widens fovX at the same vertical FOV; 1920 * W / 1280 keeps k (= the Switch's choice
// at the same vertical FOV, i.e. at the same pixel size of an object) for any W. 1280 -> 1920 (the game's default).
int etr_wide_lod_mode_width(unsigned w);
// MB added to the application pool reported to the game for a wider output (pure): the screen-sized targets grow with W
// (ETR_WIDE_RT_MB = an upper estimate of their size at 1280 x 720), rounded up to 16 MB; 0 at or below 1280.
enum { ETR_WIDE_RT_MB = 192 };
int etr_wide_pool_add_mb(unsigned w);

// The code sites (update main, v983040; work/wide-re): the window init and the display mode getter, with the words they must hold.
enum { ETR_WIDE_SITE_INIT = 0x32af3f0, ETR_WIDE_SITE_MODE = 0x3293d68 };
// The new instruction word for a site (pure): INIT "mov x9, #W" (the movk of the height after it stays), MODE "mov w8, #W".
uint32_t etr_wide_word(int site_mode, unsigned w);
// Checks the words around both sites in an image (base, size); 1 = the expected build.
int etr_wide_check(const uint8_t *base, size_t size);

// ---- the module (hle_etr_wide.c)
unsigned dm_etr_wide_w(void);            // the output width in effect (1280 = the original), cached; pure computation from env + screen
int dm_etr_wide_patched(void);           // 1 = the game's code was patched to dm_etr_wide_w() (eternal_runtime_patches)
int dm_etr_wide_pool_add(void);          // hle_svc.c app_pool(): MB to add (0 when not patched / not wider)
void dm_etr_wide_patch(uint8_t *base, size_t size);   // hle_svc.c eternal_runtime_patches: the two sites (after load, before the game runs)
void dm_etr_wide_args(void (*add)(const char *));   // hle_args.c: "+set r_lodModeWidth <n>" (DM_ETERNAL_WIDE_LOD=0: not set)
