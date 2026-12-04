// [DOOM] Command line for the game (nn::os::GetHostArgc / GetHostArgv). id Tech 6 parses "+set <cvar> <value>" from it at
// startup, which is how options reach the renderer without patching code:
//   DM_DOOM_RES=<0.5..1>   3D render fraction (rs_forceFractionX / Y): the game renders the 3D view at that fraction of
//                          1280x720 and upscales it itself (with its TAA); the UI stays at full resolution. 0.75 = 960x540.
//   DM_DOOM_DRS=1          keep DOOM's dynamic resolution (rs_enable) on; default off (+set rs_enable 0).
//   DM_DOOM_GEOMCULL=1     keep DOOM's triangle culling (default off: it drops visible triangles on our GPU path).
//   DM_DOOM_ADAPTIVE_TICK=0  keep the fixed 30 Hz game tic (default: adaptive tick, game time follows real frame time).
//   DM_DOOM_TICK_MIN / DM_DOOM_TICK_MAX  adaptive tick Hz range (default 30 / 60).
//   DM_DOOM_ARGS="..."     extra arguments, space separated, appended verbatim (e.g. "+set rs_showResolutionChanges 1").
#include "hle.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef DM_GAME_DOOM
static char *g_argv[128];   // ~60 used by the defaults below (sticks + tick cvars), room for DM_DOOM_ARGS
static int g_argc = -1;

static void add(const char *s) { if (g_argc < 127) g_argv[g_argc++] = strdup(s); }

#ifdef DM_GAME_ETERNAL
#include "hle_etr_vkn_tick.h"   // [ETERNAL route B, owner 26.11] etr_vkn_tick_range: the adaptive tick range at DM_VK_NATIVE=1 uncapped
#include "hle_etr_shstale.h"    // [shad 3.12] etr_shstale_args
#include "hle_etr_wide.h"        // [wide 3.12] dm_etr_wide_args
#include "hle_etr_defaults.h"    // [defaults 3.12] etr_def_bink
// [ETERNAL ui2] Which 3D scale the game renders at. Inputs: the gear menu's scale (DM_DOOM_RES, 0.67..0.85; unset = 100%), its DRS checkbox
// (DM_DOOM_DRS=1), and the developer overrides in dm/env: DM_ETERNAL_RES=<0.25..1> (a fixed scale) and DM_ETERNAL_DRS=0/1.
//   DRS: DM_ETERNAL_DRS when set, else the checkbox.
//   Fixed scale (the DOOM 2016 rule): none while the DRS is on (the DRS decides inside the mode's limits; before, DM_ETERNAL_RES=1 in
//   dm/env pinned the scale and silently disabled the DRS checkbox); with the DRS off the gear's pick, else DM_ETERNAL_RES.
void dm_eternal_res_policy(float *forced, int *drs_on) {
    static int done; static float f; static int d;
    if (!done) {
        const char *ui = getenv("DM_DOOM_RES"), *env = getenv("DM_ETERNAL_RES"), *ed = getenv("DM_ETERNAL_DRS"), *dd = getenv("DM_DOOM_DRS");
        int tick = dd && atoi(dd);
        d = ed && *ed ? *ed != '0' : tick;
        double fu = ui && *ui ? atof(ui) : 0, fe = env && *env ? atof(env) : 0;
        // As DOOM 2016 (SWITCHES DM_DOOM_RES): while the DRS is on it decides (no fixed scale); off, the gear's scale, else the env override.
        if (d) f = 0;
        else if (fu > 0 && fu < 0.999) f = (float)fu;
        else if (fe > 0) f = (float)fe;
        else f = 0;
        if (f > 0) { if (f < 0.25f) f = 0.25f; if (f > 1) f = 1; }
        if (f > 0) LOG("[res] 3D scale fixed at %.3f (rs_forceResolution; the game clamps it to the mode's maximum) (gear scale %s, gear DRS %d, DM_ETERNAL_RES %s, DM_ETERNAL_DRS %s)",
                       f, ui ? ui : "-", tick, env ? env : "-", ed ? ed : "-");
        else LOG("[res] 3D scale: %s (gear scale %s, gear DRS %d, DM_ETERNAL_RES %s, DM_ETERNAL_DRS %s)", d ? "the game's DRS (per-mode limits)" : "1.0 docked, the handheld budget handheld",
                 ui ? ui : "-", tick, env ? env : "-", ed ? ed : "-");
        done = 1;
    }
    *forced = f; *drs_on = d;
}
// [5.3 30.11] DM_ETR_FORWARD=1: the game's own forward path (r_deferred 0: the light inside the material programs, one colour target
// + one, no G-buffer and no full-screen light pass) from the start; 0 (the default until the owner accepts the side-by-side frames) = as
// before (the game ends up with r_deferred 1). It must be set before a level builds its entities: the game picks each entity's programs
// when it builds the entity's draw records (main+0x3331e4c, the flag at +0x3332688) and keeps them, while the pass setup reads r_deferred
// every frame (+0x3281920, +0x3313640) - "r_deferred 0" on a loaded level gave G-buffer programs in the forward pass (s50-12: white,
// bleached walls, black edges). Here: "+set r_deferred 0" on the command line; hle_eternal_ui.c holds the value at 0 every frame (whatever
// sets it to 1 at the start: no .cfg of the RomFS, no code but the constructor names it) and logs it.
int dm_etr_forward(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_ETR_FORWARD"); v = e && *e == '1'; }
    return v;
}
#endif
static void build(void) {
    if (g_argc >= 0) return;
    g_argc = 0; add("doom");
#ifndef DM_GAME_ETERNAL   // [ETERNAL] the DOOM (2016) cvar presets below are unverified on id Tech 7: Eternal gets only DM_DOOM_ARGS for now
    const char *res = getenv("DM_DOOM_RES");
    if (res && *res) {
        double f = atof(res);
        if (f >= 0.25 && f <= 1.0) {
            char v[32]; snprintf(v, sizeof v, "%.3f", f);
            add("+set"); add("rs_forceFractionX"); add(v);
            add("+set"); add("rs_forceFractionY"); add(v);
        }
    }
    // DOOM's own dynamic resolution (rs_enable) reacts to the GPU time it measures; with correct timestamps it now scales the 3D view
    // down on this GPU. Off unless DM_DOOM_DRS=1 (a fixed DM_DOOM_RES fraction is the explicit way to trade sharpness for speed).
    const char *drs = getenv("DM_DOOM_DRS");
    if (!(drs && atoi(drs)) && !(res && *res)) { add("+set"); add("rs_enable"); add("0"); }
    // Linear sticks for the on-screen controls (DM_DOOM_LINEAR_STICKS=0 keeps the game's response): DOOM defaults to a 0.35 dead
    // zone (joy_deadZone, joy_nxDefaultDeadzone), a power curve, a look slew limit (joy_dampenLook with joy_deltaPerMSLook 0.003 per ms,
    // ~330 ms to full tilt), edge acceleration (+40% past 0.9) and stick smoothing. With these off the right stick's tilt is the turn
    // rate, so the touch look (DoomPadView feeds a finger's displacement as tilt x time) turns "a finger offset" into "a view angle",
    // independent of the swipe speed. Aim assist stays as the game sets it. On a controller change idNXJoystick copies
    // joy_nxDefaultDeadzone into joy_deadZone and joy_nxDefaultJoystickCurve into joy_gammaLook (the curve: 0 linear, 1 squared,
    // 2 power; main+0x1f2c800), so those defaults are set too.
    const char *lin = getenv("DM_DOOM_LINEAR_STICKS");
    if (!(lin && *lin == '0')) {
        static const char *const sets[][2] = {{"joy_deadZone", "0"}, {"joy_nxDefaultDeadzone", "0"}, {"joy_nxProDeadzone", "0"},
            {"joy_powerScale", "1"}, {"joy_gammaLook", "0"}, {"joy_nxDefaultJoystickCurve", "0"}, {"joy_dampenLook", "0"}, {"joy_deltaPerMSLook", "1000"},
            {"joy_edgeAccelerationScalar", "0"}, {"joy_mergedDeadZoneAngle", "0"},
            {"joy_smoothingEnabled", "0"}};
        for (unsigned i = 0; i < sizeof sets / sizeof sets[0]; i++) { add("+set"); add(sets[i][0]); add(sets[i][1]); }
    }
    // DOOM's triangle culling (r_geometryCulling / r_smallTriangleCulling: the geometry shader of the depth pre-pass) drops visible
    // triangles here -- black holes in models (28.10, owner's play test: almost gone with both off, ~1 fps / ~1 ms GPU cost). Off
    // until that shader runs correctly; DM_DOOM_GEOMCULL=1 keeps the game's culling.
    const char *gc = getenv("DM_DOOM_GEOMCULL");
    if (!(gc && atoi(gc))) { add("+set"); add("r_geometryCulling"); add("0"); add("+set"); add("r_smallTriangleCulling"); add("0"); }
    // Game speed vs our frame rate (work/research/game_speed.md). The game frame loop (update main 0x1ecfa80 / 0x1ed0f00) runs
    // with com_fixedTic 1 (registered default "1"): residual time is zeroed and exactly one game frame of 1000/gameHz ms runs per
    // render frame, gameHz pinned to 30 (0x1f2b630). On the Switch render = 30 fps (present interval 2), so that is real time; we
    // present every 60 Hz beat, so at 45-60 fps the game ran 1.5-2x fast (and at 15 fps 0.5x). com_fixedTic 0 does not help above
    // 30 fps: the residual loop always runs >= 1 game frame per render frame, it only adds catch-up frames. The engine's own fix is
    // the adaptive tick inside the fixedTic branch: com_adaptiveTick 1 + com_adaptiveTickImmediateMode 1 (0x1ecf940) measures the
    // real render frame time each frame (Sys_Microseconds, i.e. our GetSystemTick), clamps it to [1/MaxHz, 1/MinHz] and sets
    // gameHz = ceil(1e6 / us), carrying the rounding error -- one game frame per render frame, each as long as the frame took.
    // The Switch shipped MinHz = MaxHz = 30 (adaptive in name only). Applies in gameplay (game state 6 with allowHzChange set by
    // the map); menus keep the fixed 30 Hz tic. DM_DOOM_ADAPTIVE_TICK=0 keeps the original fixed 30 Hz behaviour;
    // DM_DOOM_TICK_MIN / DM_DOOM_TICK_MAX set the Hz range (default 30..60: our pacing caps presents at 60; below 30 fps the game
    // slows down as on the Switch rather than running untested sub-30 Hz tics).
    const char *adt = getenv("DM_DOOM_ADAPTIVE_TICK");
    if (!(adt && *adt == '0')) {
        const char *mn = getenv("DM_DOOM_TICK_MIN"), *mx = getenv("DM_DOOM_TICK_MAX");
        int lo = mn && *mn ? atoi(mn) : 30, hi = mx && *mx ? atoi(mx) : 60;
        if (lo < 10) lo = 10; if (hi > 240) hi = 240; if (hi < lo) hi = lo;
        char vl[16], vh[16]; snprintf(vl, sizeof vl, "%d", lo); snprintf(vh, sizeof vh, "%d", hi);
        add("+set"); add("com_fixedTic"); add("1");   // the adaptive branch lives inside the fixedTic branch
        add("+set"); add("com_adaptiveTick"); add("1");
        add("+set"); add("com_adaptiveTickImmediateMode"); add("1");
        add("+set"); add("com_adaptiveTickMinHz"); add(vl);
        add("+set"); add("com_adaptiveTickMaxHz"); add(vh);
    }
    // Aim assist on the single-player methods (hle_hid.c DM_AA_STRENGTH, default 1): with aa_DESIGN_override 1 its base values are the
    // weapon's SP aim assist data (work/research/aim_assist.md section 8). DM_AA_STRENGTH=0 keeps the game's (weak) MP-method assist.
    const char *aas = getenv("DM_AA_STRENGTH");
    if (!(aas && atof(aas) <= 0)) { add("+set"); add("aa_DESIGN_override"); add("1"); }
#else
    // [ETERNAL] Bink reads through its I/O thread / the stream file cache deadlocked the video job (the render thread waits a job that
    // waits a Bink frame: boot video "Initializing renderSystem media", level-start cinematics after "Press A"); synchronous reads
    // play it (LDPlayer: 1026 frames of the boot sequence). DM_ETERNAL_INTRO=0 skips the boot video.
    add("+set"); add("bink_useIOThreadForBinkIO"); add("0"); add("+set"); add("bink_useStreamIo"); add("0");
    // Still open on the phone: the video job waits the "video ready" event that the render thread's no-work handoff (main+0x32930ec,
    // vtable 0x65b0088 slot 0x180) has just cleared, while the render thread waits that job list. Until it is fixed, Bink is off
    // (bink_disable 1: boot video and level-start cinematics skipped, the game goes on); DM_ETERNAL_BINK=1 plays videos again.
    // [defaults 3.12] videos on by default (hle_etr_defaults.h etr_def_bink: =1 in every run and game of the owner since 2.11, the videos
    // played); DM_ETERNAL_BINK=0 skips them as before.
    { if (!etr_def_bink(getenv("DM_ETERNAL_BINK"))) { add("+set"); add("bink_disable"); add("1"); add("+set"); add("com_skipIntroVideo"); add("1"); } }
    { const char *iv = getenv("DM_ETERNAL_INTRO"); if (iv && *iv == '0') { add("+set"); add("com_skipIntroVideo"); add("1"); } }
    // [ETERNAL, as the DOOM 2016 port's adaptive tick] Game speed vs our frame rate: Eternal registers com_fixedTic 1 and
    // com_adaptiveTick 1 with com_adaptiveTickMinHz 15 / MaxHz 30 (main+0xcae190..0xcae238). One game frame runs per render frame,
    // no longer than 1/MaxHz: the Switch presents at interval 2 (30 fps), we present every 60 Hz beat, so above 30 fps the game
    // would run up to 2x fast (DOOM: 1.5-2x at 45-60 fps). MaxHz 60 + ImmediateMode (game frame = measured render frame time) keeps
    // real time up to our 60 fps cap; MinHz stays Eternal's 15 (below 15 fps the game slows down as on the Switch).
    // DM_ETERNAL_ADAPTIVE_TICK=0 keeps the game's values; DM_ETERNAL_TICK_MIN / DM_ETERNAL_TICK_MAX set the range.
    // [ETERNAL route B, owner 26.11: no frame cap, game speed by real time] DM_VK_NATIVE=1 runs uncapped (DM_VK_NATIVE_PACE=0): MaxHz 1000,
    // the PC build's value, so one game frame lasts as long as its render frame at any frame rate (MaxHz 60 ran the game 1.25-2x fast at
    // 75-120 fps, fast28); hle_etr_vkn_tick.c etr_vkn_tick_range has the rule and the evidence. =0 / =2 keep 15..60 (clamp 240) exactly.
    { const char *adt = getenv("DM_ETERNAL_ADAPTIVE_TICK");
      if (!(adt && *adt == '0')) {
          int lo, hi; etr_vkn_tick_range(getenv("DM_VK_NATIVE"), getenv("DM_VK_NATIVE_PACE"), getenv("DM_VK_NATIVE_REALTIME"),
                                         getenv("DM_ETERNAL_TICK_MIN"), getenv("DM_ETERNAL_TICK_MAX"), &lo, &hi);
          static char vl[16], vh[16]; snprintf(vl, sizeof vl, "%d", lo); snprintf(vh, sizeof vh, "%d", hi);
          add("+set"); add("com_fixedTic"); add("1"); add("+set"); add("com_adaptiveTick"); add("1");
          add("+set"); add("com_adaptiveTickImmediateMode"); add("1");
          add("+set"); add("com_adaptiveTickMinHz"); add(vl); add("+set"); add("com_adaptiveTickMaxHz"); add(vh);
      } }
    // [ETERNAL, as the DOOM 2016 port's linear sticks] The on-screen look stick (DoomPadView) feeds a finger's displacement as tilt:
    // the game's dead zone, response curve, look slew limit, edge acceleration and smoothing made it sluggish. The same cvars exist
    // in Eternal (the curve is joy_nxDefaultCurve / joy_nxProCurve there). DM_DOOM_LINEAR_STICKS=0 keeps the game's response.
    { const char *lin = getenv("DM_DOOM_LINEAR_STICKS");
      if (!(lin && *lin == '0')) {
          static const char *const sets[][2] = {{"joy_deadZone", "0"}, {"joy_nxDefaultDeadzone", "0"}, {"joy_nxProDeadzone", "0"},
              {"joy_powerScale", "1"}, {"joy_gammaLook", "0"}, {"joy_nxDefaultCurve", "0"}, {"joy_nxProCurve", "0"}, {"joy_dampenLook", "0"},
              {"joy_deltaPerMSLook", "1000"}, {"joy_edgeAccelerationScalar", "0"}, {"joy_mergedDeadZoneAngle", "0"}, {"joy_smoothingEnabled", "0"}};
          for (size_t i = 0; i < sizeof sets / sizeof *sets; i++) { add("+set"); add(sets[i][0]); add(sets[i][1]); }
      } }
    // [ETERNAL, as DOOM 2016's DM_AA_STRENGTH] Aim assist on the single-player methods: aa_DESIGN_override 1 copies the weapon's SP aim
    // assist data into the aa_DESIGN_* cvars (main+0x23dfcd4, the same mechanism as 2016); hle_eternal_ui.c then turns the MP methods off
    // and holds those values x DM_AA_STRENGTH. DM_AA_STRENGTH=0 keeps the game's (weak) MP-method assist.
    { const char *e = getenv("DM_AA_STRENGTH"); if (!(e && *e && atof(e) <= 0)) { add("+set"); add("aa_DESIGN_override"); add("1"); } }
    // [ETERNAL] 3D resolution (dm_eternal_res_policy above; hle_eternal_ui.c has the renderer's rule): a fixed scale -> rs_forceResolution
    // (clamped by the game to the mode's maximum), else the DRS checkbox decides rs_enable; with the DRS off the handheld scale follows the
    // operation mode live (hle_eternal_ui.c).
    { float forced; int drs_on; dm_eternal_res_policy(&forced, &drs_on);
      if (forced > 0) { static char rv[16]; snprintf(rv, sizeof rv, "%.3f", forced); add("+set"); add("rs_forceResolution"); add(rv); }
      if (!drs_on) { add("+set"); add("rs_enable"); add("0"); } }   // also with a fixed scale: the game keeps rs_enable in its saved config
    if (dm_etr_forward()) { add("+set"); add("r_deferred"); add("0"); }   // [5.3 30.11] DM_ETR_FORWARD=1 (above)
    etr_shstale_args(add);   // [shad 3.12] the shadow update throttle, always set (archive cvar); DM_ETR_SHSTALE in hle_etr_shstale.c
    dm_etr_wide_args(add);   // [wide 3.12] r_lodModeWidth 1.5 W at a Hor+ output W x 720 (hle_etr_wide.c; DM_ETERNAL_WIDE_LOD=0: not set)
    // [lang 4.12] The game's language by its own cvar sys_lang (main.raw holds the names english / french / german / italian / japanese /
    // polish / portuguese / russian / spanish / latin_spanish; the RomFS carries these ten). nn::oe::GetDesiredLanguage (hle_oe.c) only knows
    // the Switch's codes, and the Switch has no Polish, so the cvar is set from DM_LANG (the gear's pick, else the system's language) for
    // every language. A language the game lacks keeps the game's own choice (no cvar). DM_ETERNAL_SYS_LANG=<name> sets the cvar directly.
    { const char *forced = getenv("DM_ETERNAL_SYS_LANG"), *tag = getenv("DM_LANG"), *name = NULL;
      if (forced && *forced) name = forced;
      else if (tag && *tag) {
          char l[4] = {0}; size_t k = strcspn(tag, "-_"); if (k > 3) k = 3; memcpy(l, tag, k);
          for (int i = 0; l[i]; i++) l[i] = (char)(l[i] | 0x20);
          const char *rest = tag + strcspn(tag, "-_");
          if (!strcmp(l, "en")) name = "english";
          else if (!strcmp(l, "fr")) name = "french";
          else if (!strcmp(l, "de")) name = "german";
          else if (!strcmp(l, "it")) name = "italian";
          else if (!strcmp(l, "ja")) name = "japanese";
          else if (!strcmp(l, "pl")) name = "polish";
          else if (!strcmp(l, "pt")) name = "portuguese";   // the RomFS has Brazilian Portuguese only
          else if (!strcmp(l, "ru")) name = "russian";
          else if (!strcmp(l, "es")) name = rest[0] && !strstr(rest, "ES") ? "latin_spanish" : "spanish";   // es-419 / es-MX / es-US ...
      }
      if (name) { static char nv[24]; snprintf(nv, sizeof nv, "%s", name); add("+set"); add("sys_lang"); add(nv); LOG("[lang] sys_lang %s (DM_LANG %s)", nv, tag ? tag : "unset"); } }
#endif
    const char *extra = getenv("DM_DOOM_ARGS");
    if (extra && *extra) {
        char *copy = strdup(extra), *save = NULL;
        for (char *t = strtok_r(copy, " ", &save); t; t = strtok_r(NULL, " ", &save)) add(t);
        free(copy);
    }
    g_argv[g_argc] = NULL;
    char line[2048]; int at = 0;
    for (int i = 0; i < g_argc && at < (int)sizeof line - 2; i++) at += snprintf(line + at, sizeof line - at, "%s%s", i ? " " : "", g_argv[i]);
    LOG("命令行 | command line: %s", line);
}

HLE_FORCE("_ZN2nn2os11GetHostArgcEv", "命令行：DM_DOOM_RES / DM_DOOM_ARGS 变成 id Tech 的 +set 参数", int, h_os_GetHostArgc, void) { build(); return g_argc; }
HLE_FORCE("_ZN2nn2os11GetHostArgvEv", "命令行：与 GetHostArgc 配对", char **, h_os_GetHostArgv, void) { build(); return g_argv; }
#endif
