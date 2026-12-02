package com.xiaoboluo.d2r;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Map;
import java.util.TreeMap;

// [5.5f.5 / review 06] SaveTransfer's journaled import on the PC (run_savetransfer_test.sh: javac against android.jar + the stubs in stubs/; scratch
// files in a folder given as the first argument - copies only, never a real save). A simulated process death (SaveTransfer.testKillAt) is thrown at
// each journal point, before and after every rename; the next "start" (a fresh SaveTransfer, as after a relaunch) must leave one whole set active -
// here always the new one, since the request outlives every point - with nothing left over (request, phase, the copy, the old folder). Expected
// sets are written by the test, compared file by file (path -> content), not computed by SaveTransfer.
public class SaveTransferTest {
    static int checks, fails;
    static void check(boolean c, String what) { checks++; if (!c) fails++; System.out.println((c ? "  ok   " : "  FAIL ") + what); }
    static final Map<String, String> OLD = new TreeMap<>(), NEW = new TreeMap<>();
    static {
        OLD.put("a.sav", "old-a"); OLD.put("slot/b.sav", "old-b-" + "x".repeat(70000)); OLD.put("slot/meta", "old-meta");
        NEW.put("a.sav", "new-a"); NEW.put("slot/b.sav", "new-b-" + "y".repeat(90000)); NEW.put("c.sav", "new-c");
    }
    static void write(File root, Map<String, String> set) throws IOException {
        for (Map.Entry<String, String> e : set.entrySet()) { File f = new File(root, e.getKey()); f.getParentFile().mkdirs(); Files.write(f.toPath(), e.getValue().getBytes(StandardCharsets.UTF_8)); }
    }
    static Map<String, String> read(File root) throws IOException {
        Map<String, String> m = new TreeMap<>(); if (!root.isDirectory()) return null;
        readInto(root, "", m); return m;
    }
    static void readInto(File d, String pre, Map<String, String> m) throws IOException {
        File[] l = d.listFiles(); if (l == null) throw new IOException("list " + d);
        for (File f : l) { String k = pre + f.getName(); if (f.isDirectory()) readInto(f, k + "/", m); else m.put(k, new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8)); }
    }
    static final class Ctx extends android.content.Context { final File files; Ctx(File f) { files = f; } @Override public File getFilesDir() { return files; } }

    static File base; static int caseNo;
    static File files, save, exports;
    static void fresh() throws IOException {
        File root = new File(base, "case" + (++caseNo)); SaveTransfer.deleteTree(root);
        files = new File(root, "files"); save = new File(files, "save"); exports = new File(root, "exports");
        files.mkdirs(); exports.mkdirs(); write(save, OLD); write(new File(exports, "20260101-000000"), NEW);
    }
    static SaveTransfer st() { return new SaveTransfer(new Ctx(files), save, exports); }
    static boolean clean() {
        return !new File(files, SaveTransfer.REQUEST).exists() && !new File(files, SaveTransfer.PHASE).exists() && !new File(files, "save.import.part").exists()
            && !new File(files, "save.before-import").exists();
    }
    static boolean oldBackedUp() throws IOException {   // a "-before-import" export holding the whole old set
        File[] l = exports.listFiles(); if (l != null) for (File f : l) if (f.getName().endsWith("-before-import") && OLD.equals(read(f))) return true;
        return false;
    }
    // one start: true = it was "killed"
    static boolean start(String killAt) { SaveTransfer.testKillAt = killAt; try { st().applyPending(); return false; } catch (SaveTransfer.Killed k) { return true; } finally { SaveTransfer.testKillAt = null; } }

    public static void main(String[] a) throws Exception {
        base = new File(a.length > 0 ? a[0] : "savetransfer-test"); base.mkdirs();
        System.out.println("an import without interruption");
        fresh(); check(st().requestImport("20260101-000000") == null, "the import is requested");
        check(st().needsWork(), "the start sees work to do");
        String msg = st().applyPending();
        check(msg != null && !msg.startsWith("!"), "the import reports success: " + msg);
        check(NEW.equals(read(save)) && clean() && oldBackedUp(), "the new set is active, the old one exported, nothing left over");
        check(!st().needsWork() && st().applyPending() == null, "the next start has nothing to do");

        String[] points = {"backup", "copy", "phase", "aside", "swapped", "cleaned"};
        for (String p : points) {
            System.out.println("killed at '" + p + "', then started again");
            fresh(); st().requestImport("20260101-000000");
            check(start(p), "the first start dies at " + p);
            Map<String, String> mid = read(save);
            check(mid == null || OLD.equals(mid) || NEW.equals(mid), "at the kill the active folder is whole (old, new, or set aside between the renames): " + (mid == null ? "aside" : OLD.equals(mid) ? "old" : "new"));
            check(st().needsWork(), "the next start sees work to do");
            check(!start(null), "the next start completes");
            check(NEW.equals(read(save)) && clean() && oldBackedUp(), "the whole new set is active, the old one is in an export, nothing left over");
        }
        System.out.println("killed twice (after the first rename, then after the second), then started again");
        fresh(); st().requestImport("20260101-000000");
        check(start("aside") && start("swapped") && !start(null), "dies twice, completes the third time");
        check(NEW.equals(read(save)) && clean() && oldBackedUp(), "the whole new set is active, nothing left over");

        System.out.println("a save left aside by a build without the journal (no request, no phase)");
        fresh(); check(save.renameTo(new File(files, "save.before-import")), "the save is moved aside by hand");
        check(st().needsWork() && st().applyPending() == null, "the start does its work quietly");
        check(OLD.equals(read(save)) && clean(), "the whole old set is active again");

        System.out.println("the same with a request still there (cut between the renames before the journal existed)");
        fresh(); st().requestImport("20260101-000000"); new File(files, "save.import.part").mkdirs(); save.renameTo(new File(files, "save.before-import"));
        msg = st().applyPending();
        check(msg != null && !msg.startsWith("!") && NEW.equals(read(save)) && clean() && oldBackedUp(), "the old save is put back, backed up, and the import completes");

        System.out.println("the chosen export disappeared");
        fresh(); st().requestImport("20260101-000000"); SaveTransfer.deleteTree(new File(exports, "20260101-000000"));
        msg = st().applyPending();
        check(msg != null && msg.startsWith("!") && OLD.equals(read(save)) && clean(), "the import fails, the whole old set stays, nothing left over: " + msg);

        System.out.println("no save yet (first import)");
        fresh(); SaveTransfer.deleteTree(save); st().requestImport("20260101-000000");
        check(start("phase") && !start(null) && NEW.equals(read(save)) && clean(), "killed after the phase, completed at the next start");

        SaveTransfer.deleteTree(base);
        System.out.println("== " + checks + " checks, " + fails + " failed ==");
        System.exit(fails == 0 ? 0 : 1);
    }
}
