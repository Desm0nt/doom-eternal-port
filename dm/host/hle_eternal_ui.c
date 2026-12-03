// [ETERNAL ui2] Front-end facing game state of DOOM Eternal (update main, the same build as hle_hid.c's touch look): the 3D resolution policy
// that follows the Switch operation mode live, and the aim assist gates (log + force). Game cvars are touched only through their value
// fields, after their static idCVar object is checked by name (+0x30); another executable is never written.
//
// idCVar (id Tech 7): static 0x78-byte objects; +0x00 -> value block (+0x00 string, +0x08 int, +0x0c float), +0x30 name. Readers do
// adrp/ldr of the object's +0 and then ldr +8 / +0xc every frame, so writing the value block takes effect at the next read.
//
// Resolution (main+0x3276a54.., the renderer's resolution scale, once a frame): rs_forceResolution > 0 -> scale = clamp(force, 0.1, the
// mode's maximum: rs_maximumResolutionScale_Docked 1.0 / _Handheld 0.72); else rs_enable 0 (and rs_debug 0) -> scale 1.0 in either mode;
// else the DRS between the mode's minimum and maximum. The scale picks one of 81 levels (main+0x65b1358) for the 3D targets; UI and the
// final image stay at the output size. Policy (hle_args.c dm_eternal_res_policy, DOOM 2016's rule): DRS on -> the DRS decides; DRS off ->
// the gear's scale (DM_DOOM_RES) or the developer override DM_ETERNAL_RES is forced at boot (+set) and stays; with neither, docked renders at 1.0 (the owner's
// docked quality) and handheld - the "light mode" - at DM_ETERNAL_HANDHELD_RES (default 0.72 = the Switch's handheld maximum), written
// here whenever the operation mode changes (nativeSetOpmode), as the Switch drops the handheld game to its handheld budget. DRS on: the
// game's own limits per mode, nothing written.
//
// Aim assist (RE, update main): idPlayerAimAssist::Update main+0x2553294 (object = player + 0x30e00) runs only when g_setting_aim_assist
// (0x6948038; 0 off, 1 on, 2 joystick only) and in_joystick (0x7d26418) are non-zero, then needs the weapon's aim assist data; its friction
// (+0x38) scales the look sensitivity in idPlayer::GetInputSettings (main+0x23dca80) only while usercmdGen GetUseAimAssist (vtable +0xb8:
// byte +0xa94) is set. GetUsercmd sets that byte when the right stick is off centre (main+0x2c2227c) and clears it on every usercmd with a
// gyro turn (main+0x2c1ff6c) -- with motion aiming on, the phone gyroscope's noise turned every usercmd into a gyro turn (Eternal's
// joy_sixAxisNXThreshold is 0; a Joy-Con's zero-drift filter gives exact zeros at rest), so the assist dropped out as soon as the right stick
// rested. hle_hid.c now filters the phone's rate like Horizon's zero-drift mode (DM_GYRO_DEADBAND). Here:
//   every change of the gates is logged ("[aa] gates: ..."); DM_AA_LOG=1 adds a line a second (share of npad reads with useAimAssist /
//   joystickInUse set, the usercmdGen look scale range: friction shows as a dip below the base);
//   DM_AIM_ASSIST_FORCE=1 keeps g_setting_aim_assist / in_joystick on and useAimAssist set at every npad read (diagnosis: a game-side gate).
#include "hle.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef DM_GAME_ETERNAL
static uint8_t *g_b; static size_t g_sz;
static int ptr_ok(uint64_t p) { return p > 0x10000 && p < (1ull << 48) && !(p & 7); }
static int base_ok(void) {
    if (!g_b) for (int m = 0; m < g_nmod; m++) if (!strcmp(g_mod[m].name, "main")) { g_sz = g_mod[m].size; g_b = g_mod[m].base; }
    return g_b != NULL;
}
enum { CV_RS_FORCE, CV_RS_ENABLE, CV_AA_SETTING, CV_IN_JOY, CV_MP_FRICTION, CV_MP_ADHESION, CV_MARK_INACTIVE,
       CV_AA_OVERRIDE, CV_FMIN, CV_FMAX, CV_FMINZ, CV_FMAXZ, CV_ADH, CV_ADHZ, CV_FRAD, CV_ARAD, CV_RS_DROP_TH, CV_RS_RAISE_TH,
       CV_R_DEFERRED, CV_R_CTB, CV_R_CTBR, CV_R_SKIPDECALS, CV_N };   // [5.1 29.11] the frame scheme's cvars (only read: render_cvars_watch)
static const struct { uint32_t off; const char *name; } k_cv[CV_N] = {
    {0x78d9d20, "rs_forceResolution"}, {0x78d9c50, "rs_enable"}, {0x6948038, "g_setting_aim_assist"}, {0x7d26418, "in_joystick"},
    {0x69bfb10, "aa_useMPFriction"}, {0x69bfa20, "aa_useMPAdhesion"}, {0x6a15618, "in_MarkJoystickInactiveOnMouseInput"},
    {0x69bf5e8, "aa_DESIGN_override"}, {0x69bf750, "aa_DESIGN_FrictionMultiplierMin"}, {0x69bf7c8, "aa_DESIGN_FrictionMultiplierMax"},
    {0x69bf840, "aa_DESIGN_FrictionMultiplierMinZoom"}, {0x69bf8b8, "aa_DESIGN_FrictionMultiplierMaxZoom"},
    {0x69bf660, "aa_DESIGN_AdhesionContributionPctMax"}, {0x69bf6d8, "aa_DESIGN_AdhesionContributionPctMaxZoom"},
    {0x69bf930, "aa_DESIGN_FrictionOptimalRadius"}, {0x69bf9a8, "aa_DESIGN_AdhesionOptimalRadius"},
    {0x78da350, "rs_dropThreshold"}, {0x78da3c8, "rs_raiseThreshold"},
    {0x769dfa0, "r_deferred"}, {0x78dd2b8, "r_combinedTileBinning"}, {0x78dd3a8, "r_combinedTileBinningResolve"}, {0x769a2d0, "r_skipDecals"}};
// The value block of cvar i, NULL until the object is constructed (or when this is another executable: then never again).
static uint8_t *cv(int i) {
    static int bad[CV_N];
    if (bad[i] || !base_ok() || k_cv[i].off + 0x78u > g_sz) return NULL;
    uint8_t *o = g_b + k_cv[i].off;
    const char *nm = *(const char *const *)(o + 0x30); uint64_t v = *(const uint64_t *)o;
    if (!ptr_ok((uint64_t)(uintptr_t)nm & ~7ull) || !ptr_ok(v)) return NULL;   // not constructed yet
    if (strcmp(nm, k_cv[i].name)) { bad[i] = 1; LOG("[eternal-ui] cvar %s not at main+%#x (another build): left alone", k_cv[i].name, k_cv[i].off); return NULL; }
    return (uint8_t *)(uintptr_t)v;
}
static int cv_i(int i, int def) { uint8_t *p = cv(i); return p ? *(const int32_t *)(p + 8) : def; }
static float cv_f(int i, float def) { uint8_t *p = cv(i); return p ? *(const float *)(p + 0xc) : def; }
static void cv_set(int i, float v) { uint8_t *p = cv(i); if (p) { *(int32_t *)(p + 8) = (int32_t)v; *(float *)(p + 0xc) = v; } }

// ---- resolution policy, live with the operation mode
void dm_eternal_res_policy(float *forced, int *drs_on);   // hle_args.c
// [ETERNAL ui2] The gear's DRS checkbox, live as DOOM 2016's (JNI nativeGetDrs / nativeSetDrs / nativeSetDrsFps): -1 = the boot policy.
static _Atomic int g_drs_want = -1, g_drs_fps = -1;
int dm_eternal_drs_get(void) { return cv(CV_RS_ENABLE) ? cv_i(CV_RS_ENABLE, 0) != 0 : -1; }
int dm_eternal_drs_set(int on) { atomic_store(&g_drs_want, on != 0); return 1; }
void dm_eternal_drs_fps(int fps) { atomic_store(&g_drs_fps, fps); }
static void res_sync(void) {
    static int last_mode = -1, last_drs = -1; static float last_w = -1;
    float forced; int drs; dm_eternal_res_policy(&forced, &drs);
    int want = atomic_load(&g_drs_want);
    if (want >= 0) {   // the gear switched the DRS: rs_enable follows (re-applied when the game rewrites it)
        drs = want;
        if (cv(CV_RS_ENABLE) && cv_i(CV_RS_ENABLE, -1) != want) { cv_set(CV_RS_ENABLE, (float)want); LOG("[drs] gear: rs_enable -> %d", want); }
    }
    else if (!drs && cv(CV_RS_ENABLE) && cv_i(CV_RS_ENABLE, 0) != 0) { cv_set(CV_RS_ENABLE, 0.f); LOG("[drs] boot policy off: rs_enable from the saved config -> 0"); }
    int m = dm_opmode();
    if (m == last_mode && drs == last_drs && last_w >= 0) return;
    if (!cv(CV_RS_FORCE)) return;   // not constructed yet: next frame
    static float hh = -1; if (hh < 0) { const char *e = getenv("DM_ETERNAL_HANDHELD_RES"); hh = e && *e ? (float)atof(e) : 0.72f; if (hh < 0) hh = 0; if (hh > 1) hh = 1; }
    // DOOM 2016's rule: DRS on -> no fixed scale (the DRS decides inside the mode's limits); off -> the fixed scale, else 1.0 docked /
    // the handheld budget handheld (0 = not forced: with rs_enable 0 the game renders 1.0)
    float w = drs ? 0 : forced > 0 ? forced : m ? 0 : hh;
    cv_set(CV_RS_FORCE, w);
    LOG("[res] %s, %s: rs_forceResolution %.2f (%s)", m ? "docked" : "handheld", drs ? "DRS on" : "DRS off", w,
        drs ? "the DRS decides" : w > 0 ? (forced > 0 ? "the picked fixed scale" : "the handheld budget") : "full 1.0");
    last_mode = m; last_drs = drs; last_w = w;
}

// ---- aim assist gates
enum { UG_OBJ = 0x6f415d8, UG_VT = 0x6599fa8, UG_USE_AA = 0xa94, UG_JOY_IN_USE = 0xa96, UG_LOOK_SCALE = 0x924 };
static uint8_t *ucmdgen(void) {
    if (!base_ok() || UG_OBJ + 0xac0u > g_sz) return NULL;
    uint8_t *o = g_b + UG_OBJ;
    return *(const uint64_t *)o == (uint64_t)(uintptr_t)(g_b + UG_VT) ? o : NULL;   // constructed (vtable in place)
}
static void aa_gates_log(void) {
    static int last[5] = {-9, -9, -9, -9, -9}, n;
    int v[5] = {cv_i(CV_AA_SETTING, -1), cv_i(CV_IN_JOY, -1), cv_i(CV_MP_FRICTION, -1), cv_i(CV_MP_ADHESION, -1), cv_i(CV_MARK_INACTIVE, -1)};
    if (!memcmp(v, last, sizeof v) || n >= 40) return;
    memcpy(last, v, sizeof v); n++;
    LOG("[aa] gates: g_setting_aim_assist %d (0 off, 1 on, 2 joystick only), in_joystick %d, aa_useMPFriction %d, aa_useMPAdhesion %d, "
        "in_MarkJoystickInactiveOnMouseInput %d -> %s", v[0], v[1], v[2], v[3], v[4], v[0] > 0 && v[1] > 0 ? "aim assist can run" : "aim assist OFF (a game gate)");
}
// [as DOOM 2016, BUGS_AND_FIXES 27 "РАБОТАЕТ!!1"] DM_AA_STRENGTH=<s> (default 1, gear menu): the game defaults to the MP friction /
// adhesion methods (aa_useMPFriction / aa_useMPAdhesion "1"), whose friction floor comes from the weapon decl and barely slows the aim;
// the SP methods read the aa_DESIGN_* values. hle_args.c passes +set aa_DESIGN_override 1, so the weapon's SP values are copied into
// the aa_DESIGN_* cvars (main+0x23dfcd4) the first time a weapon's assist data is fetched; here the MP methods are switched off at every
// npad read, the copied values are captured once (first non-zero, or after ~1 min of reads: then defaults) and held scaled by s
// (missing / zero values take 0.35 / 0.6 friction, 0.6 / 0.8 adhesion, radius 160, as 2016). 0 = the game's MP-method assist.
static void aa_strength(void) {
    static float str = -1, base[8]; static int phase;
    if (str < 0) { const char *e = getenv("DM_AA_STRENGTH"); str = e && *e ? (float)atof(e) : 1; if (!(str > 0)) str = 0; if (str > 4) str = 4;
                   LOG("[aa] strength %.2f: %s", str, str > 0 ? "SP friction / adhesion methods with the weapon's aa_DESIGN_* values scaled (as DOOM 2016)" : "the game's MP methods"); }
    if (str <= 0 || !cv(CV_MP_FRICTION) || !cv(CV_FMAX)) return;
    cv_set(CV_MP_FRICTION, 0); cv_set(CV_MP_ADHESION, 0);
    if (cv_i(CV_AA_OVERRIDE, 1) == 0) cv_set(CV_AA_OVERRIDE, 1);   // value only: the copy needs the +set (modified flag)
    static const int k[8] = {CV_FMIN, CV_FMAX, CV_FMINZ, CV_FMAXZ, CV_ADH, CV_ADHZ, CV_FRAD, CV_ARAD};
    static const float def[8] = {0.35f, 0.6f, 0.35f, 0.6f, 0.6f, 0.8f, 160, 160};
    if (phase < 3600) { phase++; if (cv_f(CV_FMIN, 0) > 0 || cv_f(CV_FMAX, 0) > 0 || cv_f(CV_ADH, 0) > 0) phase = 3600; }
    if (phase == 3600) {
        for (int i = 0; i < 8; i++) { float v = cv_f(k[i], 0); base[i] = v > 0 ? v : def[i]; }
        phase = 3601;
        LOG("[aa] strength: base friction min/max %.2f/%.2f zoom %.2f/%.2f, adhesion %.2f/%.2f, radius %.0f/%.0f (x %.2f)", base[0], base[1], base[2], base[3], base[4], base[5], base[6], base[7], str);
    }
    if (phase == 3601) for (int i = 0; i < 8; i++) cv_set(k[i], i < 6 ? fminf(base[i] * str, i < 4 ? 0.95f : 1.0f) : base[i] * (str > 1 ? sqrtf(str) : 1));
}
// The npad read (hle_hid.c GetNpadState, inside GetUsercmd's joystick poll): before the game decides useAimAssist for this usercmd.
void dm_eternal_npad_hook(void) {
    static int force = -1, log = -1;
    if (force < 0) { const char *e = getenv("DM_AIM_ASSIST_FORCE"); force = e && atoi(e) > 0; e = getenv("DM_AA_LOG"); log = e && atoi(e) > 0;
                     if (force) LOG("[aa] DM_AIM_ASSIST_FORCE=1: g_setting_aim_assist / in_joystick kept on, useAimAssist set at every npad read"); }
    aa_gates_log();
    uint8_t *ug = ucmdgen(); if (!ug) return;
    aa_strength();
    if (force) {
        if (cv_i(CV_AA_SETTING, 1) == 0) cv_set(CV_AA_SETTING, 1);
        if (cv_i(CV_IN_JOY, 1) == 0) cv_set(CV_IN_JOY, 1);
        ug[UG_USE_AA] = 1;
    }
    if (log) {   // what the previous usercmd left
        static unsigned polls, use, joy; static float smin = 1e9f, smax = -1e9f; static uint64_t t0;
        polls++; use += ug[UG_USE_AA] != 0; joy += ug[UG_JOY_IN_USE] != 0;
        float s = *(const float *)(ug + UG_LOOK_SCALE); if (s < smin) smin = s; if (s > smax) smax = s;
        uint64_t t = now_ns() / 1000000000ull;
        if (t != t0) { if (t0 && polls) LOG("[aa] last second: %u npad reads, useAimAssist %u, joystickInUse %u, look scale %.3f..%.3f (friction = the dip below the base)",
                                         polls, use, joy, smin, smax);
                       polls = use = joy = 0; smin = 1e9f; smax = -1e9f; t0 = t; }
    }
}
// The game main thread fetching system notifications (hle_oe.c TryPopNotificationMessage): once a frame, between frames.
// [as DOOM 2016's DM_DOOM_DRS_FPS] DRS target: Eternal drops above rs_dropThreshold x budget and raises below rs_raiseThreshold x budget,
// budget = main+0x65b149c (33.3 ms; 50 in the game's 20 fps mode). While rs_enable != 0 the thresholds are set so the target is
// DM_DOOM_DRS_FPS (default 60, 2016's gear default; 30 / 45 / 60): drop = (1000 / fps) / budget, raise = 0.945 x drop (2016's ratio);
// re-applied when the game rewrites them. The GPU time the controller sees is our GPU busy time (xbg_game.cpp DM_GFX_TS_BUSY: the
// counter report timestamps exclude GPU idle between our submissions -- 2016's "our GPU time" fed to the controller).
// DM_DOOM_DRS_FPS=0: the game's thresholds (a 30 fps target).
// [as DOOM 2016's DM_DOOM_DRS_GPUBOUND, r6b/r6c] CPU-bound check: the controller only knows "GPU time vs drop / raise", so at a CPU-bound
// spot (device 04.11: 42 fps, frame 24 ms, GPU 16.6 ms, target 60) it cut the 3D scale hard for nothing -- the frame is set by the CPU.
// From the frame statistics (hle_nvn.c dm_frame_stats: mean frame ms and GPU busy ms over the last 0.5 s): idle = frame - GPU; bound=cpu
// when idle > max(2 ms, 15 % of the frame), back to gpu when idle < max(1 ms, 8 %), at least 0.5 s between flips. While cpu the thresholds
// are raised out of reach (drop 4.0 / raise 3.9 x budget: GPU time is always "below raise"), so the DRS climbs back to full and holds,
// as 2016 reporting min(GPU, 0.97 x raise). DM_DOOM_DRS_GPUBOUND=0: never cpu. (2016's "does lowering help" fit is not ported.)
// Default target 45 fps (DM_DOOM_DRS_FPS / gear 30 / 45 / 60): this phone rarely reaches 60 in heavy scenes.
// [fps 29.11] Route B's GPU number was the sum of the recordings that kept their own buffer: every P3-split recording (pre-pass, shading) was
// left out, 7.4 of 27.8 ms (work/ab/s34-1-new.log), so idle looked like 21 ms and the mode said cpu while the GPU set the frame; now the
// union of all recordings (vkn_mprof.c). And the frame's CPU time (dm_frame_stats_n [4], hle_etr_vkn_frame.c) guards it: a GPU at least as
// busy as the CPU is never "cpu-bound", whatever the idle says.
void dm_frame_stats_n(float *out, int n);
static void drs_target(void) {
    static int fps0 = -1, gb = -1;
    if (fps0 < 0) { const char *e = getenv("DM_DOOM_DRS_FPS"); fps0 = e && *e ? atoi(e) : 45; if (fps0 && (fps0 < 20 || fps0 > 120)) fps0 = 45;
                    e = getenv("DM_DOOM_DRS_GPUBOUND"); gb = !(e && *e == '0'); }
    int fps = atomic_load(&g_drs_fps); if (fps < 0) fps = fps0; else if (fps && (fps < 20 || fps > 120)) fps = 45;
    if (cv_i(CV_RS_ENABLE, 0) == 0 || !cv(CV_RS_DROP_TH) || !base_ok()) return;
    float budget = *(const float *)(g_b + 0x65b149c); if (!(budget > 5 && budget < 200)) return;
    static int cpu; static uint64_t t_flip, t_log; uint64_t now = now_ns();
    float st[6]; dm_frame_stats_n(st, 6); float frame = st[1], gpu = st[3], cpu_ms = st[4], idle = frame - gpu;
    if (gb && gpu > 0 && frame > 0 && now - t_flip > 500000000ull) {
        int want = cpu ? !(idle < fmaxf(1.0f, 0.08f * frame)) : idle > fmaxf(2.0f, 0.15f * frame);
        if (want && cpu_ms >= 0 && gpu >= cpu_ms) want = 0;   // [fps 29.11]
        if (want != cpu) { cpu = want; t_flip = now; LOG("[drs] mode %s -> %s (frame %.1f ms, GPU %.1f ms, CPU %.1f ms, idle %.1f ms)", cpu ? "gpu" : "cpu", cpu ? "cpu" : "gpu", frame, gpu, cpu_ms, idle); }
    }
    float drop = fps ? 1000.0f / fps / budget : 0.97f, raise = fps ? drop * 0.945f : 0.948f;
    if (cpu) { drop = 4.0f; raise = 3.9f; }
    if (fabsf(cv_f(CV_RS_DROP_TH, 0) - drop) > 1e-4f || fabsf(cv_f(CV_RS_RAISE_TH, 0) - raise) > 1e-4f) {
        cv_set(CV_RS_DROP_TH, drop); cv_set(CV_RS_RAISE_TH, raise);
        static int n; if (n++ < 40) LOG("[drs] target %d fps%s: rs_dropThreshold %.3f rs_raiseThreshold %.3f (x budget %.2f ms = drop %.2f / raise %.2f ms of GPU busy time)",
                                       fps, cpu ? " (cpu-bound: hold / climb back)" : "", drop, raise, budget, drop * budget, raise * budget);
    }
    if (now - t_log > 3000000000ull) { t_log = now; LOG("[drs] gpu=%.1f ms cpu=%.1f ms frame=%.1f ms idle=%.1f ms mode=%s target=%d fps", gpu, cpu_ms, frame, idle, cpu ? "cpu" : "gpu", fps); }
}
// [5.1 29.11] The frame scheme's cvars in the log (roadmap 5.1 (б): the owner asked whether r_deferred 0 is the handheld mode). A line
// "[cvars] ..." when any of them, the operation mode or the forced scale changes (the first read, a console command such as "r_deferred 0"
// from DM_REPLAY_END_CMD / DM_GAME_CMD_FILE, a docked / handheld switch) and at each level load (anchor "load"). Only read, never written.
// RE (update main, 29.11): r_deferred's name has one reference in main (its constructor, default "0", flags 1); three readers (main+0x3281920,
// +0x3313640, +0x3332688) read the value as a plain int, none of them looks at the operation mode; no data relocation names it; no .cfg of
// the RomFS and no +set of hle_args.c set it - so its value comes from a config the game executes (the saved one or a packed one) or stays 0.
long long dm_anchor_get(int kind, int n);
int dm_etr_forward(void);   // hle_args.c [5.3 30.11] DM_ETR_FORWARD
#define ETR_UI_RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"   // the log viewer's red mark (as hle_etr_vkn*.c RED)
// [5.3 30.11] Why "r_deferred 0" typed on a loaded level breaks the picture (s50-12; RE update main): the pass setup reads r_deferred every
// frame (+0x3281920: the view's "deferred" byte; +0x3313640: the composite / light passes), but the material programs are picked once per
// entity: main+0x3331e4c builds an entity's draw records (an array of 0x1f0-byte records at entity+0x1b8, the program of each pass at
// record+0x20+8*pass) and ORs the rpf_deferred flag (the mask at main+0x767daf0 +0x78) into the program request only while r_deferred is
// set (+0x3332688), then main+0x322f714 returns that variant; the records are rebuilt only for entities in the "changed" list
// (main+0x3334efc over main+0x78be8f8, clearing entity+0x1d0). So after the switch the forward pass (one target + one) still runs the
// G-buffer programs (665dc837 ... with five outputs): their albedo / normal outputs land in the lit colour. Not our driver: the game never
// asks for another program (the "draw programs: set" count did not move). DM_ETR_FORWARD=1 sets it before any level loads and holds it.
static void render_cvars_watch(void) {
    if (!cv(CV_R_DEFERRED)) return;   // not constructed yet
    if (dm_etr_forward()) {   // [5.3 30.11] DM_ETR_FORWARD=1: r_deferred stays 0 (whatever sets it to 1 at the start)
        const int rd = cv_i(CV_R_DEFERRED, 0);
        if (rd != 0) {
            const long long loads = dm_anchor_get(1, 0);
            cv_set(CV_R_DEFERRED, 0.f);
            static unsigned nf;
            if (nf++ < 40) LOG("%s[cvars] DM_ETR_FORWARD=1: r_deferred %d -> 0 (level loads so far %lld%s)", loads > 0 ? ETR_UI_RED : "", rd, loads,
                               loads > 0 ? ": on a loaded level its entities keep the programs they were built with until the next level load" : loads < 0 ? ", anchors off" : ": before any level, as wanted");
        }
    }
    static int last[6] = {-9, -9, -9, -9, -9, -9}; static float last_f = -9; static long long last_load = -1; static unsigned n;
    const int v[6] = {cv_i(CV_R_DEFERRED, -1), cv_i(CV_R_CTB, -1), cv_i(CV_R_CTBR, -1), cv_i(CV_R_SKIPDECALS, -1), dm_opmode(), cv_i(CV_RS_ENABLE, -1)};
    const float f = cv_f(CV_RS_FORCE, -1); const long long ld = dm_anchor_get(1, 0);   // (kind 1 = the "load" anchor: how many so far)
    const int changed = memcmp(v, last, sizeof v) || f != last_f, load = ld != last_load && last_load >= 0;
    if (!changed && !load) { last_load = ld; return; }
    if (changed && last[0] != -9 && v[0] != last[0] && ld > 0 && n < 200)   // [5.3 30.11] (the block above has the why)
        LOG(ETR_UI_RED "[cvars] r_deferred %d -> %d on a loaded level: the pass setup follows at once, the entities keep their programs until the next "
            "level load (G-buffer programs in the forward pass = the s50-12 picture; the \"fsout [5.3]\" line counts them); set it before the level (DM_ETR_FORWARD=1 / +set)", last[0], v[0]);
    if (n++ < 200) LOG("[cvars] %s: r_deferred %d, r_combinedTileBinning %d, r_combinedTileBinningResolve %d, r_skipDecals %d; mode %s, rs_enable %d, rs_forceResolution %.2f",
                       load && !changed ? "level load" : last[0] == -9 ? "first read" : "changed", v[0], v[1], v[2], v[3], v[4] ? "docked" : "handheld", v[5], f);
    memcpy(last, v, sizeof v); last_f = f; last_load = ld;
}
void dm_game_cmd_tick(void);   // [replay 28.11] below: console commands from env / the ctl file (the game main thread)
// [hh 3.12] a pending docked / handheld pick takes effect first (hle_oe.c dm_oe_opmode_tick: the mode + notifications 30 / 31, popped by
// this same fetch), then res_sync writes the new mode's 3D scale - all between two frames of the game main thread
int dm_oe_opmode_tick(void);
void etr_shstale_tick(void);   // [shad 3.12] hle_etr_shstale.c: the engine's shadow update throttle at the Switch's real-time rate
void dm_eternal_frame_hook(void) { dm_oe_opmode_tick(); res_sync(); drs_target(); dm_game_cmd_tick(); render_cvars_watch(); etr_shstale_tick(); }
// ---- [map 27.11] The automap screen (dossier "Map") is open: touch look then turns the map, not the view (DOOM 2016's issue #40 fix, BUGS_AND_FIXES
// 2.51, with the game's own flag instead of 2016's "no gameplay frame" guess). RE (update main, work/maptouch-re): idAutomap (0x4ba0 bytes, type
// info main+0x626ed30) is a member of idGameLocal at +0x1a6f70; the game's pointer to idGameLocal is main+0x693d2c8. idAutomap::Open main+0x1468f18
// (only caller: idDossier_Map's show, main+0x1d1a1a8, in game state 6) sets the byte +0x1a18 and clears the current / previous idAutomapInput_t
// (+0x230 / +0x274); idAutomap::Close main+0x146daf8 (from idDossier_Map's hide, main+0x1d1cd44) clears it; idAutomap::Update main+0x146f0f8
// returns at once while it is 0. So the byte = "the map is on screen and takes input". The map's pad input (main+0x147896c, events of the
// joystick): left stick -> pan (+0x258), right stick -> rotate / pitch (+0x260), key 0x118 (ZL) -> +0x268 = distance up (zoom out), 0x119 (ZR)
// -> +0x269 = zoom in, 0x107 (R3) -> +0x26e centre; the map never reads the gyro channel, so a finger there turned nothing.
// The offsets are used only when the instructions that hold them are in place (another build: the flag reads as closed, nothing changes).
// DM_MAP_TOUCH=0: always closed (the old behaviour: touch look stays in the gyro channel on the map screen).
enum { MAP_GAMELOCAL = 0x693d2c8, MAP_AUTOMAP = 0x1a6f70, MAP_OPEN = 0x1a18 };
int dm_eternal_map_open(void) {
    static _Atomic int st, last = -1;   // st: 0 not decided, 1 usable, -1 off
    int s = atomic_load(&st);
    if (s == 0) {
        const char *e = getenv("DM_MAP_TOUCH");
        if (e && !strcmp(e, "0")) { atomic_store(&st, -1); LOG("[map] DM_MAP_TOUCH=0: the map screen is not followed (touch look as in gameplay)"); return 0; }
        if (!base_ok()) return 0;   // main not mapped yet: ask again
        static const struct { uint32_t off, word; } k[] = {
            {0x1468f30, 0x52834308u}, {0x1468f34, 0x52800029u}, {0x1468f40, 0x390002e9u},   // Open: mov w8,#0x1a18 / mov w9,#1 / strb w9,[x23]
            {0x1468fb8, 0xb002a6b6u}, {0x1468fbc, 0xf94166c0u},                             // Open: adrp x22 / ldr x0,[x22,#0x2c8] = the idGameLocal pointer
            {0x146db08, 0x52834308u}, {0x146db0c, 0x3828681fu},                             // Close: strb wzr,[x0,#0x1a18]
            {0x146f12c, 0x52834308u},                                                       // Update: the same byte gates it
            {0x1d1a198, 0xf94166c8u}, {0x1d1a19c, 0x528dee09u}, {0x1d1a1a0, 0x72a00349u}, {0x1d1a1a4, 0x8b090100u}};   // the show: x0 = idGameLocal + 0x1a6f70
        int ok = MAP_GAMELOCAL + 8u <= g_sz;
        for (unsigned i = 0; ok && i < sizeof k / sizeof k[0]; i++) ok = k[i].off + 4u <= g_sz && *(const uint32_t *)(g_b + k[i].off) == k[i].word;
        s = ok ? 1 : -1; atomic_store(&st, s);
        if (ok) LOG("[map] automap flag found (idGameLocal +0x1a6f70 +0x1a18): on the map screen touch look turns the right stick (DM_MAP_TOUCH=0 = off)");
        else LOG("[map] automap code not as expected (another build): the map screen is not followed");
    }
    if (s < 0) return 0;
    const uint64_t gl = *(const volatile uint64_t *)(g_b + MAP_GAMELOCAL);
    if (!ptr_ok(gl)) return 0;   // idGameLocal not created yet
    const uint8_t *am = (const uint8_t *)(uintptr_t)gl + MAP_AUTOMAP;   // a member of the game object: readable whenever that exists
    const int open = *(const volatile uint8_t *)(am + MAP_OPEN) != 0;
    if (atomic_exchange(&last, open) != open) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 60) LOG("[map] automap %s", open ? "open" : "closed"); }
    return open;
}
// ---- [replay 27.11] the game console's Printf (main+0x351034c, idLib::Printf -> VPrintf main+0x350e5e0; 4966 call sites): anchors for the
// touch replay (frontend-common TouchReplay.java) and an optional console log. Installed only when DM_TOUCH_REPLAY / DM_TOUCH_RECORD is set,
// or DM_ANCHORS=1 / DM_GAME_LOG=1 (DM_ANCHORS=0 never); otherwise the image stays untouched. The first 5 instructions of Printf (sub sp /
// stp x29,x30 / add x29 / str x28 / mov x9,#-0x38: no pc-relative ones) become ldr x16 / br x16 / literal -> dm_gprintf_tramp (below), which
// saves x0-x8, x30, q0-q7, calls dm_gprintf_hook(fmt, ...) with the guest's own argument registers (the same AAPCS64 variadic ABI), restores
// them, runs the 5 displaced instructions and jumps to main+0x3510360. Anchors are the format string pointers of 4 prints (RE 27.11):
//   launch  "idLoadScreen::LaunchLoadScreen( \"%s\" )"  main+0xd57018 (a load screen starts; %s = its name)
//   load    "idLoadScreen::LevelLoadCompleted()"         main+0xd546e8 (first line of LevelLoadCompleted, unconditional)
//   map     "Map loaded in %.2f seconds."                main+0x1a58628
//   video   "Start time of bink video %s in ms: %d"      main+0xd6da88
// Each occurrence: count + CLOCK_MONOTONIC time (ring of 64), logged "[anchor] <name> #<n> mono <s> s: <text>" (the converter tools/touch_rec.py
// reads these lines from logcat to place a getevent recording's phases); JNI nativeAnchor(kind, n) (jni_android.c) for the Java side.
// DM_GAME_LOG=1 also logs every other console line as "[game] ..." (formatted only when every conversion is a plain C one, else the raw format).
#if defined(__aarch64__) && !defined(__APPLE__)   // ELF asm syntax below (Android; the Mac host gets no hook)
#include <errno.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
enum { AN_LAUNCH, AN_LOAD, AN_MAP, AN_VIDEO, AN_N, AN_RING = 64 };
static const char *const k_an_name[AN_N] = {"launch", "load", "map", "video"};
static const struct { uint32_t off; const char *text; } k_an_fmt[AN_N] = {
    {0x4fa6947, "idLoadScreen::LaunchLoadScreen( \"%s\" )\n"}, {0x4e4e177, "idLoadScreen::LevelLoadCompleted()\n"},
    {0x4bc8be0, "Map loaded in %.2f seconds.\n"}, {0x4b9e529, "Start time of bink video %s in ms: %d\n"}};
static _Atomic uint32_t g_an_n[AN_N]; static _Atomic int64_t g_an_t[AN_N][AN_RING];
static _Atomic int g_an_tid[AN_N];   // [3.4 29.11] the kernel thread id that printed the newest anchor of each kind (dm_anchor_tid)
static pthread_mutex_t g_an_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_glog;
__attribute__((visibility("hidden"))) uint64_t g_gprintf_resume;
enum { POS_FMT = 0x4c0e9b2 };   // "%s": the format of getviewpos's print (checked at install)
static _Atomic int64_t g_cmd_out_until; static _Atomic int g_pos_want, g_hooked;
// kind 0..3; n = 0: how many so far; n >= 1: CLOCK_MONOTONIC ns of the n-th (1-based), -1 not yet / out of the ring
// [3.4 29.11] the kernel thread id that printed the newest anchor of `kind` (0 = none yet / no hook): the fill-time census marks that thread
int dm_anchor_tid(int kind) { return kind >= 0 && kind < AN_N ? atomic_load(&g_an_tid[kind]) : 0; }
long long dm_anchor_get(int kind, int n) {
    if (kind < 0 || kind >= AN_N) return -1;
    uint32_t c = atomic_load(&g_an_n[kind]);
    if (n <= 0) return c;
    if ((uint32_t)n > c || c - (uint32_t)n >= AN_RING) return -1;
    return atomic_load(&g_an_t[kind][(n - 1) % AN_RING]);
}
static int fmt_plain(const char *f) {   // every conversion one that vsnprintf handles as the guest does (no %n, no id extensions)
    for (; *f; f++) {
        if (*f != '%') continue;
        if (*++f == '%') continue;
        while (*f && strchr("-+ #0'", *f)) f++;
        while (*f == '*' || (*f >= '0' && *f <= '9')) f++;
        if (*f == '.') { f++; while (*f == '*' || (*f >= '0' && *f <= '9')) f++; }
        while (*f && strchr("hlLqjzt", *f)) f++;
        if (!*f || !strchr("diouxXcsfFeEgGaAp", *f)) return 0;
    }
    return 1;
}
__attribute__((visibility("hidden"), used)) void dm_gprintf_hook(const char *fmt, ...);
void dm_gprintf_hook(const char *fmt, ...) {
    int k = -1;
    for (int i = 0; i < AN_N; i++) if (fmt == (const char *)(g_b + k_an_fmt[i].off)) k = i;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); const int64_t t = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
    const int out = k < 0 && t < atomic_load(&g_cmd_out_until);   // [replay 28.11] console output of our own commands
    if (k < 0 && !g_glog && !out) return;
    char buf[640]; buf[0] = 0;
    if (fmt && fmt_plain(fmt)) { va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap); }
    else snprintf(buf, sizeof buf, "(format) %s", fmt ? fmt : "(null)");
    size_t l = strlen(buf); while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
    if (out) {   // getviewpos: Printf("%s", "<x> <y> <z> <yaw> <pitch>") (handler main+0x1bdeea0; its line formatted by "%s %.1f %.1f\n")
        if (fmt == (const char *)(g_b + POS_FMT) && atomic_exchange(&g_pos_want, 0)) LOG("[pos] %s (mono %.3f s)", buf, t / 1e9);
        else LOG("[cmd-out] %s", buf);
        if (!g_glog) return;
    }
    if (k < 0) { LOG("[game] %s", buf); return; }
    pthread_mutex_lock(&g_an_mu);
    atomic_store(&g_an_tid[k], (int)gettid());   // [3.4]
    uint32_t n = atomic_load(&g_an_n[k]) + 1; atomic_store(&g_an_t[k][(n - 1) % AN_RING], t); atomic_store(&g_an_n[k], n);
    pthread_mutex_unlock(&g_an_mu);
    LOG("[anchor] %s #%u mono %.3f s: %s", k_an_name[k], n, t / 1e9, buf);
}
__asm__(
    ".text\n.p2align 4\n.globl dm_gprintf_tramp\n.hidden dm_gprintf_tramp\n.type dm_gprintf_tramp, %function\n"
    "dm_gprintf_tramp:\n"
    "  hint #34\n"                                   // bti c (a nop without BTI): entered by br x16
    "  sub sp, sp, #208\n"
    "  stp x0, x1, [sp, #0]\n  stp x2, x3, [sp, #16]\n  stp x4, x5, [sp, #32]\n  stp x6, x7, [sp, #48]\n  stp x8, x30, [sp, #64]\n"
    "  stp q0, q1, [sp, #80]\n  stp q2, q3, [sp, #112]\n  stp q4, q5, [sp, #144]\n  stp q6, q7, [sp, #176]\n"
    "  bl dm_gprintf_hook\n"
    "  ldp q0, q1, [sp, #80]\n  ldp q2, q3, [sp, #112]\n  ldp q4, q5, [sp, #144]\n  ldp q6, q7, [sp, #176]\n"
    "  ldp x0, x1, [sp, #0]\n  ldp x2, x3, [sp, #16]\n  ldp x4, x5, [sp, #32]\n  ldp x6, x7, [sp, #48]\n  ldp x8, x30, [sp, #64]\n"
    "  add sp, sp, #208\n"
    "  sub sp, sp, #0x120\n  stp x29, x30, [sp, #0x100]\n  add x29, sp, #0x100\n  str x28, [sp, #0x110]\n  mov x9, #-0x38\n"   // the displaced 5
    "  adrp x16, g_gprintf_resume\n  ldr x16, [x16, :lo12:g_gprintf_resume]\n  br x16\n"
    ".size dm_gprintf_tramp, .-dm_gprintf_tramp\n");
void dm_gprintf_tramp(void);
static int env_on(const char *k) { const char *e = getenv(k); return e && *e && strcmp(e, "0"); }
// [ghost6 29.11] route B's DM_VK_NATIVE_LOADCLEAR (1 by default at DM_VK_NATIVE=1; hle_etr_vkn_loadclr.c) clears the scene's targets at the
// "load" anchor: the hook is installed for it too (DM_ANCHORS=0 still wins: then no clear happens, the loadclear line says so)
static int loadclr_wants(void) {
    const char *v = getenv("DM_VK_NATIVE"), *l = getenv("DM_VK_NATIVE_LOADCLEAR");
    return v && !strcmp(v, "1") && !(l && *l && atoi(l) == 0);
}
void dm_eternal_gprintf_patch(void) {
    const char *ea = getenv("DM_ANCHORS");
    if (ea && !strcmp(ea, "0")) { LOG("[anchor] DM_ANCHORS=0: Printf not hooked"); return; }
    g_glog = env_on("DM_GAME_LOG");
    if (!g_glog && !env_on("DM_ANCHORS") && !env_on("DM_TOUCH_REPLAY") && !env_on("DM_TOUCH_RECORD") && !env_on("DM_REPLAY_END_CMD") &&
        !env_on("DM_GAME_CMD_AT_LOAD") && !env_on("DM_GAME_CMD_EVERY") && !env_on("DM_GAME_CMD_FILE") && !loadclr_wants()) return;   // + the commands below
    enum { AT = 0x351034c };
    static const uint32_t want[5] = {0xD10483FFu, 0xA9107BFDu, 0x910403FDu, 0xF9008BFCu, 0x928006E9u};
    if (!base_ok() || AT + 20u > g_sz) return;
    uint32_t *w = (uint32_t *)(g_b + AT);
    if (memcmp(w, want, sizeof want)) { LOG("[anchor] Printf main+%#x = %08x %08x %08x ...: not the expected build, not hooked", AT, w[0], w[1], w[2]); return; }
    for (int i = 0; i < AN_N; i++) if (k_an_fmt[i].off + 64u > g_sz || strcmp((const char *)(g_b + k_an_fmt[i].off), k_an_fmt[i].text)) {
        LOG("[anchor] format %s not at main+%#x: not hooked", k_an_name[i], k_an_fmt[i].off); return; }
    if (strcmp((const char *)(g_b + POS_FMT), "%s")) { LOG("[anchor] getviewpos format not at main+%#x: not hooked", POS_FMT); return; }
    g_gprintf_resume = (uint64_t)(uintptr_t)(g_b + AT + 20);
    const uint64_t tr = (uint64_t)(uintptr_t)&dm_gprintf_tramp;
    const uintptr_t pg = (uintptr_t)getpagesize(), p0 = (uintptr_t)w & ~(pg - 1), p1 = ((uintptr_t)w + 19) & ~(pg - 1);
    if (mprotect((void *)p0, p1 - p0 + pg, PROT_READ | PROT_WRITE)) { LOG("[anchor] mprotect errno %d: not hooked", errno); return; }
    // main+0x351034c is 4 mod 8: ldr x16, #12 reads the 8-aligned literal at +12 (main+0x3510358); w[2] is never executed
    w[0] = 0x58000070u; w[1] = 0xD61F0200u; w[2] = 0xD503201Fu; w[3] = (uint32_t)tr; w[4] = (uint32_t)(tr >> 32);
    if (mprotect((void *)p0, p1 - p0 + pg, PROT_READ | PROT_EXEC)) { LOG("[anchor] RX restoration of Printf failed errno %d", errno); abort(); }
    __builtin___clear_cache((char *)w, (char *)w + 20);
    LOG("[anchor] Printf main+%#x hooked: anchors launch / load / map / video%s", AT, g_glog ? ", DM_GAME_LOG=1: every console line as [game]" : "");
    atomic_store(&g_hooked, 1);
}
// ---- [replay 28.11] game console commands from the port (owner 28.11: the touch replay's end point / camera drift run to run, so the replay ends
// with "setviewpos X Y Z yaw [pitch]" at the reference spot). RE (update main, work/re-native tools 28.11): idCmdSystemLocal is the static object
// main+0x6bf7aa0 (vtable main+0x6594070, written by main+0x2d1ca68); the game's cmdSystem pointer main+0x80cf5d0 points at it. vtable +0x50 =
// BufferCommandText(this, text) main+0x2b93df0 (109 call sites: appends to one of two command buffers [this+0x10]+0x38 / +0x10068, picked by a
// thread-local flag; +0x10 of a buffer = its length), +0x60 = ExecuteCommandBuffer main+0x2b93f64 (runs both; the game's frame calls it),
// +0x48 = ExecuteCommandText, +0x80 = ExecuteTokenizedString ("Unknown command '%s'"; no cheat gate there). The text is only appended, on the
// game main thread (TryPopNotificationMessage, between frames), and the game runs it at its own ExecuteCommandBuffer, as its own binds do;
// "done" = both buffer lengths back at 0. Pointer, vtable, slots and code words are checked before the first call (another build: nothing is
// called). Off unless one of these env is set:
//   DM_REPLAY_END_CMD="<cmd>;<cmd>"  once when TouchReplay finishes ("[replay] done", JNI nativeReplayDone) -> "[replay] end cmd done ..."
//   DM_GAME_CMD_AT_LOAD="<cmd>"      after each level load anchor (LevelLoadCompleted) + DM_GAME_CMD_AT_LOAD_S s (default 2)
//   DM_GAME_CMD_EVERY="<cmd>"        every DM_GAME_CMD_EVERY_S s (default 5), e.g. getviewpos; [5.5 2.12] "<cmd a>|<cmd b>|..." runs the
//                                    alternatives in turn (an A/B inside one free play: "r_skipDecals 1|r_skipDecals 0" with _S=10)
//   DM_GAME_CMD_FILE=<path>|1        polled once a second (1 = ctl.txt in the files dir = the cwd): its text is run, then the file is removed
// Console output for 2 s after a command: "[cmd-out] <line>"; getviewpos's own line: "[pos] <x> <y> <z> <yaw> <pitch>".
enum { CS_PTR = 0x80cf5d0, CS_OBJ = 0x6bf7aa0, CS_VT = 0x6594070, CS_BUF_FN = 0x2b93df0, CS_EXEC_FN = 0x2b93f64, CS_BUF_A = 0x38, CS_BUF_B = 0x10068 };
static _Atomic int g_replay_done;
void dm_replay_done(int ok) { atomic_store(&g_replay_done, ok ? 1 : 2); }
static uint8_t *cs_obj(void) {   // the command system; NULL until constructed (or forever when the code is not as expected)
    static int st;   // 0 not checked, 1 ok, -1 off
    if (st < 0 || !atomic_load(&g_hooked) || !base_ok()) return NULL;
    uint8_t *o = *(uint8_t *const volatile *)(g_b + CS_PTR);
    if (o != g_b + CS_OBJ || *(uint8_t *const *)o != g_b + CS_VT) return NULL;   // not set up yet
    if (!st) {
        static const struct { uint32_t off, word; } k[] = {
            {0x2b93df0, 0xa9bf7bfdu}, {0x2b93df4, 0x910003fdu}, {0x2b93df8, 0xaa0103e8u}, {0x2b93dfc, 0xaa0003e9u},   // BufferCommandText
            {0x2b93e18, 0xf9400929u}, {0x2b93e1c, 0x52800d0cu}, {0x2b93e20, 0x72a0002cu}, {0x2b93e24, 0x9100e12bu},   // [this+0x10] +0x38 / +0x10068
            {0x2b94bac, 0xb94012c9u}};                                                                                // ExecuteCommandBuffer: length +0x10
        int ok = 1;
        for (unsigned i = 0; ok && i < sizeof k / sizeof k[0]; i++) ok = *(const uint32_t *)(g_b + k[i].off) == k[i].word;
        const uint64_t *vt = *(const uint64_t *const *)o;
        ok = ok && vt[0x50 / 8] == (uint64_t)(uintptr_t)(g_b + CS_BUF_FN) && vt[0x60 / 8] == (uint64_t)(uintptr_t)(g_b + CS_EXEC_FN);
        st = ok ? 1 : -1;
        if (ok) LOG("[cmd] console command system found (main+%#x, BufferCommandText main+%#x)", CS_OBJ, CS_BUF_FN);
        else { LOG("[cmd] console command system not as expected at main+%#x (another build): no commands", CS_OBJ); return NULL; }
    }
    return o;
}
static int cs_pending(uint8_t *o) {
    const uint8_t *b = *(uint8_t *const volatile *)(o + 0x10); if (!ptr_ok((uint64_t)(uintptr_t)b)) return 0;
    return *(const volatile int32_t *)(b + CS_BUF_A + 0x10) > 0 || *(const volatile int32_t *)(b + CS_BUF_B + 0x10) > 0;
}
static int64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec; }
static struct { char tag[16], text[480]; int64_t t_q; int on; unsigned frames; } g_cq;   // the batch in flight (the main thread only)
static int cmd_queue(const char *tag, const char *text) {
    uint8_t *o = cs_obj(); if (!o || g_cq.on || !text || !*text) return 0;
    char t[496]; snprintf(t, sizeof t, "%s\n", text);
    if (strstr(text, "getviewpos")) atomic_store(&g_pos_want, 1);
    g_cq.t_q = mono_ns(); atomic_store(&g_cmd_out_until, g_cq.t_q + 2000000000ll);
    ((void (*)(void *, const char *))(g_b + CS_BUF_FN))(o, t);
    snprintf(g_cq.tag, sizeof g_cq.tag, "%s", tag); snprintf(g_cq.text, sizeof g_cq.text, "%s", text); g_cq.on = 1; g_cq.frames = 0;
    LOG("[cmd] %s queued: %s (mono %.3f s)", tag, text, g_cq.t_q / 1e9);
    return 1;
}
void dm_game_cmd_tick(void) {
    static int init; static const char *e_end, *e_load, *e_every, *e_file; static double load_s = 2, every_s = 5;
    if (!init) {
        init = 1; const char *e;
        e_end = (e = getenv("DM_REPLAY_END_CMD")) && *e ? e : NULL; e_load = (e = getenv("DM_GAME_CMD_AT_LOAD")) && *e ? e : NULL;
        e_every = (e = getenv("DM_GAME_CMD_EVERY")) && *e ? e : NULL;
        e_file = (e = getenv("DM_GAME_CMD_FILE")) && *e && strcmp(e, "0") ? (strcmp(e, "1") ? e : "ctl.txt") : NULL;
        if ((e = getenv("DM_GAME_CMD_AT_LOAD_S")) && *e) load_s = atof(e);
        if ((e = getenv("DM_GAME_CMD_EVERY_S")) && *e) every_s = atof(e);
        if (every_s < 0.25) every_s = 0.25;
        if (e_end || e_load || e_every || e_file)
            LOG("[cmd] env: end '%s', at load '%s' +%.1f s, every '%s' %.1f s, file '%s'", e_end ? e_end : "-", e_load ? e_load : "-", load_s,
                e_every ? e_every : "-", every_s, e_file ? e_file : "-");
    }
    if (!e_end && !e_load && !e_every && !e_file) return;
    const int64_t now = mono_ns();
    if (g_cq.on) {   // a batch in flight: done once the game drained its buffers
        uint8_t *o = cs_obj(); g_cq.frames++;
        if (o && !cs_pending(o)) {
            g_cq.on = 0;
            if (!strcmp(g_cq.tag, "end")) LOG("[replay] end cmd done: %s (mono %.3f s, %.3f s after queueing, %u frames)", g_cq.text, now / 1e9, (now - g_cq.t_q) / 1e9, g_cq.frames);
            else LOG("[cmd] %s done: %s (mono %.3f s, %.3f s after queueing, %u frames)", g_cq.tag, g_cq.text, now / 1e9, (now - g_cq.t_q) / 1e9, g_cq.frames);
        } else if (now - g_cq.t_q > 10000000000ll) { g_cq.on = 0; LOG("[cmd] %s: not run by the game within 10 s: %s", g_cq.tag, g_cq.text); }
        return;
    }
    static int end_done; static uint32_t load_seen; static int64_t load_at, every_t, file_t;
    if (e_end && !end_done && atomic_load(&g_replay_done)) {
        end_done = 1;
        if (atomic_load(&g_replay_done) != 1) LOG("[replay] end cmd skipped: the replay was stopped, not finished");
        else if (!cmd_queue("end", e_end)) LOG("[replay] end cmd not queued (no command system): %s", e_end);
        return;
    }
    if (e_load) {
        uint32_t n = atomic_load(&g_an_n[AN_LOAD]);
        if (n != load_seen) { load_seen = n; load_at = now + (int64_t)(load_s * 1e9); }
        if (load_at && now >= load_at) { load_at = 0; if (cmd_queue("at-load", e_load)) return; }
    }
    if (e_every && now - every_t >= (int64_t)(every_s * 1e9)) {
        every_t = now;
        static unsigned alt;   // [5.5 2.12] '|' alternatives in turn
        const char *p = e_every; for (unsigned k = 0, n = alt; *p && k < n; k++) { const char *q = strchr(p, '|'); if (!q) { p = e_every; alt = 0; break; } p = q + 1; }
        char one[480]; const char *q = strchr(p, '|'); size_t m = q ? (size_t)(q - p) : strlen(p); if (m >= sizeof one) m = sizeof one - 1;
        memcpy(one, p, m); one[m] = 0;
        if (cmd_queue("every", one)) { alt = strchr(e_every, '|') ? (q ? alt + 1 : 0) : 0; return; }
    }
    if (e_file && now - file_t >= 1000000000ll) {
        file_t = now;
        FILE *f = fopen(e_file, "r"); if (!f) return;
        char t[480]; size_t n = fread(t, 1, sizeof t - 1, f); fclose(f); t[n] = 0; remove(e_file);
        for (char *c = t; *c; c++) if (*c == '\r' || *c == '\n') *c = ';';
        n = strlen(t); while (n && (t[n - 1] == ';' || t[n - 1] == ' ')) t[--n] = 0;
        if (n) cmd_queue("file", t);
    }
}
#else
long long dm_anchor_get(int kind, int n) { (void)kind; (void)n; return -1; }
int dm_anchor_tid(int kind) { (void)kind; return 0; }
void dm_eternal_gprintf_patch(void) {}
void dm_game_cmd_tick(void) {}
void dm_replay_done(int ok) { (void)ok; }
#endif
#endif
