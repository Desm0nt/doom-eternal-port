package com.xiaoboluo.d2r;

import android.content.Context;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

// [front] Save export / import for the d2r-mobile based ports (frontend-common, the same file in every port), the way nx2android's saves_android.c does it:
//   the game's saves: one folder (DM_SAVE = <files>/save in jni_android.c nativeStart: the host's save data mounts live under it);
//   export: the whole folder is copied to <exports>/<yyyyMMdd-HHmmss>/ (first to <name>.part, renamed when complete), while the game is paused;
//   import: never while the game runs (it keeps its save in memory and would write it back). The pause menu asks for it (requestImport: files/
//   save-import.txt names the export) and the app closes; at the next start, before the host is loaded (applyPending), the current folder is first
//   exported as <yyyyMMdd-HHmmss>-before-import, then the chosen export is copied next to it (save.import.part) and swapped in. Any failure leaves the
//   current saves as they were (the request is dropped and the reason shown).
// [5.5f.5 / review 06] The import is journaled, so a process killed at any point (the owner's save is priceless) leaves one whole set active after the
//   next start: phase 1 (backup export, copy to save.import.part, files synced) repeats from the start until files/save-import.phase is written; from
//   then on phase 2 (save -> save.before-import, save.import.part -> save, delete save.before-import) is finished from whatever state it was cut in.
//   save.before-import exists in phase 2 only as the moved-aside save (a stale one is deleted before the phase is written), so "no save, the old one
//   aside" is always put back or completed, never left. The request file goes when the import is complete (the phase marker right after it); with no
//   request, an old save left aside with no active one is put back (also from builds before the journal).
// [5.5f.5 / review 21] applyPendingAsync runs it on one worker thread for the whole process (an Activity recreated meanwhile queues behind it), and
//   needsWork() is the cheap check the start makes on the UI thread.
// <exports> = Download/<the game's data folder>/saves when the app can write there (all files access), else <external files>/saves.
final class SaveTransfer implements FrontMenu.Saves {
    private final Context ctx; private final File save, exports;
    static final String REQUEST = "save-import.txt", PHASE = "save-import.phase";
    private static final Object LOCK = new Object();   // one import at a time in the process
    private static ExecutorService worker;
    static volatile String testKillAt;                  // tests only (SaveTransferTest): the journal point where a simulated process death is thrown
    static final class Killed extends RuntimeException { Killed(String at) { super("killed at " + at); } }
    private static void point(String at) { if (at.equals(testKillAt)) { testKillAt = null; throw new Killed(at); } }

    SaveTransfer(Context c, File saveDir, File exportsDir) { ctx = c; save = saveDir; exports = exportsDir; }
    // the usual places: <files>/save, and Download/<dataFolder>/saves (or the external files folder's saves/ when that is not writable)
    static SaveTransfer forGame(Context c, String dataFolder) {
        File pub = new File(android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS), dataFolder + "/saves");
        File ext = c.getExternalFilesDir(null);
        boolean canPub = allFilesAccess(c) && (pub.isDirectory() || pub.mkdirs()) && pub.canWrite();
        File dir = canPub || ext == null ? pub : new File(ext, "saves");
        return new SaveTransfer(c, new File(c.getFilesDir(), "save"), dir);
    }
    // all files access; Android 10 (a minSdk 29 build) has none: there the storage permission with requestLegacyExternalStorage does the same
    static boolean allFilesAccess(Context c) {
        return android.os.Build.VERSION.SDK_INT >= 30 ? android.os.Environment.isExternalStorageManager()
            : c.checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE) == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }
    @Override public String where() { return exports.getAbsolutePath(); }

    private static String stamp() { return new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()); }
    private static long[] count(File f) {   // {files, bytes}
        if (!f.isDirectory()) return new long[] {f.isFile() ? 1 : 0, f.length()};
        long[] n = {0, 0}; File[] l = f.listFiles(); if (l != null) for (File c : l) { long[] k = count(c); n[0] += k[0]; n[1] += k[1]; }
        return n;
    }
    private static void copyTree(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("mkdir " + to);
            File[] l = from.listFiles(); if (l == null) throw new IOException("list " + from);   // a read error is not an empty folder
            for (File c : l) copyTree(c, new File(to, c.getName()));
            return;
        }
        byte[] buf = new byte[1 << 16];
        try (InputStream in = new FileInputStream(from); FileOutputStream out = new FileOutputStream(to)) {
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            out.getFD().sync();   // [5.5f.5] on disk before the journal moves on
        }
        if (to.length() != from.length()) throw new IOException("short copy " + to);
    }
    static void deleteTree(File f) { File[] l = f.isDirectory() ? f.listFiles() : null; if (l != null) for (File c : l) deleteTree(c); f.delete(); }
    private static String exportTo(File save, File exports, String name) throws IOException {
        if (count(save)[0] == 0) throw new IOException("no save yet");
        if (!exports.isDirectory() && !exports.mkdirs()) throw new IOException("cannot create " + exports);
        File part = new File(exports, name + ".part"), out = new File(exports, name);
        deleteTree(part); copyTree(save, part);
        if (out.exists() || !part.renameTo(out)) { deleteTree(part); throw new IOException("rename " + out); }
        long[] n = count(out);
        android.util.Log.i("dm", "[saves] exported " + save + " -> " + out + " (" + n[0] + " files, " + n[1] + " bytes)");
        return name;
    }

    // An export now (the game is paused): "" + its name, or "!" + why
    @Override public String export() {
        try { return exportTo(save, exports, stamp()); }
        catch (IOException e) { android.util.Log.e("dm", "[saves] export failed: " + e.getMessage()); return "!" + e.getMessage(); }
    }
    // The exports, newest first: "name\tfiles\tbytes" (walks every export: call it off the UI thread)
    @Override public String[] list() {
        File[] d = exports.listFiles(); List<String> out = new ArrayList<>();
        if (d != null) { Arrays.sort(d, (a, b) -> b.getName().compareTo(a.getName()));
            for (File f : d) if (f.isDirectory() && !f.getName().endsWith(".part")) { long[] n = count(f); if (n[0] > 0) out.add(f.getName() + "\t" + n[0] + "\t" + n[1]); } }
        return out.toArray(new String[0]);
    }
    // Ask for an import at the next start: null when asked, else why not
    @Override public String requestImport(String name) {
        File src = new File(exports, name);
        if (!src.isDirectory() || count(src)[0] == 0) return "not found: " + src;
        try (OutputStream o = new FileOutputStream(new File(ctx.getFilesDir(), REQUEST))) { o.write(src.getAbsolutePath().getBytes(StandardCharsets.UTF_8)); }
        catch (IOException e) { return e.getMessage(); }
        android.util.Log.i("dm", "[saves] import of " + src + " requested for the next start");
        return null;
    }

    private File part() { return new File(save.getParentFile(), "save.import.part"); }
    private File old() { return new File(save.getParentFile(), "save.before-import"); }
    // Anything for applyPending to do: a request, an import cut short, or a save left aside. File checks only (internal storage): fine on the UI thread
    boolean needsWork() {
        return new File(ctx.getFilesDir(), REQUEST).exists() || new File(ctx.getFilesDir(), PHASE).exists() || part().exists() || (!save.exists() && old().exists());
    }
    // applyPending on the process's save worker; done gets its result on the UI thread of the given activity
    void applyPendingAsync(android.app.Activity a, java.util.function.Consumer<String> done) {
        synchronized (LOCK) { if (worker == null) worker = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "front-saves"); t.setDaemon(true); return t; }); }
        worker.execute(() -> { String r; try { r = applyPending(); } catch (RuntimeException e) { r = "!" + e; } String res = r; a.runOnUiThread(() -> done.accept(res)); });
    }
    // At the start, before the host loads: a requested import, or the rest of one cut short. null = nothing; else the message for the player (it starts
    // with "!" on failure). Slow (copies): off the UI thread, see applyPendingAsync
    String applyPending() { synchronized (LOCK) { return applyLocked(); } }
    private static void writePhase(File phase, String backup) throws IOException {
        File tmp = new File(phase.getPath() + ".tmp");
        try (FileOutputStream o = new FileOutputStream(tmp)) { o.write(("swap\n" + (backup == null ? "" : backup)).getBytes(StandardCharsets.UTF_8)); o.getFD().sync(); }
        if (!tmp.renameTo(phase)) { tmp.delete(); throw new IOException("rename " + phase); }
    }
    private String applyLocked() {
        File req = new File(ctx.getFilesDir(), REQUEST), phase = new File(ctx.getFilesDir(), PHASE), part = part(), old = old();
        if (!req.isFile()) {   // nothing asked: only make sure an active save exists if an earlier import left one aside
            if (!save.exists() && old.isDirectory() && old.renameTo(save)) android.util.Log.w("dm", "[saves] the save left aside by an interrupted import was put back");
            if (part.exists()) deleteTree(part);
            phase.delete(); new File(phase.getPath() + ".tmp").delete();
            return null;
        }
        String path; try { path = new String(Files.readAllBytes(req.toPath()), StandardCharsets.UTF_8).trim(); } catch (IOException e) { path = ""; }
        File src = new File(path);
        String backup = null;
        try {
            if (!phase.isFile()) {
                // phase 1, repeatable from the start: nothing of the active save is touched yet
                if (!save.exists() && old.isDirectory() && !old.renameTo(save)) throw new IOException("rename " + old);   // cut between the renames by a build without the journal
                if (!src.isDirectory() || count(src)[0] == 0) throw new IOException("the export is gone: " + path);
                if (count(save)[0] > 0) {   // throws: nothing is touched. A repeated phase 1 (cut short and started again) may come within the same second
                    String b = stamp() + "-before-import"; for (int k = 2; new File(exports, b).exists(); k++) b = stamp() + "-" + k + "-before-import";
                    backup = exportTo(save, exports, b); }
                point("backup");
                deleteTree(part); copyTree(src, part);
                point("copy");
                deleteTree(old); if (old.exists()) throw new IOException("delete " + old);   // phase 2 reads an existing old folder as the moved-aside save
                writePhase(phase, backup);
                point("phase");
            } else {
                try { String[] l = new String(Files.readAllBytes(phase.toPath()), StandardCharsets.UTF_8).split("\n"); if (l.length > 1 && !l[1].trim().isEmpty()) backup = l[1].trim(); }
                catch (IOException e) { /* only the message's backup name */ }
                android.util.Log.w("dm", "[saves] finishing an import cut short (" + (part.exists() ? "copy ready" : "copy already in place") + (old.exists() ? ", the old save aside" : "") + ")");
            }
            // phase 2, finished from wherever it stopped
            if (part.exists()) {
                if (save.exists()) {
                    if (old.exists()) throw new IOException("both " + save + " and " + old + " exist with the copy ready");
                    if (!save.renameTo(old)) throw new IOException("rename " + save);
                    point("aside");
                }
                if (!part.renameTo(save)) throw new IOException("rename " + part);
                point("swapped");
            }
            if (!save.exists()) throw new IOException("the imported copy is gone");
            deleteTree(old);
            point("cleaned");
            req.delete(); phase.delete();
            android.util.Log.i("dm", "[saves] imported " + src + " -> " + save + (backup == null ? "" : " (the previous saves: " + backup + ")"));
            return Ui.t(ctx, "Сохранение импортировано: " + src.getName() + (backup == null ? "" : "\nПрежнее: saves/" + backup),
                "Save imported: " + src.getName() + (backup == null ? "" : "\nThe previous one: saves/" + backup));
        } catch (IOException e) {
            // never leave without an active save: the one aside goes back; the copy goes
            if (!save.exists() && old.isDirectory()) old.renameTo(save);
            deleteTree(part);
            req.delete(); phase.delete();
            android.util.Log.e("dm", "[saves] import of " + path + " failed, the current saves are kept: " + e.getMessage());
            return "!" + Ui.t(ctx, "Импорт не удался, текущее сохранение не тронуто: ", "The import failed, the current save is kept: ") + e.getMessage();
        }
    }
}
