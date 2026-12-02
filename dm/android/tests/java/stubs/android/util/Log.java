package android.util;
// [5.5f.5] SaveTransferTest stub: the log goes to stdout
public final class Log {
    public static int i(String t, String m) { System.out.println("    I/" + t + " " + m); return 0; }
    public static int w(String t, String m) { System.out.println("    W/" + t + " " + m); return 0; }
    public static int e(String t, String m) { System.out.println("    E/" + t + " " + m); return 0; }
}
