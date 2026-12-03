// [ETERNAL defaults 3.12] Every key of our test env files, what it does in this build and the value the code takes without it (the rules:
// hle_etr_defaults.h). Readers that the table names keep their own getenv; the rows here only describe them (the test and the boot line),
// except the parsers of hle_etr_defaults.h, which the readers call.
#ifdef DM_GAME_ETERNAL
#include "dm.h"
#include "hle_etr_defaults.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G(k) get(k, ctx)
static void put(char *o, size_t n, const char *f, ...) __attribute__((format(printf, 3, 4)));
static void put(char *o, size_t n, const char *f, ...) { va_list a; va_start(a, f); vsnprintf(o, n, f, a); va_end(a); }
static int on(const char *v) { return v && atoi(v) > 0; }

// ---- effective values (the reader named in each row, the same parse)
static void e_none(etr_def_get get, void *ctx, char *o, size_t n) { (void)get; (void)ctx; put(o, n, "- (no reader in this build)"); }
static void e_raw(const char *v, const char *dflt, char *o, size_t n) { put(o, n, "%s", v ? v : dflt); }
#define RAW_ROW(fn, key, dflt) static void fn(etr_def_get get, void *ctx, char *o, size_t n) { e_raw(G(key), dflt, o, n); }
RAW_ROW(e_touch_replay, "DM_TOUCH_REPLAY", "off")
RAW_ROW(e_end_cmd, "DM_REPLAY_END_CMD", "off")
RAW_ROW(e_tu_opt, "TU_DM_OPT", "occ,ccu,lrz")   // EternalGear.turnipOptions: TU_DM_OPT=occ,ccu,lrz unless set (overwrite false)
// main.c flags_init: DM_DBG set = guest debug prints, DM_GFX_DIAG=0 turns them off again
static void e_dbg(etr_def_get get, void *ctx, char *o, size_t n) { const char *d = G("DM_GFX_DIAG"); put(o, n, "%s", G("DM_DBG") && !(d && !strcmp(d, "0")) ? "guest debug prints" : "off"); }
static void e_diag(etr_def_get get, void *ctx, char *o, size_t n) { const char *d = G("DM_GFX_DIAG"); put(o, n, "%s", d && !strcmp(d, "0") ? "0: DM_DBG's prints off" : "no effect (only =0 is read)"); }
// VkDrivers.choose (EternalGear.defaultDriver: our Turnip when the APK bundles it, -PdmDriverAssets; the system driver on a non-Adreno)
static void e_driver(etr_def_get get, void *ctx, char *o, size_t n) { const char *v = G("DM_VK_DRIVER"); put(o, n, "%s", v && *v ? v : "turnip27-occ3"); }
// hle_thread.c: 0..2, else 0
static void e_core_sched(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_CORE_SCHED"); int v = e ? atoi(e) : 0; if (v < 0 || v > 2) v = 0; put(o, n, "%d", v); }
// hle_nativeos.c nos_init
static void e_native_os(etr_def_get get, void *ctx, char *o, size_t n) {
    const char *e = G("DM_NATIVE_OS");
    if (!e || !*e || !strcmp(e, "1") || !strcmp(e, "all")) { put(o, n, "mutex sem event rw"); return; }
    if (!strcmp(e, "0")) { put(o, n, "off"); return; }
    put(o, n, "%s%s%s%s", strstr(e, "mutex") ? "mutex " : "", strstr(e, "sem") ? "sem " : "", strstr(e, "event") ? "event " : "", strstr(e, "rw") ? "rw" : "");
}
static void e_acquire(etr_def_get get, void *ctx, char *o, size_t n) { const long ms = etr_def_acquire_ms(G("DM_RENDER_ACQUIRE_MS")); if (ms <= 0) put(o, n, "0 (the game's wait, unpatched)"); else put(o, n, "%ld ms", ms); }
static void e_bink(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%s", etr_def_bink(G("DM_ETERNAL_BINK")) ? "videos play" : "bink_disable 1, intro skipped"); }
static void e_alias_prep(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_ALIAS_PREP"); put(o, n, "%d", e ? atoi(e) : 0); }
// hle_oe.c opmode_source: FORCE > PICK (the gear's pick, GearPages.opmode) > DM_OPMODE > docked
static void e_opmode(etr_def_get get, void *ctx, char *o, size_t n) {
    const char *f = G("DM_OPMODE_FORCE"), *p = G("DM_OPMODE_PICK"), *e = G("DM_OPMODE"); int v;
    if (f && *f) v = atoi(f) != 0; else if (p && *p) v = atoi(p) != 0; else if (e) v = atoi(e) != 0; else v = 1;
    put(o, n, "%s", v ? "docked" : "handheld");
}
static void e_look_log(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%s", G("DM_TOUCH_LOOK_LOG") ? "logged" : "off"); }
static void e_lwarp(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%d", etr_def_lighting_warp32(G("DM_GFX_LIGHTING_WARP32"))); }
// hle_args.c dm_eternal_res_policy + hle_eternal_ui.c res_sync (the game clamps a forced scale to the mode's maximum 1.0 / 0.72)
static void e_res(etr_def_get get, void *ctx, char *o, size_t n) {
    const char *ui = G("DM_DOOM_RES"), *env = G("DM_ETERNAL_RES"), *ed = G("DM_ETERNAL_DRS"), *dd = G("DM_DOOM_DRS"), *hh = G("DM_ETERNAL_HANDHELD_RES");
    const int d = ed && *ed ? *ed != '0' : (dd && atoi(dd));
    if (d) { put(o, n, "the game's DRS"); return; }
    const double fu = ui && *ui ? atof(ui) : 0, fe = env && *env ? atof(env) : 0; double f = fu > 0 && fu < 0.999 ? fu : fe > 0 ? fe : 0;
    if (f > 0 && f < 0.25) f = 0.25;
    if (f > 1) f = 1;
    double h = hh && *hh ? atof(hh) : 0.72;
    if (h < 0) h = 0;
    if (h > 1) h = 1;
    const double dock = f > 0 ? f : 1.0, hand = f > 0 ? (f < 0.72 ? f : 0.72) : (h > 0 ? h : 1.0);
    put(o, n, "docked %.2f / handheld %.2f", dock, hand);
}
// android/vulkan_present.cpp: the engine's conditional rendering only at =1; route B enables the extension itself (DM_VK_NATIVE_VIS != 0)
static void e_cond(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_GFX_COND_RENDER"); put(o, n, "%s", e && atoi(e) == 1 ? "device feature for the old path" : "route B's own (DM_VK_NATIVE_VIS)"); }
static void e_unused(etr_def_get get, void *ctx, char *o, size_t n) {
    put(o, n, "descriptorBindingUpdateUnusedWhilePending %s", etr_def_unused_pending(G("DM_GFX_PARTS"), G("DM_GFX_BINDLESS_HEAP"), G("DM_VK_NATIVE")) ? "asked" : "not asked");
}
static void e_pacing(etr_def_get get, void *ctx, char *o, size_t n) {
    const int p = etr_def_frame_pacing(G("DM_FRAME_PACING"));
    put(o, n, "%s", p == ETR_PACING_FORCED ? "display timing on every present" : p == ETR_PACING_AUTO ? "display timing under the gear's limit only" : "off");
}
static void e_prep(etr_def_get get, void *ctx, char *o, size_t n) { (void)get; (void)ctx; put(o, n, "0 (route B forces it: hle_etr_vkn.c k_old_off)"); }
// loader.c apply_game_patches: the names; fwd_direct not applied while route B's compute cull writes the records (hle_etr_vkn_ncull.c)
static void e_patch(etr_def_get get, void *ctx, char *o, size_t n) {
    const char *l = etr_def_game_patch(G("DM_GAME_PATCH")), *c = G("DM_VK_NATIVE_CULL");
    if (!*l || *l == '0') { put(o, n, "none"); return; }
    const int cull = c && *c && (strtol(c, NULL, 0) == 1 || strtol(c, NULL, 0) == 2);
    const int fwd = !strcmp(l, "all") || !strcmp(l, "1") || strstr(l, "fwd_direct") != NULL;
    put(o, n, "%s", fwd ? (cull ? "none (fwd_direct skipped: the compute cull writes the records)" : "fwd_direct") : l);
}
static void e_pipe_shaders(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%s", on(G("DM_GFX_PIPE_SHADERS")) ? "VK_EXT_shader_object path asked" : "off"); }
// android/vulkan_present.cpp: bufferDeviceAddress for the old switch or route B's compute cull; route B's pools get device addresses when
// any of DM_GFX_BDA / DM_GFX_DESC_BUF / route B's cull enabled it (hle_etr_vkn_pool.c)
static void e_bda(etr_def_get get, void *ctx, char *o, size_t n) {
    const char *b = G("DM_GFX_BDA"), *nv = G("DM_VK_NATIVE"), *nc = G("DM_VK_NATIVE_CULL");
    const int old = b && atoi(b) != 0, vkn = nv && !strcmp(nv, "1") && !(nc && *nc && atoi(nc) == 0);
    put(o, n, "bufferDeviceAddress %s, route B's pools addressable %s", old || vkn ? "on" : "off", old || vkn || on(G("DM_GFX_DESC_BUF")) ? "yes" : "no");
}
static void e_descbuf(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%s", on(G("DM_GFX_DESC_BUF")) ? "VK_EXT_descriptor_buffer enabled (route B does not use it)" : "off"); }
static void e_native(etr_def_get get, void *ctx, char *o, size_t n) { (void)get; (void)ctx; put(o, n, "1 (the build has no translator: hle_etr_safe.c)"); }
static void e_timeline(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_VK_NATIVE_TIMELINE"); put(o, n, "%s", e && *e && strtol(e, NULL, 0) != 0 ? "timeline census" : "off"); }
static void e_fps1s(etr_def_get get, void *ctx, char *o, size_t n) { put(o, n, "%s", on(G("DM_VK_NATIVE_FPS1S")) ? "1 s fps lines" : "off"); }
static void e_longframe(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_LONGFRAME"); put(o, n, "%s", e && !strcmp(e, "1") ? "long-frame sampler" : "off"); }
// GearPages.fpsLimit: DM_PRESENT_MAX_HZ from the pref fps_limit (default 0 = none, owner 26.11)
static void e_max_hz(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_PRESENT_MAX_HZ"); const int v = e ? atoi(e) : 0; if (v > 0) put(o, n, "%d Hz", v); else put(o, n, "none"); }
static void e_cmd_file(etr_def_get get, void *ctx, char *o, size_t n) { const char *e = G("DM_GAME_CMD_FILE"); put(o, n, "%s", e && *e && strcmp(e, "0") ? (strcmp(e, "1") ? e : "ctl.txt") : "off"); }

#define OLD(k, why) {k, ETR_DEF_OLD, "-", why, e_none}
#define TRANSLATOR "the translator's (xbg_game.cpp / its headers): not in this build (DM_WITH_TRANSLATOR=OFF)"
static const etr_def_row k_rows[] = {
    // ---- а: the code's default = our value
    {"DM_VK_NATIVE", ETR_DEF_SAME, "1 (forced)", "route B; a build without the translator forces 1 (hle_etr_safe.c route_b_only)", e_native},
    {"DM_VK_DRIVER", ETR_DEF_SAME, "turnip27-occ3 (front end)", "the Vulkan driver: the front end picks our Turnip occ3 when the APK bundles it (-PdmDriverAssets), the system driver on a non-Adreno (VkDrivers.java, vk_driver.c)", e_driver},
    {"TU_DM_OPT", ETR_DEF_SAME, "occ,ccu,lrz (front end)", "our Turnip's options (EternalGear.turnipOptions sets them unless dm/env does); read by the driver, hle_etr_vkn_vis.c only names it", e_tu_opt},
    {"DM_OPMODE", ETR_DEF_SAME, "docked", "the start mode: the gear's pick (DM_OPMODE_PICK) > DM_OPMODE > docked (hle_oe.c); the owner's docked quality", e_opmode},
    {"DM_NATIVE_OS", ETR_DEF_SAME, "all (6.1)", "main's nn::os objects on host futexes (hle_nativeos.c)", e_native_os},
    {"DM_CORE_SCHED", ETR_DEF_SAME, "0", "Horizon core emulation off (hle_thread.c; harmful, PERF-E18)", e_core_sched},
    {"DM_ALIAS_PREP", ETR_DEF_SAME, "0", "alias pre-mapping off (hle_svc.c; =1 turned the level black 31.10)", e_alias_prep},
    {"DM_PRESENT_MAX_HZ", ETR_DEF_SAME, "0 (front end)", "the gear's frame rate limit (GearPages.fpsLimit, default none) -> hle_etr_vkn_pace.c", e_max_hz},
    {"DM_GFX_COND_RENDER", ETR_DEF_SAME, "off", "vulkan_present.cpp reads only =1 (the engine's use); route B enables conditional rendering itself (our =2 = unset)", e_cond},
    {"DM_GFX_PIPE_SHADERS", ETR_DEF_SAME, "off", "vulkan_present.cpp: >0 asks for the shader-object path of the translator (our =0 = unset)", e_pipe_shaders},
    {"DM_GFX_DIAG", ETR_DEF_SAME, "no effect", "main.c reads only =0 (DM_DBG's guest prints off); our =1 = unset", e_diag},
    {"DM_ETERNAL_RES", ETR_DEF_SAME, "docked 1.0 / handheld 0.72", "a developer override (rs_forceResolution); =1 renders as unset: docked 1.0, handheld clamped to 0.72 (hle_args.c, hle_eternal_ui.c)", e_res},
    {"DM_GFX_PREP_SHADERS", ETR_DEF_SAME, "0 (forced)", "the translator's ahead-of-time shaders: route B forces 0 (hle_etr_vkn.c k_old_off)", e_prep},
    {"DM_ETERNAL_BINK", ETR_DEF_NEW, "off (bink_disable 1, intro skipped)", "Bink videos (hle_args.c): on in every run and game since 2.11; =0 skips them as before", e_bink},
    {"DM_RENDER_ACQUIRE_MS", ETR_DEF_NEW, "2000", "the render-context acquire's time limit (hle_svc.c); 0 (unpatched) in every run since 2.11, the deadlock it bounded is fixed by DM_RENDER_HANDOFF_FIX (default on)", e_acquire},
    {"DM_GFX_LIGHTING_WARP32", ETR_DEF_NEW, "0", "exact warp32 of the light-binning compute module where the wide ballot did not take it (hle_etr_vkn_spv.cpp; subgroup > 32 only)", e_lwarp},
    {"DM_GAME_PATCH", ETR_DEF_NEW, "none", "fwd_direct (loader.c): full lists at the six culled sites, the culling GS leaves the pre-pass (3.15), gsdead 64 KB (2.5); skipped while the compute cull runs", e_patch},
    {"DM_FRAME_PACING", ETR_DEF_NEW, "auto (fps-limit 3.12)", "VK_GOOGLE_display_timing on every present (vulkan_present.cpp namespace pace); =auto: only under the gear's limit, =0: off", e_pacing},
    {"DM_GFX_BINDLESS_HEAP", ETR_DEF_NEW, "feature not asked", "the translator's switch, but it also asked for descriptorBindingUpdateUnusedWhilePending, which route B's heaps need (vkn_heap.c): now asked at DM_VK_NATIVE=1", e_unused},
    {"DM_GFX_PARTS", ETR_DEF_NEW, "feature not asked", "as DM_GFX_BINDLESS_HEAP (the same device feature, vulkan_present.cpp)", e_unused},
    // ---- б: diagnostics, run tooling
    {"DM_DBG", ETR_DEF_DIAG, "off", "the guest's debug prints in the log (main.c, hle_svc.c)", e_dbg},
    {"DM_TOUCH_LOOK_LOG", ETR_DEF_DIAG, "off", "touch-look log lines (hle_hid.c)", e_look_log},
    {"DM_OPMODE_FORCE", ETR_DEF_DIAG, "-", "pins the mode of a run over the player's pick (hle_oe.c)", e_opmode},
    {"DM_TOUCH_REPLAY", ETR_DEF_DIAG, "off", "the touch replay of a run (TouchReplay.java, hle_eternal_ui.c)", e_touch_replay},
    {"DM_REPLAY_END_CMD", ETR_DEF_DIAG, "off", "the console command at the end of a replay (hle_eternal_ui.c)", e_end_cmd},
    {"DM_GAME_CMD_FILE", ETR_DEF_DIAG, "off", "console commands from a file (hle_eternal_ui.c), the rescue of a run", e_cmd_file},
    {"DM_VK_NATIVE_TIMELINE", ETR_DEF_DIAG, "off", "the frame timeline census (hle_etr_vkn_frame.c)", e_timeline},
    {"DM_VK_NATIVE_FPS1S", ETR_DEF_DIAG, "off", "1-second fps lines (hle_etr_vkn_tick.c)", e_fps1s},
    {"DM_LONGFRAME", ETR_DEF_DIAG, "off", "long-frame thread sampler (gfx/nvn/longframe_diag.h)", e_longframe},
    {"DM_FLK_DIAG", ETR_DEF_DIAG, "-", "a flicker census of the translator: no reader in this build", e_none},
    {"DM_GFX_CRUMBS", ETR_DEF_DIAG, "-", "the translator's crumbs: no reader in this build", e_none},
    {"DM_GFX_MEMO_GEN_VERIFY", ETR_DEF_DIAG, "-", "the translator's memo check: no reader in this build", e_none},
    {"DM_GFX_GPUCTR", ETR_DEF_DIAG, "-", "the translator's GPU counters (xbg_gpuctr.h): no reader in this build", e_none},
    {"DM_GFX_GPUCLK", ETR_DEF_DIAG, "-", "the translator's GPU clock census (xbg_gpubench.h): no reader in this build", e_none},
    // ---- в: the translator / the old HLE NVN, not in this build
    OLD("DM_GFX_GSCULL_BYPASS", TRANSLATOR " (route B: DM_VK_NATIVE_TRICULL + fwd_direct)"),
    OLD("DM_GFX_ZC_RACE", TRANSLATOR), OLD("DM_GFX_SSBO_ZC_WHOLE", TRANSLATOR), OLD("DM_GFX_BDA_GUARD", TRANSLATOR),
    OLD("DM_GFX_TEXSTREAM_USE_MIN_KB", TRANSLATOR), OLD("DM_GFX_DYN_STATE", TRANSLATOR), OLD("DM_GFX_PASS_SPLIT", TRANSLATOR),
    OLD("DM_GFX_MEMO_GEN", TRANSLATOR), OLD("DM_GFX_COMPLETION_THREAD", TRANSLATOR), OLD("DM_GFX_STAGE_SETS", TRANSLATOR),
    OLD("DM_GFX_ASYNC_PIPE", TRANSLATOR), OLD("DM_GFX_ASYNC_TEX", TRANSLATOR), OLD("DM_GFX_MT", TRANSLATOR),
    OLD("DM_CTL", "the control file of the translator and the old HLE NVN: neither in this build (route B: DM_GAME_CMD_FILE)"),
    OLD("DM_GFX_CPU_FIX", TRANSLATOR), OLD("DM_GFX_DESC_FAST", TRANSLATOR), OLD("DM_GFX_DISPATCH_RUNS", TRANSLATOR),
    OLD("DM_GFX_FCACHE", TRANSLATOR), OLD("DM_GFX_RECXL", TRANSLATOR), OLD("DM_GFX_REP_TABLE", TRANSLATOR),
    OLD("DM_GFX_ZC_VIRTUAL", TRANSLATOR " (nvn_sparse.c names it in comments only)"), OLD("DM_GFX_ZC_MIN_KB", TRANSLATOR),
    OLD("DM_GFX_ZC_STICKY", TRANSLATOR), OLD("DM_GFX_ZC_FLAT", TRANSLATOR), OLD("DM_GFX_BDA_SPARSE", TRANSLATOR),
    OLD("DM_GFX_ZC_ORDERED", TRANSLATOR), OLD("DM_GFX_BDA_MEMO", TRANSLATOR),
    {"DM_GFX_BDA", ETR_DEF_OLD, "off (route B's cull asks for it itself)", "the translator's BDA; on the device bufferDeviceAddress comes with route B's compute cull anyway, its pools addressable either way (vulkan_present.cpp, hle_etr_vkn_pool.c); differs only at DM_VK_NATIVE_CULL=0 (safe step 2), where nothing reads the addresses", e_bda},
    // ---- г: the owner decides
    {"DM_GFX_DESC_BUF", ETR_DEF_ASK, "off", "VK_EXT_descriptor_buffer for the translator; route B never uses it, but every run had it enabled on the device (vulkan_present.cpp). Unset = the device without it (cleaner, other GPUs untouched); =1 = the device exactly as in our runs", e_descbuf},
};
#undef OLD

const etr_def_row *etr_def_rows(int *n) { if (n) *n = (int)(sizeof k_rows / sizeof *k_rows); return k_rows; }
const etr_def_row *etr_def_find(const char *key) {
    for (unsigned i = 0; key && i < sizeof k_rows / sizeof *k_rows; i++) if (!strcmp(k_rows[i].key, key)) return &k_rows[i];
    return NULL;
}
const char *etr_def_cat_name(int cat) {
    switch (cat) { case ETR_DEF_SAME: return "\xd0\xb0 (same)"; case ETR_DEF_NEW: return "\xd0\xb0 (new)"; case ETR_DEF_DIAG: return "\xd0\xb1";
                   case ETR_DEF_OLD: return "\xd0\xb2"; case ETR_DEF_ASK: return "\xd0\xb3"; default: return "?"; }
}
void etr_def_effective(const etr_def_row *r, etr_def_get get, void *ctx, char *out, size_t n) {
    if (!out || !n) return;
    out[0] = 0;
    if (r && r->eff && get) r->eff(get, ctx, out, n);
}

static const char *env_get(const char *k, void *ctx) { (void)ctx; return getenv(k); }
void etr_defaults_log(void) {
    int nr = 0; const etr_def_row *r = etr_def_rows(&nr);
    char line[1000]; size_t o = 0; int part = 0;   // (item <= 299 bytes: always fits a fresh line)
    // the checked behaviour (а): one entry a key, "*" = set by the environment (dm/env or the front end)
    for (int pass = 0; pass < 2; pass++) {
        o = 0; part = 0; line[0] = 0;
        for (int i = 0; i < nr; i++) {
            const int a = r[i].cat == ETR_DEF_SAME || r[i].cat == ETR_DEF_NEW;
            if (pass == 0 ? !a : (a || !getenv(r[i].key))) continue;
            char v[200]; if (pass == 0) etr_def_effective(&r[i], env_get, NULL, v, sizeof v); else snprintf(v, sizeof v, "%s", getenv(r[i].key));
            char item[300]; int k = snprintf(item, sizeof item, "%s=%s%s", r[i].key, v, pass == 0 && getenv(r[i].key) ? " *" : "");
            if (k < 0) continue;
            if (k > (int)sizeof item - 1) k = (int)sizeof item - 1;
            if (o && o + 2 + (size_t)k >= sizeof line) {   // full: this line out, the item starts the next
                LOG("[defaults] %s %d: %s", pass == 0 ? "checked behaviour (code defaults; * = from the environment)" : "other keys the environment sets (diagnostics / obsolete / disputed)", ++part, line);
                o = 0; line[0] = 0;
            }
            if (o) { memcpy(line + o, "; ", 2); o += 2; }
            memcpy(line + o, item, (size_t)k); o += (size_t)k; line[o] = 0;
        }
        if (o) LOG("[defaults] %s %d: %s", pass == 0 ? "checked behaviour (code defaults; * = from the environment)" : "other keys the environment sets (diagnostics / obsolete / disputed)", ++part, line);
        else if (pass == 1 && !part) LOG("[defaults] other keys the environment sets: none (a player's start)");
    }
}
#endif
