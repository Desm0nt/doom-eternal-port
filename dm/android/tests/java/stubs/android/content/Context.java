package android.content;
// [5.5f.5] SaveTransferTest stub: only what SaveTransfer calls on a Context
public abstract class Context {
    public abstract java.io.File getFilesDir();
    public java.io.File getExternalFilesDir(String type) { return null; }
    public int checkSelfPermission(String p) { return -1; }
}
