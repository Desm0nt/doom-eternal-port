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
// final image stay at the output size. Policy (hle_args.c dm_eternal_res_policy): a scale picked in the gear menu (DM_DOOM_RES) or the
// developer override DM_ETERNAL_RES is forced at boot (+set) and stays; with neither and the DRS off, docked renders at 1.0 (the owner's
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
enum { CV_RS_FORCE, CV_RS_ENABLE, CV_AA_SETTING, CV_IN_JOY, CV_MP_FRICTION, CV_MP_ADHESION, CV_MARK_INACTIVE, CV_N };
static const struct { uint32_t off; const char *name; } k_cv[CV_N] = {
    {0x78d9d20, "rs_forceResolution"}, {0x78d9c50, "rs_enable"}, {0x6948038, "g_setting_aim_assist"}, {0x7d26418, "in_joystick"},
    {0x69bfb10, "aa_useMPFriction"}, {0x69bfa20, "aa_useMPAdhesion"}, {0x6a15618, "in_MarkJoystickInactiveOnMouseInput"}};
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
static void cv_set(int i, float v) { uint8_t *p = cv(i); if (p) { *(int32_t *)(p + 8) = (int32_t)v; *(float *)(p + 0xc) = v; } }

// ---- resolution policy, live with the operation mode
void dm_eternal_res_policy(float *forced, int *drs_on);   // hle_args.c
static void res_sync(void) {
    static int last_mode = -1, said; static float last_w = -1;
    float forced; int drs; dm_eternal_res_policy(&forced, &drs);
    if (forced > 0 || drs) { if (!said++) LOG("[res] %s: the scale is not changed with the operation mode", forced > 0 ? "a fixed 3D scale was picked" : "the game's DRS is on"); return; }
    int m = dm_opmode(); if (m == last_mode && last_w >= 0) return;
    uint8_t *p = cv(CV_RS_FORCE); if (!p) return;   // not constructed yet: next frame
    static float hh = -1; if (hh < 0) { const char *e = getenv("DM_ETERNAL_HANDHELD_RES"); hh = e && *e ? (float)atof(e) : 0.72f; if (hh < 0) hh = 0; if (hh > 1) hh = 1; }
    float w = m ? 0 : hh;   // 0 = not forced: rs_enable 0 renders 1.0
    cv_set(CV_RS_FORCE, w);
    LOG("[res] operation mode %s: 3D scale %s (rs_forceResolution %.2f)", m ? "docked" : "handheld", w > 0 ? "fixed at the handheld budget" : "1.0 (full)", w);
    last_mode = m; last_w = w;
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
// The npad read (hle_hid.c GetNpadState, inside GetUsercmd's joystick poll): before the game decides useAimAssist for this usercmd.
void dm_eternal_npad_hook(void) {
    static int force = -1, log = -1;
    if (force < 0) { const char *e = getenv("DM_AIM_ASSIST_FORCE"); force = e && atoi(e) > 0; e = getenv("DM_AA_LOG"); log = e && atoi(e) > 0;
                     if (force) LOG("[aa] DM_AIM_ASSIST_FORCE=1: g_setting_aim_assist / in_joystick kept on, useAimAssist set at every npad read"); }
    aa_gates_log();
    uint8_t *ug = ucmdgen(); if (!ug) return;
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
void dm_eternal_frame_hook(void) { res_sync(); }
#endif
