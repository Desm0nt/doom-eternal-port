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
       CV_AA_OVERRIDE, CV_FMIN, CV_FMAX, CV_FMINZ, CV_FMAXZ, CV_ADH, CV_ADHZ, CV_FRAD, CV_ARAD, CV_RS_DROP_TH, CV_RS_RAISE_TH, CV_N };
static const struct { uint32_t off; const char *name; } k_cv[CV_N] = {
    {0x78d9d20, "rs_forceResolution"}, {0x78d9c50, "rs_enable"}, {0x6948038, "g_setting_aim_assist"}, {0x7d26418, "in_joystick"},
    {0x69bfb10, "aa_useMPFriction"}, {0x69bfa20, "aa_useMPAdhesion"}, {0x6a15618, "in_MarkJoystickInactiveOnMouseInput"},
    {0x69bf5e8, "aa_DESIGN_override"}, {0x69bf750, "aa_DESIGN_FrictionMultiplierMin"}, {0x69bf7c8, "aa_DESIGN_FrictionMultiplierMax"},
    {0x69bf840, "aa_DESIGN_FrictionMultiplierMinZoom"}, {0x69bf8b8, "aa_DESIGN_FrictionMultiplierMaxZoom"},
    {0x69bf660, "aa_DESIGN_AdhesionContributionPctMax"}, {0x69bf6d8, "aa_DESIGN_AdhesionContributionPctMaxZoom"},
    {0x69bf930, "aa_DESIGN_FrictionOptimalRadius"}, {0x69bf9a8, "aa_DESIGN_AdhesionOptimalRadius"},
    {0x78da350, "rs_dropThreshold"}, {0x78da3c8, "rs_raiseThreshold"}};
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
void dm_frame_stats(float out[4]);
static void drs_target(void) {
    static int fps0 = -1, gb = -1;
    if (fps0 < 0) { const char *e = getenv("DM_DOOM_DRS_FPS"); fps0 = e && *e ? atoi(e) : 45; if (fps0 && (fps0 < 20 || fps0 > 120)) fps0 = 45;
                    e = getenv("DM_DOOM_DRS_GPUBOUND"); gb = !(e && *e == '0'); }
    int fps = atomic_load(&g_drs_fps); if (fps < 0) fps = fps0; else if (fps && (fps < 20 || fps > 120)) fps = 45;
    if (cv_i(CV_RS_ENABLE, 0) == 0 || !cv(CV_RS_DROP_TH) || !base_ok()) return;
    float budget = *(const float *)(g_b + 0x65b149c); if (!(budget > 5 && budget < 200)) return;
    static int cpu; static uint64_t t_flip, t_log; uint64_t now = now_ns();
    float st[4]; dm_frame_stats(st); float frame = st[1], gpu = st[3], idle = frame - gpu;
    if (gb && gpu > 0 && frame > 0 && now - t_flip > 500000000ull) {
        int want = cpu ? !(idle < fmaxf(1.0f, 0.08f * frame)) : idle > fmaxf(2.0f, 0.15f * frame);
        if (want != cpu) { cpu = want; t_flip = now; LOG("[drs] mode %s -> %s (frame %.1f ms, GPU %.1f ms, idle %.1f ms)", cpu ? "gpu" : "cpu", cpu ? "cpu" : "gpu", frame, gpu, idle); }
    }
    float drop = fps ? 1000.0f / fps / budget : 0.97f, raise = fps ? drop * 0.945f : 0.948f;
    if (cpu) { drop = 4.0f; raise = 3.9f; }
    if (fabsf(cv_f(CV_RS_DROP_TH, 0) - drop) > 1e-4f || fabsf(cv_f(CV_RS_RAISE_TH, 0) - raise) > 1e-4f) {
        cv_set(CV_RS_DROP_TH, drop); cv_set(CV_RS_RAISE_TH, raise);
        static int n; if (n++ < 40) LOG("[drs] target %d fps%s: rs_dropThreshold %.3f rs_raiseThreshold %.3f (x budget %.2f ms = drop %.2f / raise %.2f ms of GPU busy time)",
                                       fps, cpu ? " (cpu-bound: hold / climb back)" : "", drop, raise, budget, drop * budget, raise * budget);
    }
    if (now - t_log > 3000000000ull) { t_log = now; LOG("[drs] gpu=%.1f ms frame=%.1f ms idle=%.1f ms mode=%s target=%d fps", gpu, frame, idle, cpu ? "cpu" : "gpu", fps); }
}
void dm_eternal_frame_hook(void) { res_sync(); drs_target(); }
#endif
