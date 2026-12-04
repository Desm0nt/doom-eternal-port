package com.xiaoboluo.d2r;

import android.content.SharedPreferences;
import android.system.ErrnoException;
import android.system.Os;
import android.view.View;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.RadioGroup;
import android.widget.TextView;
import java.io.File;
import java.util.ArrayList;
import java.util.List;

// [ETERNAL] DOOM Eternal's own gear sections and their order, on the shared gear (frontend-common GearSettings / GearPages / VkDrivers /
// DriverManager, docs/FRONTEND_UNIFIED.md "Gear", frontend-common/migration/eternal.md). This file belongs to the Eternal port, not to
// frontend-common: the sync never touches it. DmActivity.gearSections returns sections(a, g). The rows are the ones DmActivity.showDoomSettings
// built before the move (same prefs in "doom_graphics" / "doom_controls", same environment), plus the shared rows every port has now:
//   dynamic resolution  pref drs (DM_DOOM_DRS at the start) + live nativeGetDrs / nativeSetDrs (hle_eternal_ui.c), and its target fps
//                       (pref drs_fps, default 45, DM_DOOM_DRS_FPS, live nativeSetDrsFps), shown while ticked
//   aspect ratio        [wide 3.12] pref aspect: auto (default; the screen's aspect, Hor+ W x 720) / 16:9 (1280 x 720, bars) / 4:3 (960 x 720) ->
//                       DM_ETERNAL_ASPECT (host/hle_etr_wide.c), next launch (GearPages.aspectRatio)
//   aim assist          pref aa (DM_AA_STRENGTH, hle_hid.c; 0 = the game's weak MP-method assist), default 1
//   Turnip options      no row: TU_DM_OPT=occ,ccu,lrz (our Turnip's patch 0001, verified on the device) unless dm/env / the shell set it
// Generic rows (GearPages): 3D resolution (DM_DOOM_RES), sharpening, Vulkan driver + the driver manager (the default is our turnip27-occ3:
// DmActivity.defaultDriver), game language, vibration, Switch mode (the pause menu's mode row too), look, dead zone, FPS counter, menu button,
// on-screen controls (opacity / size / the full layout editor / reset), menu language, [7.4 3.12] safe graphics mode (route B's ladder,
// host/hle_etr_safe.c: every GPU family). Not listed: upscale (its vulkan_present.cpp has no DM_GFX_UPSCALE), updates (no public releases),
// localPlay (no local wireless in this port).
//   [fps-limit 3.12] frame rate limit (owner 3.12): no limit (default, owner 26.11) / 30 / 45 / 60 / 90, pref fps_limit -> DM_PRESENT_MAX_HZ
//   (0 = none) at the start and live on Save (DmActivity.setFpsLimit -> PaceVote.setCap -> route B's pacer, host/hle_etr_vkn_pace.c);
//   45 / 90 are offered where the display has a mode at a multiple (90 Hz), which the window then asks for (PaceVote, perf_android.c vote).
final class EternalGear {
    private EternalGear() {}
    static final float[] RES_FRACTIONS = {1.0f, 0.85f, 0.75f, 0.67f};
    static final String[] RES_LABELS = {"100% (720p)", "85% (612p)", "75% (540p)", "67% (480p)"};
    static final float[] AA_STRENGTHS = {0f, 0.5f, 1.0f, 1.5f, 2.0f};
    static final String[] AA_LABELS = {null /* gear_aa_switch */, "0.5", "1", "1.5", "2"};
    // [lang 4.12] all ten languages of the game RomFS (host/hle_oe.c: pt -> "pt", pl -> "ko" + host/hle_etr_wide.c dm_etr_lang_patch: the Korean row -> "polish")
    static final String[] LANG_CODES = {"", "en-US", "ru", "fr", "de", "it", "es-ES", "es-419", "pt-BR", "pl", "ja"};
    static final String[] LANG_LABELS = {null /* gear_lang_system */, "English", "Русский", "Français", "Deutsch", "Italiano", "Español (España)",
                                         "Español (Latinoamérica)", "Português (Brasil)", "Polski", "日本語"};   // game languages keep their own names
    static final int[] DRS_FPS = {30, 45, 60};   // [ETERNAL ui2] DRS target (DM_DOOM_DRS_FPS)
    static final int DRS_FPS_DEFAULT = 45;       // hle_eternal_ui.c default too
    static final int[] FPS_LIMITS = {0, 30, 45, 60, 90};   // [fps-limit 3.12] 0 = no limit (GearPages.fpsLimit, DM_PRESENT_MAX_HZ)
    static final int FPS_LIMIT_DEFAULT = 0;                  // owner 26.11: route B runs without a frame cap unless the player picks one
    static final String DEFAULT_DRIVER = "turnip27-occ3", DEFAULT_TU_DM_OPT = "occ,ccu,lrz";

    // The dialog, top to bottom (and the start environment in the same order)
    static List<GearSettings.Section> sections(DmActivity a, GearSettings g) {
        List<GearSettings.Section> l = new ArrayList<>();
        l.add(new Drs(a));
        l.add(GearPages.fpsLimit(FPS_LIMITS, FPS_LIMIT_DEFAULT));   // [fps-limit 3.12]
        l.add(GearPages.renderScale(RES_FRACTIONS, RES_LABELS, "DM_DOOM_RES", null));
        l.add(GearPages.aspectRatio("DM_ETERNAL_ASPECT", 1));   // [wide 3.12] auto (Hor+ to the screen) / 16:9 (default, owner 3.12: fewer pixels) / 4:3, next launch (host/hle_etr_wide.c)
        l.add(GearPages.sharpen());
        if (a.drivers() != null) l.add(GearPages.driver(a.drivers()));
        l.add(turnipOptions());
        l.add(GearPages.safeMode(a));   // [ETERNAL 7.4] route B's safe-mode ladder: off / auto / on (hle_etr_safe.c; shown when the native side answers)
        l.add(GearPages.gameLanguage(LANG_CODES, LANG_LABELS, false));   // [lang 4.12] eleven entries: a column
        l.add(aimAssist());
        l.add(GearPages.rumble());
        l.add(GearPages.opmode(a, null, null));
        l.add(GearPages.look(null));
        l.add(GearPages.deadzone());
        l.add(GearPages.fpsCounter());
        l.add(GearPages.gearButton());
        l.add(GearPages.padControls());
        l.add(GearPages.menuLanguage());
        return l;
    }

    // The default driver: our patched Turnip when its package is installed (bundled in the APK, -PdmDriverAssets), else the shared rule
    // per GPU (VkDrivers.gpuDefault: system on a non-Adreno). Owner rule: Eternal keeps occ3 as its default.
    static String defaultDriver(VkDrivers d) {
        return VkDrivers.hasDriverLib(new File(d.dir(), DEFAULT_DRIVER)) ? DEFAULT_DRIVER : d.gpuDefault();
    }

    // ---- dynamic resolution: switched live (nativeSetDrs), its target fps shown while ticked (nativeSetDrsFps), both kept for the next start
    static final class Drs implements GearSettings.Section {
        final DmActivity a; CheckBox drs; RadioGroup fps;
        Drs(DmActivity a) { this.a = a; }
        public void build(GearSettings g, LinearLayout box) {
            SharedPreferences p = g.gamePrefs();
            int now = -1; try { if (a.libraryLoaded()) now = DmActivity.nativeGetDrs(); } catch (Throwable t) { android.util.Log.e("dm", "nativeGetDrs: " + t); }
            drs = g.check(box, g.when(g.t("Динамическое разрешение (снижает 3D при нагрузке)", "Dynamic resolution (lowers the 3D resolution under load)"), true),
                now >= 0 ? now == 1 : p.getBoolean("drs", false));
            TextView fpsH = g.heading(box, g.whenKey("gear_drs_target", true));
            String[] labels = new String[DRS_FPS.length]; for (int i = 0; i < DRS_FPS.length; i++) labels[i] = String.valueOf(DRS_FPS[i]);
            fps = g.radios(box, labels, GearSettings.indexOf(DRS_FPS, p.getInt("drs_fps", DRS_FPS_DEFAULT), DRS_FPS.length - 1), true);
            Runnable show = () -> { int v = drs.isChecked() ? View.VISIBLE : View.GONE; fpsH.setVisibility(v); fps.setVisibility(v); };
            show.run(); drs.setOnCheckedChangeListener((b, c) -> show.run());
        }
        public void save(GearSettings g, SharedPreferences.Editor game, SharedPreferences.Editor pad) {
            game.putBoolean("drs", drs.isChecked()).putInt("drs_fps", DRS_FPS[GearSettings.picked(fps)]);
        }
        public void after(GearSettings g) {
            if (!a.libraryLoaded() || !a.started()) return;
            int f = DRS_FPS[GearSettings.picked(fps)];
            try { DmActivity.nativeSetDrsFps(f); DmActivity.nativeSetDrs(drs.isChecked()); android.util.Log.i("dm", "[java] DRS " + (drs.isChecked() ? "on, target " + f + " fps" : "off")); }
            catch (Throwable t) { android.util.Log.e("dm", "nativeSetDrs: " + t); }
        }
        public void env(GearSettings g) throws ErrnoException {
            SharedPreferences p = g.gamePrefs();
            if (p.getBoolean("drs", false)) Os.setenv("DM_DOOM_DRS", "1", true); else Os.unsetenv("DM_DOOM_DRS");
            Os.setenv("DM_DOOM_DRS_FPS", String.valueOf(p.getInt("drs_fps", DRS_FPS_DEFAULT)), true);   // used while the DRS is on
        }
    }

    // ---- aim assist strength (hle_hid.c DM_AA_STRENGTH: the game's single-player assist scaled; 0 = the game's weak MP-method assist), next launch
    static GearSettings.Section aimAssist() {
        return new GearSettings.Section() {
            RadioGroup g;
            public void build(GearSettings s, LinearLayout box) {
                s.heading(box, s.whenKey("gear_aa", false));
                String[] l = AA_LABELS.clone(); l[0] = s.s("gear_aa_switch");
                g = s.radios(box, l, GearSettings.nearest(AA_STRENGTHS, s.gamePrefs().getFloat("aa", 1.0f)), true);
            }
            public void save(GearSettings s, SharedPreferences.Editor game, SharedPreferences.Editor pad) { game.putFloat("aa", AA_STRENGTHS[GearSettings.picked(g)]); }
            public void env(GearSettings s) throws ErrnoException { Os.setenv("DM_AA_STRENGTH", String.valueOf(s.gamePrefs().getFloat("aa", 1.0f)), true); }
        };
    }

    // ---- [ETERNAL drv] our Turnip's patch 0001 options (TU_DM_OPT): the ones verified on the device; dm/env (TU_DM_OPT=...) overrides. No row.
    static GearSettings.Section turnipOptions() {
        return new GearSettings.Section() {
            public void build(GearSettings s, LinearLayout box) {}
            public void env(GearSettings s) throws ErrnoException { Os.setenv("TU_DM_OPT", DEFAULT_TU_DM_OPT, false); }
        };
    }
}
