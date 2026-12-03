// 安卓外壳：一个全屏横屏的 SurfaceView，原生层（libdm.so，dm/android/jni_android.c）跑宿主与游戏。
// 对应 iOS 的 main.m（启动链）与 front_ios.m（视图、触屏、生命周期）；本类只做系统对接，游戏逻辑与界面都在原生层。
// Android shell: a full-screen landscape SurfaceView; the native layer (libdm.so, dm/android/jni_android.c) runs the host and the game.
// Counterpart of iOS's main.m (startup chain) and front_ios.m (view, touch, lifecycle); this class only does system integration, game logic and UI are all in the native layer.
package com.xiaoboluo.d2r;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.net.Uri;
import android.hardware.display.DisplayManager;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.text.Editable;
import android.text.InputType;
import android.text.SpanWatcher;
import android.text.Spannable;
import android.text.Spanned;
import android.text.TextWatcher;
import android.view.inputmethod.BaseInputConnection;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.TextView;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.content.SharedPreferences;
import android.widget.EditText;
import android.widget.FrameLayout;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Locale;

public class DmActivity extends Activity implements SurfaceHolder.Callback, DisplayManager.DisplayListener, InputManager.InputDeviceListener, FrontMenu.Host, FrontMenu.Owner, GearHost, DoomPadView.MapHost {
    static final boolean ETERNAL = "eternal".equals(BuildConfig.DM_GAME);   // [ETERNAL] DOOM Eternal: the DOOM front end, own data folder
    static final boolean DOOM = "doom".equals(BuildConfig.DM_GAME) || ETERNAL;
    static final String DATA_DIR = ETERNAL ? "DOOM Eternal Mobile" : "DOOM Mobile";   // [DOOM] Download/<DATA_DIR>/{romfs,dm,drivers}
    private DoomPadView doomPad;
    static native int nativeStart(String filesDir, String extDir, String romfsSrc, String lang);
    static native String nativeStartDetail();   // [relmods 3.12, port-common start-files-check] start code -11: the RomFS files to copy again, one per line (jni_android.c)
    // [ETERNAL 7.4 3.12] route B's GPU safe-mode ladder (host/hle_etr_safe.c through jni_android.c; frontend-common SafeMode / DmGuard / GearPages.safeMode):
    // this start's decision and the next in-process note. Not in the other games' libraries (the overrides below catch that).
    static native String nativeSafeModeStatus();
    static native String nativeSafeModeEvent();
    static native void nativeSurface(Object surface, int w, int h);
    static native void nativeRefresh(float hz);
    static native void nativeFrameStats(float[] out);   // [DOOM] {fps, mean ms, max ms, GPU ms} over the last 0.5 s; [fps 29.11] + {CPU ms, CPU kind} when the array holds 6 (FpsOverlay.N)
    static native void nativeTouch(int n, int[] ids, float[] xs, float[] ys);
    static native void nativeFocus(int ev);
    static native void nativeTextResult(long id, boolean accepted, String text);
    // Platform services (jni_android.c): rumble needs the application Context; the motion sensors the display rotation; game controllers
    // (gamepad / joystick / d-pad sources) go to the native side, which answers whether the game took a key.
    // [front] The unified front end (frontend-common, docs/FRONTEND_UNIFIED.md; the same names and signatures as nx2android's front_android.c): the
    // pause menu holds the game (nativeHold), the graceful exit (nativeQuit), the Switch operation mode live (nativeOpmode / nativeSetOpmode)
    static native void nativeHold(boolean on);
    static native void nativeQuit();
    static native int nativeOpmode();
    static native void nativeSetOpmode(int mode);
    // [ETERNAL ui2] dynamic resolution live, as DOOM 2016's gear (hle_eternal_ui.c): the game's rs_enable (-1 not known yet) and the DRS target fps
    static native int nativeGetDrs();
    static native boolean nativeSetDrs(boolean on);
    static native void nativeSetDrsFps(int fps);
    static final String FRONT_DATA_DIR = "DOOM Eternal Mobile";   // Download/<this>: the player's data folder; save exports go to its saves/
    private FrontMenu front;
    private SaveTransfer saves;
    static native void nativeContext(Object context);
    static native void nativeRotation(int rotation);
    static native boolean nativePadKey(int device, int keyCode, boolean down);
    static native void nativePadAxes(int device, float x, float y, float z, float rz, float lt, float rt, float hatX, float hatY);
    static native void nativePadRemoved(int device);
    static native boolean nativeLookDelta(float dxDp, float dyDp, float tiltSecPerDp);   // [DOOM] DoomPadView look -> the game's gyro aim channel (hle_hid.c); false = use the stick
    static native void nativeReplayDone(boolean ok);   // [replay 28.11] TouchReplay finished -> DM_REPLAY_END_CMD (hle_eternal_ui.c)
    static native long nativeAnchor(int kind, int n);   // [replay 27.11] game anchors (jni_android.c / hle_eternal_ui.c console Printf hook) for TouchReplay
    // [map 27.11] the game's map screen (automap) is open: hle_eternal_ui.c dm_eternal_map_open; DoomPadView asks at every touch (MapHost) and then
    // plays touch look out on the right stick (rotate) and holds ZR / ZL on a two-finger spread / pinch (zoom in / out)
    static native boolean nativeMapOpen();
    @Override public boolean padMapOpen() { return libraryLoaded && nativeMapOpen(); }

    private static WeakReference<DmActivity> current = new WeakReference<>(null);
    private static volatile int bootFailure;
    private AlertDialog inputDialog;

    private SurfaceView view;
    private FrameLayout gameFrame;
    private TouchOverlay touchOverlay;
    private boolean started;
    private boolean importing;
    private boolean libraryLoaded;
    private boolean resumed;
    private DisplayManager displays;
    private InputManager inputs;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        // 调试包：am start … --ez dmArtDump true 只把触屏控件底图写到 files/dm/artdump/ 就退出（dm/android/tools/art_compare.sh 用）
        // Debug builds: am start … --ez dmArtDump true only writes the touch control art to files/dm/artdump/ and exits (used by dm/android/tools/art_compare.sh)
        if (BuildConfig.DEBUG && getIntent().getBooleanExtra("dmArtDump", false)) {
            try { new TouchOverlay(this, null, null).dumpArt(new File(getFilesDir(), "dm/artdump")); } catch (IOException e) { android.util.Log.e("dm", "art dump: " + e); }
            finish(); return;
        }
        current = new WeakReference<>(this);
        drivers = new VkDrivers(this);   // [front] the shared gear's driver choice, crash guard and driver manager (GearHost.drivers)
        if (ETERNAL) { safe = new SafeMode(this); safe.atStart(getIntent()); }   // [ETERNAL 7.4] a graphics failure of an earlier run (its notice comes after nativeStart)
        displays = getSystemService(DisplayManager.class);
        if (displays != null) displays.registerDisplayListener(this, null);
        inputs = getSystemService(InputManager.class);
        if (inputs != null) inputs.registerInputDeviceListener(this, null);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // [adpf] Read only: the mode the system's game service gives us (the manifest already declares appCategory="game" / isGame; HyperOS's
        // joyose ignores both without its whitelist). 0 unsupported, 1 standard, 2 performance, 3 battery, 4 custom. Sustained performance mode is
        // deliberately not requested (it caps clocks lower for steadiness).
        try {
            android.app.GameManager gm = getSystemService(android.app.GameManager.class);
            android.util.Log.i("dm", "[perf] GameManager game mode " + (gm != null ? gm.getGameMode() : -1) + " (0 unsupported, 1 standard, 2 performance, 3 battery, 4 custom)");
        } catch (Throwable t) { android.util.Log.i("dm", "[perf] GameManager unavailable: " + t); }
        getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        // [from DOOM 2016 issue #38 / D3 issue #23, KB APP-13] on API 30+ decorFitsSystemWindows defaults to true: the content is inset by the camera
        // cutout even with LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS and a strip of the window background stays at the cutout side (Android 11-14).
        if (android.os.Build.VERSION.SDK_INT >= 30) getWindow().setDecorFitsSystemWindows(false);
        getWindow().setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(android.graphics.Color.BLACK));
        view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        gameFrame = new FrameLayout(this);
        gameFrame.addView(view, new FrameLayout.LayoutParams(-1, -1));
        setContentView(gameFrame);
        immersiveBars();
        // [front] Back (the key, the gesture) opens / closes the pause menu; targetSdk 36 delivers it only through this callback on Android 13+
        if (DOOM && android.os.Build.VERSION.SDK_INT >= 33) getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::backPressed);
    }

    // ---- [front] FrontMenu.Host: what the pause menu asks of this port (frontend-common, docs/FRONTEND_UNIFIED.md)
    private void backPressed() { if (front != null && started) front.back(); else finish(); }
    @Override public void onBackPressed() { if (DOOM) backPressed(); else super.onBackPressed(); }
    @Override public FrontMenu frontMenu() { return front; }
    @Override public boolean ready() { return started; }
    @Override public void hold(boolean on) { if (!libraryLoaded) return; try { nativeHold(on); } catch (UnsatisfiedLinkError e) { android.util.Log.e("dm", "nativeHold missing: the game is not paused (" + e.getMessage() + ")"); } }
    @Override public void gameSettings() { new GearSettings(this).show(); }   // [front] the shared gear dialog (EternalGear's rows)
    @Override public FrontMenu.Saves saves() { if (saves == null) saves = SaveTransfer.forGame(this, DATA_DIR); return saves; }
    @Override public void quit() {
        android.util.Log.i("dm", "[java] quit from the pause menu");
        try { if (libraryLoaded) nativeQuit(); } catch (UnsatisfiedLinkError e) { /* an older library: just end */ }
        finishAndRemoveTask(); System.exit(0);
    }
    @Override public void immersive() { immersiveBars(); }
    // a save import asked for in the pause menu: done at the start, before the library loads and the game runs (SaveTransfer.applyPending)
    // [5.5f.5 / review 21] on the saves' worker thread (it copies the old and the chosen save): the UI thread stays free, startHost waits for it
    // (savesBusy) and runs again when it is done; an Activity recreated meanwhile queues behind the same worker and finds nothing left to do
    private boolean savesChecked, savesBusy;
    private boolean pendingImportBusy() {   // true = the import runs now, startHost comes back when it is done
        if (savesChecked) return false;
        SaveTransfer st = (SaveTransfer) saves();
        if (!st.needsWork()) { savesChecked = true; return false; }
        savesBusy = true;
        android.util.Log.i("dm", "[saves] a pending save import: done on the worker thread before the game starts");
        st.applyPendingAsync(this, imp -> {
            savesBusy = false; savesChecked = true;
            if (isFinishing() || isDestroyed()) return;
            if (imp != null) android.widget.Toast.makeText(this, imp.startsWith("!") ? imp.substring(1) : imp, android.widget.Toast.LENGTH_LONG).show();
            startHost(); });
        return true;
    }
    @Override public String gameName() { return "DOOM Eternal"; }
    // [front] the mode row: the Switch operation mode, live (nativeSetOpmode -> hle_oe.c dm_set_opmode: the game gets notifications 30 / 31, as a
    // Switch put into / taken out of its dock); docked stays the default; a handheld pick is kept ("front_opmode") and set as DM_OPMODE=0 at the next start
    @Override public int modeKind() { return FrontMenu.MODE_OPMODE; }
    @Override public boolean docked() {
        try { if (libraryLoaded && started) return nativeOpmode() != 0; } catch (UnsatisfiedLinkError e) { /* the library has no nativeOpmode */ }
        return doomPrefs().getInt("front_opmode", 1) != 0;
    }
    @Override public boolean setDocked(boolean on) { return GearPages.setOpmode(this, on, DmActivity::nativeSetOpmode); }   // the gear's Switch mode row too

    private void immersiveBars() {
        WindowInsetsController c = getWindow().getInsetsController();
        if (c != null) { c.hide(WindowInsets.Type.systemBars()); c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE); }
    }

    // 资源在玩家放的位置读（缺省 Download/S2X/D2R Mobile/data），要「所有文件访问」权限；没有就引导去系统设置页，回来再启动
    // Resources are read where the player put them (default Download/S2X/D2R Mobile/data), which needs "all files access"; without it, guide the player to the system settings page and start after returning
    private boolean ensureFileAccess() {
        if (Environment.isExternalStorageManager()) return true;
        TextView t = new TextView(this);
        t.setText(R.string.dmAndroidPermission);
        t.setTextSize(20); t.setPadding(64, 64, 64, 64);
        t.setOnClickListener(v -> startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName()))));
        setContentView(t);
        return false;
    }

    // 导入包：玩家在电脑上用 dm/tools/d2rm_android.py 和自己的游戏文件做出 android 文件夹，拷到 Download/S2X/D2R Mobile/ 下；
    // 这里把它拷进内部目录 files/dm/（out、shaders、overlay、derived.tsv、pack_info.txt）。pack_info.txt 与已导入的逐字相同就不再拷。
    // 先拷到 files/dm/import.part/，齐了再逐项换上，pack_info.txt 最后放：中途被杀或空间不够，下次打开从头再导，不会用到半份。
    // 原生库加载之前做：不含游戏内容的发布包，几张表在库加载时就从 derived.tsv 读（dm/host/dm_derived_rt.h）。
    // Import pack: the player makes the android folder on a computer with dm/tools/d2rm_android.py and their own game files and copies it to
    // Download/S2X/D2R Mobile/; this copies it into the internal files/dm/ (out, shaders, overlay, derived.tsv, pack_info.txt). Nothing is copied
    // when pack_info.txt is the same as the imported one. It goes to files/dm/import.part/ first and replaces the items one by one once complete,
    // pack_info.txt last: if the app is killed or runs out of space, the next start imports again and half a copy is never used.
    // Done before the native library loads: in the release APK without game content, a few tables are read from derived.tsv at load time.
    private static final String[] IMPORT_ITEMS = {"out", "shaders", "overlay", "derived.tsv", "pack_info.txt"};

    private static String readText(File f) {
        try { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); } catch (IOException e) { return null; }
    }

    private static String packProduct(String info) {
        if (info != null) for (String line : info.split("\n")) if (line.startsWith("PRODUCT=")) return line.substring(8).trim();
        return null;
    }

    // true = 可以接着启动；false = 正在导入或已显示错误
    // true = startup can continue; false = importing, or an error is shown
    private boolean ensureImported(File source) {
        if (importing) return false;
        File runtime = new File(getFilesDir(), "dm");
        String want = readText(new File(source, "pack_info.txt")), have = readText(new File(runtime, "pack_info.txt"));
        if (want != null && !want.equals(have)) {
            String product = packProduct(want);
            if (!BuildConfig.DM_PRODUCT.equals(product)) { showStartError(getString(R.string.dmAndroidImportVersion, product)); return false; }
            importing = true;
            TextView t = new TextView(this);
            t.setTextSize(20); t.setPadding(64, 64, 64, 64); t.setText(getString(R.string.dmAndroidImporting, 0));
            setContentView(t);
            new Thread(() -> {
                String error = null;
                try { importPack(source, runtime, percent -> runOnUiThread(() -> t.setText(getString(R.string.dmAndroidImporting, percent)))); }
                catch (IOException e) { error = e.getMessage() == null ? e.toString() : e.getMessage(); }
                String failure = error;
                runOnUiThread(() -> {
                    importing = false;
                    if (failure != null) showStartError(getString(R.string.dmAndroidImportFailed, failure));
                    else startHost();
                });
            }, "dm-import").start();
            return false;
        }
        // 已导入的是给别的版本做的（App 升级了、导入包没重做）：同样要重做导入包。开发时直接推进来的没有 pack_info.txt，不核
        // The imported pack was made for another version (the app was updated, the pack was not remade): it has to be remade too.
        // Files pushed directly during development have no pack_info.txt and are not checked
        String product = packProduct(have);
        if (have != null && !BuildConfig.DM_PRODUCT.equals(product)) { showStartError(getString(R.string.dmAndroidImportVersion, product)); return false; }
        return true;
    }

    private interface Progress { void percent(int p); }

    private static void importPack(File source, File runtime, Progress progress) throws IOException {
        for (String item : IMPORT_ITEMS) if (!new File(source, item).exists()) throw new IOException("missing " + item);
        File part = new File(runtime, "import.part");
        deleteTree(part);
        long sum = 0;
        for (String item : IMPORT_ITEMS) sum += treeSize(new File(source, item));
        final long total = sum;
        long[] done = {0}; int[] shown = {-1};
        byte[] buffer = new byte[1 << 20];
        for (String item : IMPORT_ITEMS) copyTree(new File(source, item), new File(part, item), buffer, bytes -> {
            done[0] += bytes;
            int p = (int) (done[0] * 100 / Math.max(1, total));
            if (p != shown[0]) { shown[0] = p; progress.percent(p); }
        });
        for (String item : IMPORT_ITEMS) {
            File from = new File(part, item), to = new File(runtime, item);
            deleteTree(to);
            if (!from.renameTo(to)) throw new IOException("rename " + item);
        }
        deleteTree(part);
    }

    private interface Copied { void bytes(long n); }

    private static long treeSize(File f) {
        if (!f.isDirectory()) return f.length();
        long n = 0; File[] list = f.listFiles();
        if (list != null) for (File c : list) n += treeSize(c);
        return n;
    }

    private static void copyTree(File from, File to, byte[] buffer, Copied copied) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("mkdir " + to.getName());
            File[] list = from.listFiles();
            if (list == null) throw new IOException("list " + from.getName());
            for (File c : list) copyTree(c, new File(to, c.getName()), buffer, copied);
            return;
        }
        File parent = to.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("mkdir " + parent.getName());
        try (InputStream in = new FileInputStream(from); OutputStream out = new FileOutputStream(to)) {
            for (int n; (n = in.read(buffer)) > 0; ) { out.write(buffer, 0, n); copied.bytes(n); }
        }
    }

    private static void deleteTree(File f) throws IOException {
        File[] list = f.isDirectory() ? f.listFiles() : null;
        if (list != null) for (File c : list) deleteTree(c);
        if (f.exists() && !f.delete()) throw new IOException("delete " + f.getName());
    }


    // ---- [front] GearHost: the shared gear dialog (frontend-common GearSettings / GearPages / VkDrivers / DriverManager, docs/FRONTEND_UNIFIED.md
    // "Gear", frontend-common/migration/eternal.md); Eternal's own rows (dynamic resolution, aim assist, TU_DM_OPT) and the order are EternalGear.java.
    // Prefs as before the move: "doom_graphics" (res, sharpen, drs, drs_fps, driver, lang, aa, rumble, front_opmode) and the pad's "doom_controls".
    private VkDrivers drivers;   // made in onCreate: the start's driver choice, the crash guard, the gear's list and the driver manager
    private final float[] gearStats = new float[4];
    private SharedPreferences doomPrefs() { return getSharedPreferences("doom_graphics", MODE_PRIVATE); }
    @Override public android.app.Activity activity() { return this; }
    @Override public String dataDirName() { return FRONT_DATA_DIR; }   // Download/DOOM Eternal Mobile: drivers/ imported from there (as before)
    @Override public SharedPreferences gamePrefs() { return doomPrefs(); }
    @Override public FrontMenu.Pad pad() { return doomPad; }
    @Override public FrontMenu front() { return front; }
    @Override public boolean libraryLoaded() { return libraryLoaded; }
    @Override public boolean started() { return started; }
    // [ETERNAL 7.4 3.12] the safe-mode ladder for the shared front end (GearHost.safeMode / safeModeStatus / safeModeEvent)
    private SafeMode safe;
    @Override public SafeMode safeMode() { return safe; }
    @Override public boolean safeModeAnyGpu() { return true; }   // [3.12] owner: off / auto / on in the gear on any GPU (route B ladder)
    @Override public String safeModeStatus() { if (!libraryLoaded) return null; try { return nativeSafeModeStatus(); } catch (UnsatisfiedLinkError e) { return null; } }
    @Override public String safeModeEvent() { if (!libraryLoaded) return null; try { return nativeSafeModeEvent(); } catch (UnsatisfiedLinkError e) { return null; } }
    @Override public void crumb(String line) { android.util.Log.i("dm", "[java] " + line); }   // Eternal has no nativeLog: logcat
    @Override public VkDrivers drivers() { return drivers; }
    @Override public java.util.List<GearSettings.Section> gearSections(GearSettings g) { return EternalGear.sections(this, g); }
    @Override public float[] frameStats() { try { nativeFrameStats(gearStats); } catch (Throwable t) { gearStats[0] = 0; } return gearStats; }
    // [fps-limit 3.12] the gear's frame rate limit applies live (GearPages.fpsLimit after Save): route B's pacer through PaceVote's native
    // (perf_android.c nativeSetCap -> host/hle_etr_vkn_pace.c nvn_present_cap_set); the window's display mode follows the vote (PaceVote)
    @Override public boolean fpsLimitLive() { return true; }
    @Override public void setFpsLimit(int hz) { if (libraryLoaded) PaceVote.setCap(hz); }
    // [ETERNAL drv] our patched Turnip (bundled turnip27-occ3) stays the default (owner rule); without its package the shared rule per GPU
    @Override public String defaultDriver(VkDrivers d) { return EternalGear.defaultDriver(d); }
    // no automatic background downloads from DOOM 2016's drivers/manifest.json (Eternal never had them; the APK bundles occ3); the manager's
    // "Download…" (driverSourcesUrl, the player's own choice) stays
    @Override public String driverManifestUrl() { return null; }
    @Override public boolean driverMultiPick() { return true; }   // "Install from file" takes several zips: onActivityResult hands the Intent
    // driverStatus(): default null - Eternal's vk_driver.c is the older one without dm_vk_driver_status (no nativeDriverStatus): the driver row
    // then has no "In use now: ..." line and the crash guard clears on the first presented frame (frameStats) instead
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == DriverManager.REQ_ZIP) DriverManager.picked(this, result == RESULT_OK ? data : null);   // the driver manager's "Install from file": one zip or several
    }

    private void startHost() {
        if (bootFailure != 0) { showBootFailure(); return; }
        if (started || importing || savesBusy || !resumed || !ensureFileAccess()) return;
        File downloads = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
        if (!DOOM && !libraryLoaded && !ensureImported(new File(downloads, "S2X/D2R Mobile/android"))) return;
        if (gameFrame.getParent() == null) setContentView(gameFrame);
        if (!libraryLoaded) {
            // 与 jni_android.c 选运行目录同一条规则：内部目录有主程序就用内部目录，否则用外部私有目录
            // Same rule as jni_android.c's choice of runtime directory: internal storage when it has the main module, otherwise external private storage
            File ext = getExternalFilesDir(null), internal = new File(getFilesDir(), "dm");
            File runtime = new File(internal, "out/main.patched.bin").canRead() || ext == null ? internal : new File(ext, "dm");
            try { Os.setenv("DM_DERIVED", new File(runtime, "derived.tsv").getAbsolutePath(), true); } catch (ErrnoException e) { showStartError(getString(R.string.dmAndroidStorage)); return; }
            if (DOOM) { if (pendingImportBusy()) return; GearSettings.applyEnv(this); }   // [front] a requested save import first (off the UI thread, startHost comes back); then every gear section's environment (EternalGear)
            try { System.loadLibrary("dm"); libraryLoaded = true; }
            catch (UnsatisfiedLinkError error) { showStartError(getString(R.string.dmAndroidLibrary)); return; }
            nativeContext(getApplicationContext());
        }
        if (DOOM && doomPad == null) { doomPad = new DoomPadView(this);
            doomPad.setMapPinch(android.view.KeyEvent.KEYCODE_CTRL_LEFT, android.view.KeyEvent.KEYCODE_SHIFT_LEFT);   // [map 27.11] the automap: ZR zooms in, ZL out
            // [anrfix] the pad is drawn on its own surface and thread (PadSurface.java), above the game's surface and below the window; the UI thread
            // then draws nothing while the game runs and cannot be held by HWUI waiting for a GPU our Vulkan work occupies (the ANR of nrec4-b1).
            // Debug extras: --ez dmPadHwui true = the old drawing on the window; --ei dmPadStallMs N = the pad's draw thread sleeps N ms holding a buffer.
            boolean hwui = getIntent().getBooleanExtra("dmPadHwui", false);
            PadSurface.stallMs = Math.max(0, getIntent().getIntExtra("dmPadStallMs", 0));
            if (!hwui) gameFrame.addView(doomPad.attachSurface(), new FrameLayout.LayoutParams(-1, -1));
            android.util.Log.i("dm", "[java] pad drawn " + (hwui ? "on the window (HWUI, dmPadHwui)" : "on its own surface (draw thread dm-pad-draw)") + (PadSurface.stallMs > 0 ? ", test stall " + PadSurface.stallMs + " ms" : ""));
            gameFrame.addView(doomPad, new FrameLayout.LayoutParams(-1, -1)); updatePadVisibility();   // [DOOM] on-screen controller
            front = new FrontMenu(this, this, doomPad, gameFrame); }   // [front] the pause menu over it (the gear button opens it)
        if (touchOverlay == null && !DOOM) {   // [DOOM] the D2R touch layout does not apply; a DOOM layout comes later
            int[] gameIds = {R.string.dmAndroidAttack, R.string.dmAndroidSkill1, R.string.dmAndroidSkill2, R.string.dmAndroidSkill3, R.string.dmAndroidSkill4,
                R.string.dmAndroidPortal, R.string.dmAndroidPotion1, R.string.dmAndroidPotion2, R.string.dmAndroidPotion3, R.string.dmAndroidPotion4,
                R.string.dmAndroidMenu, R.string.dmAndroidMap, R.string.dmAndroidMove, R.string.dmAndroidSwap, R.string.dmAndroidDifficulty};
            int[] navIds = {R.string.dmConfirm, R.string.dmAndroidBack, R.string.dmAndroidAction, R.string.dmAndroidBind, R.string.dmAndroidNext};
            String[] gameLabels = new String[gameIds.length], navLabels = new String[navIds.length];
            for (int i = 0; i < gameIds.length; i++) gameLabels[i] = getString(gameIds[i]);
            for (int i = 0; i < navIds.length; i++) navLabels[i] = getString(navIds[i]);
            touchOverlay = new TouchOverlay(this, gameLabels, navLabels);
            touchOverlay.setOnApplyWindowInsetsListener((v, insets) -> {
                android.graphics.Insets safe = insets.getInsets(WindowInsets.Type.displayCutout());
                touchOverlay.setSafeInsets(safe.left, safe.right, safe.bottom);
                return insets;
            });
            gameFrame.addView(touchOverlay, new FrameLayout.LayoutParams(-1, -1));
            touchOverlay.requestApplyInsets();
        }
        if (!view.getHolder().getSurface().isValid() || view.getWidth() <= 0 || view.getHeight() <= 0) return;
        File ext = getExternalFilesDir(null);
        if (ext == null) { showStartError(getString(R.string.dmAndroidStorage)); return; }
        nativeSurface(view.getHolder().getSurface(), view.getWidth(), view.getHeight());
        updateRefresh();
        // 资源目录缺省 Download/S2X/D2R Mobile/data；没有这个目录、而早先的 Download/data 在时沿用早先的位置，已装好的手机不必搬数据。
        // 按目录判断而不按 .build.config：它也可以由导入的覆盖层提供，资源目录里就没有。
        // The resource directory defaults to Download/S2X/D2R Mobile/data; when that directory does not exist but the earlier
        // Download/data does, the earlier one is kept, so existing installs need not move their data. The test is the directory,
        // not .build.config: the imported overlay can provide that file, and then the resource directory has none.
        File data = new File(downloads, "S2X/D2R Mobile/data"), earlier = new File(downloads, "data");
        if (!data.isDirectory() && earlier.isDirectory()) data = earlier;
        String src = DOOM ? new File(downloads, DATA_DIR).getAbsolutePath() : data.getAbsolutePath();   // [DOOM] Download/DOOM Mobile/{romfs,dm}
        int result = nativeStart(getFilesDir().getAbsolutePath(), ext.getAbsolutePath(), src, Locale.getDefault().toLanguageTag());
        if (result < 0) {
            if (ETERNAL && result == -11) {   // [relmods 3.12 start-files-check] RomFS files missing or cut short by the copy: name them
                String files = ""; try { files = nativeStartDetail(); } catch (Throwable t) { /* older native */ }
                showStartError(getString(R.string.etr_start_damaged_files, files)); return;
            }
            int resource = switch (result) {
                // [relmods 3.12] Eternal's own texts (Download/DOOM Eternal Mobile, setup): the shared ones name d2r's folder and d2rm_android.py
                case -2 -> ETERNAL ? R.string.etr_start_missing_data : R.string.dmAndroidMissingData;
                case -3 -> ETERNAL ? R.string.etr_start_missing_modules : R.string.dmAndroidMissingModules;
                case -4 -> ETERNAL ? R.string.etr_start_missing_shaders : R.string.dmAndroidMissingShaders;
                case -5 -> R.string.dmAndroidMissingConfig;
                case -9 -> R.string.dmAndroidMissingOverlay;
                case -10 -> R.string.dmAndroidInvalidOverlay;
                default -> 0;
            };
            showStartError(resource == 0 ? getString(R.string.dmAndroidStartFailed, result) : getString(resource)); return;
        }
        started = true;
        TouchReplay.onEnd = ok -> { try { nativeReplayDone(ok); } catch (Throwable t) { } };
        TouchReplay.begin(this, (name, n) -> {   // [replay 27.11] DM_TOUCH_REPLAY / DM_TOUCH_RECORD (frontend-common TouchReplay.java)
            for (int k = 0; k < TouchReplay.ANCHOR_NAMES.length; k++) if (TouchReplay.ANCHOR_NAMES[k].equals(name)) {
                try { return nativeAnchor(k, n); } catch (UnsatisfiedLinkError e) { return -1; } }
            return -1; });
        PaceVote.install(this, resumed);        // [pace-vote] the window's display mode follows the frame cap (eco 30 -> 60 Hz; uncapped DM_VK_NATIVE=1 / 60: no request)
        if (DOOM) drivers.gameStarted(view, () -> { if (safe != null) safe.firstFrames(); });   // [front] VkDrivers: the notice from this launch's driver check (a dialog), then the crash guard watch; [ETERNAL 7.4] the run reached its first frames (DmGuard may relaunch after a later crash)
        if (safe != null) safe.gameStarted(view);   // [ETERNAL 7.4] the native decision, the notice after a graphics failure, the crash guard, live notes
        if (touchOverlay != null) touchOverlay.setInputEnabled(true);
        nativeFocus(3);
    }

    private void showStartError(String message) {
        TextView t = new TextView(this);
        t.setText(message); t.setTextSize(20); t.setPadding(64, 64, 64, 64);
        setContentView(t);
    }

    // 原生线程只投递主线程工作，不持有 Activity，也不直接操作视图。
    // Native threads only post UI work; they neither retain the Activity nor touch views.
    private static void showNativeFailure(int code) {
        bootFailure = code;
        DmActivity activity = current.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (!activity.isDestroyed()) activity.showBootFailure();
        });
    }

    private void showBootFailure() {
        releaseTouches();
        showStartError(getString(bootFailure == -6 ? R.string.dmAndroidGraphicsFailed : R.string.dmAndroidHostStopped));
    }

    private static void showNativeInput(long id, String title, String sub, String guide, String initial,
                                        int maxChars, int nameRule, int numericMax) {
        DmActivity activity = current.get();
        if (activity == null) { nativeTextResult(id, false, ""); return; }
        activity.runOnUiThread(() -> activity.openInput(id, title, sub, guide, initial, maxChars, nameRule != 0, numericMax));
    }

    private void openInput(long id, String title, String sub, String guide, String initial,
                           int maxChars, boolean nameRule, int numericMax) {
        if (!resumed || isFinishing() || isDestroyed() || inputDialog != null) { nativeTextResult(id, false, ""); return; }
        releaseTouches();
        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setInputType(numericMax >= 0 ? InputType.TYPE_CLASS_NUMBER : InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setHint(nameRule ? getString(R.string.dmNameBlankRandom) : guide);
        input.setText(TextInputRules.normalize(initial, maxChars, nameRule, numericMax));
        input.setSelection(input.length());
        String message = sub + (sub.isEmpty() || guide.isEmpty() ? "" : "\n") + guide;
        if (nameRule) message += (message.isEmpty() ? "" : "\n") + getString(R.string.dmNameRule);
        if (numericMax >= 0) message = getString(R.string.dmAndroidQuantityRange, numericMax);
        if (title.isEmpty()) title = getString(nameRule ? R.string.dmNameTitle : numericMax >= 0 ? R.string.dmQtyTitle : R.string.dmInputTitle);
        final boolean[] finished = {false};
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(title).setMessage(message).setView(input)
            .setPositiveButton(R.string.dmConfirm, null).setNegativeButton(R.string.dmCancel, (d, which) -> {})
            .create();
        inputDialog = dialog;
        dialog.setOnDismissListener(d -> {
            if (inputDialog == dialog) inputDialog = null;
            if (!finished[0]) { finished[0] = true; nativeTextResult(id, false, ""); }
            if (resumed) immersiveBars();
        });
        dialog.setOnShowListener(d -> {
            // [from TL2 issue #15, tl2-port-repo 3ee6ad2] Latin keyboards (Gboard, SwiftKey, ...) keep the word under the cursor as a composing span for as
            // long as the cursor stays at its end, even with NO_SUGGESTIONS, so "composing" used to block OK with "finish choosing characters" until the
            // player moved the cursor. Composing no longer disables OK: the rule check runs on the visible text, and OK ends the composition itself
            // (below) before it reads the text.
            Runnable check = () -> {
                int error = nameRule ? TextInputRules.nameError(input.getText().toString()) : 0;
                input.setError(error == 1 ? getString(R.string.dmNameTooShort) : error == 2 ? getString(R.string.dmNameEdge) : null);
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(error == 0);
            };
            Runnable settle = () -> {
                Editable text = input.getText();
                if (BaseInputConnection.getComposingSpanStart(text) < 0) {
                    String normalized = TextInputRules.normalize(text.toString(), maxChars, nameRule, numericMax);
                    if (!normalized.contentEquals(text)) { input.setText(normalized); input.setSelection(input.length()); return; }
                }
                check.run();
            };
            // 输入法结束组字（点候选、按完成）时常常只去掉组字标记、文字不变：TextWatcher 收不到，「确定」一直灰、提示停在「先选完字」。
            // 组字状态一变就和文字变化一样处理（规整 + 重判）：SpanWatcher 挂在文字上，Editable.Factory 让每次 setText 换上的新文字也挂着它。
            // When the IME finishes composing (picking a candidate, Done) it often only removes the composing span and keeps the text: TextWatcher is not
            // called, so OK stays disabled with "finish choosing characters". A change of composing state is handled like a text change (normalize + check):
            // a SpanWatcher sits on the text, and an Editable.Factory attaches it to the new text after every setText.
            SpanWatcher composingWatch = new SpanWatcher() {
                boolean composing = BaseInputConnection.getComposingSpanStart(input.getText()) >= 0;
                private void changed(Spannable text) {
                    boolean now = BaseInputConnection.getComposingSpanStart(text) >= 0;
                    if (now != composing) { composing = now; input.post(settle); }
                }
                public void onSpanAdded(Spannable text, Object what, int start, int end) { changed(text); }
                public void onSpanRemoved(Spannable text, Object what, int start, int end) { changed(text); }
                public void onSpanChanged(Spannable text, Object what, int ostart, int oend, int nstart, int nend) { changed(text); }
            };
            input.setEditableFactory(new Editable.Factory() {
                @Override public Editable newEditable(CharSequence source) {
                    Editable e = super.newEditable(source);
                    e.setSpan(composingWatch, 0, e.length(), Spanned.SPAN_INCLUSIVE_INCLUSIVE);
                    return e;
                }
            });
            input.getText().setSpan(composingWatch, 0, input.length(), Spanned.SPAN_INCLUSIVE_INCLUSIVE);
            input.addTextChangedListener(new TextWatcher() {
                public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
                public void onTextChanged(CharSequence s, int start, int before, int count) {}
                public void afterTextChanged(Editable text) { settle.run(); }
            });
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
                Editable text = input.getText();
                if (BaseInputConnection.getComposingSpanStart(text) >= 0) {   // OK ends a running composition: keep the text, drop the span
                    BaseInputConnection.removeComposingSpans(text);
                    android.view.inputmethod.InputMethodManager imm = (android.view.inputmethod.InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
                    if (imm != null) imm.restartInput(input);
                    String normalized = TextInputRules.normalize(text.toString(), maxChars, nameRule, numericMax);
                    if (!normalized.contentEquals(text)) { input.setText(normalized); input.setSelection(input.length()); }
                    if (nameRule && TextInputRules.nameError(input.getText().toString()) != 0) { check.run(); return; }
                }
                finished[0] = true;
                nativeTextResult(id, true, input.getText().toString());
                dialog.dismiss();
            });
            check.run();
            input.requestFocus();
            if (dialog.getWindow() != null) dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
        });
        dialog.show();
    }

    private void releaseTouches() {
        if (touchOverlay != null) touchOverlay.cancelTouches();
        if (started) nativeTouch(0, new int[0], new float[0], new float[0]);
    }

    private void updateRefresh() {
        if (!libraryLoaded) return;
        android.view.Display d = view.getDisplay();
        nativeRefresh(d == null ? 0 : d.getRefreshRate());
        if (d != null) nativeRotation(d.getRotation());
    }

    // 游戏手柄：手柄 / 摇杆 / 十字键来源（非虚拟设备）的按键与摇杆交原生层；原生层不认的键照常交给系统。
    // Game controllers: keys and sticks from gamepad / joystick / d-pad sources of a real (not virtual) device go to the native layer; a key
    // the native layer does not map goes on to the system as usual. The phone's own Back (a virtual keyboard source) is never taken.
    private static boolean controller(InputDevice d, int source) {
        if (d == null || d.isVirtual()) return false;
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }
    // [replay 27.11] touches: recorded (DM_TOUCH_RECORD) and, while a DM_TOUCH_REPLAY script runs, real ones dropped (its own pass through)
    @Override public boolean dispatchTouchEvent(MotionEvent e) {
        if (TouchReplay.filter(this, e)) return true;
        return super.dispatchTouchEvent(e);
    }
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        if (front != null && front.key(e)) return true;   // [front] the pause menu: Back / Home / Menu, its navigation; nothing reaches a held game
        if (DOOM && e.getAction() == KeyEvent.ACTION_DOWN) android.util.Log.i("dm", "[input] java key " + e.getKeyCode() + " source 0x" + Integer.toHexString(e.getSource()) + " device " + e.getDeviceId() + " started " + started + " dialog " + (inputDialog != null));
        if (started && inputDialog == null && (e.getAction() == KeyEvent.ACTION_DOWN || e.getAction() == KeyEvent.ACTION_UP)
            && (controller(e.getDevice(), e.getSource())
                || (DOOM && ((e.getSource() & InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD || e.getSource() == 0) && e.getKeyCode() != KeyEvent.KEYCODE_BACK
                    && e.getKeyCode() != KeyEvent.KEYCODE_SCROLL_LOCK))   // [ETERNAL] Scroll Lock = tools/keep_awake.sh's screen keep-alive, not game input   // [DOOM] keyboard too
            && nativePadKey(e.getDeviceId(), e.getKeyCode(), e.getAction() == KeyEvent.ACTION_DOWN)) {
            if (DOOM && controller(e.getDevice(), e.getSource()) && (e.getSource() & (InputDevice.SOURCE_GAMEPAD | InputDevice.SOURCE_JOYSTICK)) != 0) padUsed(e.getDeviceId());
            return true;
        }
        return super.dispatchKeyEvent(e);
    }
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (front != null && front.motion(e)) return true;   // [front] the menu's navigation by hat / stick; a held game gets no axes
        int src = e.getSource();
        if (started && inputDialog == null && e.getAction() == MotionEvent.ACTION_MOVE && e.getDevice() != null && !e.getDevice().isVirtual()
            && (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
            nativePadAxes(e.getDeviceId(), e.getAxisValue(MotionEvent.AXIS_X), e.getAxisValue(MotionEvent.AXIS_Y),
                e.getAxisValue(MotionEvent.AXIS_Z), e.getAxisValue(MotionEvent.AXIS_RZ),
                Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)),
                Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)),
                e.getAxisValue(MotionEvent.AXIS_HAT_X), e.getAxisValue(MotionEvent.AXIS_HAT_Y));
            if (DOOM && (Math.abs(e.getAxisValue(MotionEvent.AXIS_X)) > 0.5f || Math.abs(e.getAxisValue(MotionEvent.AXIS_Y)) > 0.5f
                || Math.abs(e.getAxisValue(MotionEvent.AXIS_Z)) > 0.5f || Math.abs(e.getAxisValue(MotionEvent.AXIS_RZ)) > 0.5f
                || e.getAxisValue(MotionEvent.AXIS_HAT_X) != 0 || e.getAxisValue(MotionEvent.AXIS_HAT_Y) != 0)) padUsed(e.getDeviceId());
            return true;
        }
        return super.dispatchGenericMotionEvent(e);
    }
    @Override public void onInputDeviceAdded(int id) { updatePadVisibility(); }
    @Override public void onInputDeviceChanged(int id) { updatePadVisibility(); }
    @Override public void onInputDeviceRemoved(int id) { if (libraryLoaded) nativePadRemoved(id); usedPads.remove(id); updatePadVisibility(); }

    // [DOOM] A real controller connected (external gamepad / joystick): the on-screen pad hides all but the settings button,
    // and comes back when the last one is disconnected.
    // A device counts only once it has sent controller input: emulators (LDPlayer's "joystick") and some phones register
    // always-present gamepad-class devices for key mapping, which would hide the pad with no controller in hand.
    private final java.util.Set<Integer> usedPads = new java.util.HashSet<>();
    private void padUsed(int id) { if (usedPads.add(id)) updatePadVisibility(); }
    private boolean physicalController(InputDevice d) {
        if (d == null || d.isVirtual() || !usedPads.contains(d.getId())) return false;
        int s = d.getSources();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }
    void updatePadVisibility() {
        if (doomPad == null) return;
        boolean any = false;
        for (int id : InputDevice.getDeviceIds()) if (physicalController(InputDevice.getDevice(id))) { any = true; break; }
        doomPad.setControllerMode(any);
    }
    @Override public void onDisplayAdded(int id) { updateRefresh(); }
    @Override public void onDisplayRemoved(int id) { updateRefresh(); }
    @Override public void onDisplayChanged(int id) { updateRefresh(); }
    @Override protected void onResume() { super.onResume(); resumed = true; immersiveBars(); startHost(); updateRefresh(); if (safe != null) safe.onResume(); if (started) { nativeFocus(3); if (touchOverlay != null && bootFailure == 0) touchOverlay.setInputEnabled(true); } }
    @Override protected void onPause() { resumed = false; if (inputDialog != null) inputDialog.dismiss(); releaseTouches(); if (touchOverlay != null) touchOverlay.setInputEnabled(false); if (started) nativeFocus(0); super.onPause(); }
    @Override protected void onStart() { super.onStart(); if (started) nativeFocus(2); }
    @Override protected void onStop() { if (started) nativeFocus(1); com.xiaoboluo.d2r.widget.HeroWidgetProvider.requestUpdate(this); super.onStop(); }
    @Override protected void onDestroy() { if (displays != null) displays.unregisterDisplayListener(this); if (inputs != null) inputs.unregisterInputDeviceListener(this); if (inputDialog != null) inputDialog.dismiss(); if (current.get() == this) current.clear(); super.onDestroy(); }
    @Override public void onWindowFocusChanged(boolean f) { super.onWindowFocusChanged(f); if (f) immersiveBars(); else releaseTouches(); }

    @Override public void surfaceCreated(SurfaceHolder h) {}
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) {
        if (libraryLoaded) nativeSurface(h.getSurface(), w, ht);
        updateRefresh();
        startHost();
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) { releaseTouches(); if (libraryLoaded) nativeSurface(null, 0, 0); }

}
