package com.xiaoboluo.d2r;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.PorterDuff;
import android.graphics.Rect;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Process;
import android.os.SystemClock;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import java.util.concurrent.atomic.AtomicBoolean;

// [front] The on-screen pad's own surface, drawn on its own thread ("dm-pad-draw") with a CPU canvas, so the UI thread never draws a frame while
// the game runs and never waits for the GPU (frontend-common; from DOOM Eternal's anrfix b1b9a60, docs/port-kb APP-01). Opt-in per port:
// DoomPadView.attachSurface() (DOOM 2016 and Eternal); a port that never calls it keeps the old in-view drawing, unchanged.
// Why: drawn on the window, every invalidate() of the pad (each touch event, the frame counter twice a second) made the UI thread run
// Choreographer.doFrame -> ViewRootImpl.performDraw -> ThreadedRenderer.draw -> HardwareRenderer.nSyncAndDrawFrame, which waits for HWUI's
// RenderThread. RenderThread renders the window with the GPU through the system GL driver; when our Vulkan work holds the GPU for seconds
// (Eternal nrec4-b1: "Throttling EGL Production: fence ... didn't signal in 3000 ms" on RenderThread and in SurfaceFlinger, "QueueBuffer time
// out ... 9317 ms"), RenderThread waits on its previous frame's fence, the UI thread waits on RenderThread (MIUIScout backtrace:
// HardwareRenderer.nSyncAndDrawFrame inside Choreographer.doFrame, pending message DoomPadView$1 = the frame counter tick), input is not
// consumed and after 5 s the system reports "Input dispatching timed out" and kills the app. On the Switch nothing in the UI path waits for the GPU.
// Now: this SurfaceView sits above the game's SurfaceView and below the window (setZOrderMediaOverlay), so the pad keeps its place in the
// stack (game < pad < pause menu / dialogs). The UI thread only updates the pad's state (touches still go to the DoomPadView on the window, as
// before: input reaches the game exactly as fast) and calls request(); the draw thread takes the pad's lock for the few ms of painting, never
// while it waits for a buffer (lockCanvas can wait for the compositor during such a GPU stall: then the pad image freezes, the touches and the
// game input keep working). The surface the thread draws to is a second Java Surface over the same native window (nativeWrap): SurfaceView's
// own Surface object, whose lock the UI thread takes on surface changes, is never used to draw.
// A frame is drawn only when what the pad shows changed (Painter.paintSignature): a look drag, which moves nothing on the pad, draws nothing.
// Unlike Eternal's first version the draw thread survives the window being detached and attached again (DOOM 2016 swaps the content view for
// its folder / error screens and back): it is quit on detach and started again on attach.
// Debug: stallMs = N makes this thread sleep N ms after taking a buffer (at most once every 15 s), standing in for a GPU stall: the pad freezes,
// input and the UI thread must not (DOOM 2016: intent extra dmPadStallMs / DM_PAD_STALL_MS).
// [r9 2.12] Cost (Eternal play1202, simpleperf): this thread took 1.3-2.2 ms of CPU per game frame in combat. Every change (each move of the stick
// knob, up to the display's 120 Hz) locked the WHOLE full-screen buffer (3200x1440, 18 MB), cleared all of it and painted every control with Skia on
// the CPU. Now:
//  - partial redraw (DM_PAD_DIRTY, default 1): a Painter that tells what changed (damage(): the old and new boxes of the controls that changed) gets
//    lockCanvas(dirty): the system copies the rest back from the previous buffer (libgui Surface::lock copy-back of only what other buffers miss),
//    the canvas is clipped to the rect, the clear and every draw outside it cost nothing. The picture is the same. A Painter without damage() (the
//    D3PadView family) draws whole frames as before. DM_PAD_DIRTY=0 = whole frames for every painter (the old way).
//  - at most DM_PAD_MAXHZ frames a second (default 60, 0 = no cap): a request within 1000/N ms of the last frame is drawn when that time is up
//    (the latest state, the requests in between fold into it). Touch handling and game input are not delayed: only the picture of the knob.
//  - DM_PAD_STATS=1: every 10 s "[java] pad draw stats" = frames, this thread's CPU ms per second and per frame, lockCanvas / paint / post ms,
//    the share of the screen redrawn (dm-pad-draw before / after: DM_PAD_DIRTY=0 DM_PAD_MAXHZ=0 against the defaults).
// [r9b 2.12] Why the partial lockCanvas(dirty) cost MORE than a whole one (fast65 s65: lock 4.4-7.1 ms against 1.5): libgui Surface::lock
// (frameworks/native/libs/gui/Surface.cpp) copies back from the last posted buffer the region "dirty in the other buffers minus the new dirty
// rect" (copyBlt). copyBlt locks the front buffer for CPU read and the back buffer for CPU write, copies, unlocks both, then the back buffer is
// locked once more for the canvas: three gralloc CPU locks of a whole-screen 10-18 MB buffer instead of one (each lock / unlock of a
// CPU-cached buffer pays a dma-buf cache sync of the WHOLE buffer, whatever the rect), and the first two partial frames after a whole one copy
// almost the whole screen (those buffers never got it). It copies whenever the rect moves: the old "old box + new box of the knob" moved with
// the knob on every frame. Now:
//  - DM_PAD_STABLE (default 1): a Painter's damage boxes do not move while a control works (DoomPadView: a stick's box = its whole travel), so
//    the same rect comes back frame after frame and the copy-back region is empty: one lock per frame, as a whole frame, but a small paint.
//    DM_PAD_STABLE=0 = the R9 boxes (knob where it is).
//  - DM_PAD_HW=1 (default 0, a test): lockHardwareCanvas, the pad drawn by HWUI on the GPU (like Eden's / nxnative's InputOverlay View, but on
//    this thread's own surface): no CPU buffer, no copy-back, no CPU raster; it costs GPU time (a whole-surface frame each time) and the
//    process's shared RenderThread (its CPU is in the stats line). Risk: a GPU stall holds RenderThread on this surface's buffer, and a window
//    frame on the UI thread then waits for it (the ANR this class removed): default off until measured. Switching it needs a new native
//    surface (a CPU-locked window cannot be given to EGL): the surface is hidden for 100 ms once and made again.
//  - DM_PAD_BENCH=N (default 0): N frames a second of a stick-like test knob circling over the move stick (as a held stick), so a run gives
//    hundreds of pad frames without fingers. Drawn on top of the pad, damage like a control (stable box or old + new knob box).
//  - DM_PAD_STATS splits each frame: prep (signature, damage, the pad lock), lock wall / thread CPU (max), paint, post wall / CPU; the lock CPU
//    of the frames whose rect does not hold the last two rects (copy-back likely) apart from the rest; the RenderThread's CPU ms/s.
final class PadSurface extends SurfaceView implements SurfaceHolder.Callback {
    interface Painter {
        Object paintLock();
        // Under paintLock(), on the draw thread: a hash of everything the pad draws (equal = the frame on screen still shows it), or NOT_READY.
        long paintSignature();
        void paint(Canvas c);   // under paintLock(), on the draw thread, onto a cleared canvas (clipped to the damage rect on a partial frame)
        // [r9] Optional partial redraw. Under paintLock(), before paint(): the part of the surface that differs from the last committed frame
        // (painted(..) returned for it), into out (empty = nothing visible changed); false = draw the whole surface (the default: as before).
        default boolean damage(Rect out) { return false; }
        // [r9] Under paintLock(), right after paint(c) onto a canvas clipped to clip (full = the whole surface): record what the surface now shows;
        // false = something changed outside the clip after damage() (draw again soon).
        default boolean painted(Rect clip, boolean full) { return true; }
    }
    static final long NOT_READY = Long.MIN_VALUE;

    // [r9] Bookkeeping of a partial redraw for a Painter (pure Java, no Android types: tests/PadDamageTest.java). Per item (a control) the
    // signature and the box (l, t, r, b px; empty = drawn nowhere) of what the last committed frame shows, plus one signature for everything else
    // (size, skin, opacity, ...: a change there = the whole surface). Damage = the union of the old and the new boxes of the items that changed.
    static final class Damage {
        private long global; private boolean globalOk; private int n = -1;
        private long[] sig = new long[0]; private boolean[] ok = new boolean[0], stale = new boolean[0]; private float[] box = new float[0];
        private boolean full, skip, more; private float cl, ct, cr, cb;
        final float[] u = new float[4];   // check(): the damage rect (l, t, r, b), empty (l >= r) = nothing changed
        void reset() { globalOk = false; }
        // ---- check: begin, item for each, then done() (false = the whole surface)
        void begin(long g, int count) { full = !globalOk || g != global || count != n; u[0] = u[1] = Float.MAX_VALUE; u[2] = u[3] = -Float.MAX_VALUE; }
        void item(int i, long s, float l, float t, float r, float b) {
            if (full) return;
            if (!ok[i]) { full = true; return; }
            if (stale[i] || s != sig[i]) { add(box[4 * i], box[4 * i + 1], box[4 * i + 2], box[4 * i + 3]); add(l, t, r, b); }
        }
        boolean done() { if (full) return false; if (u[0] >= u[2] || u[1] >= u[3]) u[0] = u[1] = u[2] = u[3] = 0; return true; }
        private void add(float l, float t, float r, float b) {
            if (l >= r || t >= b) return;
            u[0] = Math.min(u[0], l); u[1] = Math.min(u[1], t); u[2] = Math.max(u[2], r); u[3] = Math.max(u[3], b);
        }
        // ---- commit after painting: start, item for each, then end() (false = something is still not on screen: draw again)
        void start(long g, int count, boolean whole, float l, float t, float r, float b) {
            more = false; skip = false; full = whole; cl = l; ct = t; cr = r; cb = b;
            if (whole) {
                global = g; globalOk = true; n = count;
                if (sig.length < count) { sig = new long[count]; ok = new boolean[count]; stale = new boolean[count]; box = new float[4 * count]; }
                for (int i = 0; i < count; i++) ok[i] = false;
            } else if (!globalOk || g != global || count != n) { skip = true; more = true; globalOk = false; }   // changed after damage(): whole next time
        }
        void put(int i, long s, float l, float t, float r, float b) {
            if (skip) return;
            if (!full && ok[i] && !stale[i] && s == sig[i]) return;   // unchanged: what the clip got painted is what was there
            if (full) { set(i, s, l, t, r, b); return; }
            if (!ok[i]) { more = true; globalOk = false; return; }   // cannot happen after a partial damage(); whole next time to be safe
            float ul = box[4 * i], ut = box[4 * i + 1], ur = box[4 * i + 2], ub = box[4 * i + 3];
            boolean oe = ul >= ur || ut >= ub, ne = l >= r || t >= b;
            if (oe) { ul = l; ut = t; ur = r; ub = b; } else if (!ne) { ul = Math.min(ul, l); ut = Math.min(ut, t); ur = Math.max(ur, r); ub = Math.max(ub, b); }
            boolean ue = ul >= ur || ut >= ub;
            if (ue || (ul >= cl && ut >= ct && ur <= cr && ub <= cb)) { set(i, s, l, t, r, b); return; }                 // all of it repainted
            more = true;
            if (ul < cr && ur > cl && ut < cb && ub > ct) { stale[i] = true; box[4 * i] = ul; box[4 * i + 1] = ut; box[4 * i + 2] = ur; box[4 * i + 3] = ub; }  // partly: redo all of it
            // not touched by the clip: the old record stays, the change is drawn next time
        }
        private void set(int i, long s, float l, float t, float r, float b) {
            sig[i] = s; ok[i] = true; stale[i] = false; box[4 * i] = l; box[4 * i + 1] = t; box[4 * i + 2] = r; box[4 * i + 3] = b;
        }
        boolean end() { return !more; }
    }
    static volatile int stallMs;   // debug: the draw thread sleeps this long holding a buffer (dmPadStallMs / DM_PAD_STALL_MS)
    // [r9b] DM_PAD_STABLE: a Painter's damage boxes stay put while a control works (a stick: its whole travel), see the class comment
    static volatile boolean stableBoxes = true;
    static native Surface nativeWrap(Surface s);   // jni_android.c: a new Java Surface over the same ANativeWindow

    private final Painter painter;
    private HandlerThread thread; private volatile Handler h;
    private final AtomicBoolean queued = new AtomicBoolean();
    private final Runnable drawTask = this::drawNow;
    private static boolean wrapMissing;
    // draw thread only
    private Surface out; private boolean outOwned, forced, again; private long shownSig; private int frames; private long lastStall, slowTold, slowPaintTold;
    private volatile long nextNs;   // [r9] the earliest time of the next frame (DM_PAD_MAXHZ); written here, read by request() on any thread
    private final Rect dirty = new Rect(), whole = new Rect();
    // [r9] switches (env, read again every 2 s: dm/env is loaded after the pad's first frames) and the counters of DM_PAD_STATS
    private boolean partOn = true, statsOn; private long gapNs = 1000000000L / 60, envAt;
    private long stT0, stCpu, stLockNs, stPaintNs, stPostNs, stPx, stAllPx; private int stFrames, stPart, stSkip;
    // [r9b] the split counters, the bench, the HWUI mode
    private long stPrepNs, stLockCpu, stLockMax, stPostCpu, stMovedCpu, stRt0 = -1; private int stMoved;
    private final Rect prev1 = new Rect(), prev2 = new Rect(), bt = new Rect();
    private int benchHz, benchPhase, benchShown = -1; private volatile boolean benchTicking; private final Runnable benchTick = this::benchTick;
    private android.graphics.Paint benchLine, benchFill;
    private boolean hwOn; private int surfMode; private boolean recreateAsked; private int surfW, surfH;   // surfMode: 0 none yet, 1 CPU, 2 HWUI
    private int rtTid;   // the RenderThread's tid (0 = not looked up, -1 = none)
    private int wantVis;   // what the owner set (View.VISIBLE = 0); the HWUI switch hides the surface for a moment
    private static int envInt(String k, int def) {
        String v = null; try { v = android.system.Os.getenv(k); } catch (Throwable e) { /* none */ }
        if (v == null || v.isEmpty()) return def;
        try { return Integer.parseInt(v.trim()); } catch (NumberFormatException e) { return def; }
    }
    private void readEnv(long now) {
        if (envAt != 0 && now - envAt < 2000000000L) return;
        boolean first = envAt == 0; envAt = now;
        boolean p = envInt("DM_PAD_DIRTY", 1) != 0; int hz = envInt("DM_PAD_MAXHZ", 60); boolean st = envInt("DM_PAD_STATS", 0) != 0;
        boolean sb = envInt("DM_PAD_STABLE", 1) != 0, hw = envInt("DM_PAD_HW", 1) != 0;   /* [Eternal 2.12 s66] HWUI pad on by default for the owner trial: pad CPU 273 -> 116 ms/s at 60 redraws; =0 = Skia on the CPU */ int bench = Math.max(0, Math.min(240, envInt("DM_PAD_BENCH", 0)));
        long g = hz > 0 ? 1000000000L / hz : 0;
        if (first || p != partOn || g != gapNs || st != statsOn || sb != stableBoxes || hw != hwOn || bench != benchHz)
            android.util.Log.i("dm", "[java] pad draw: partial redraw " + (p ? "on" : "off (DM_PAD_DIRTY=0)") + ", " + (hz > 0 ? "at most " + hz + " frames/s" : "no frame cap (DM_PAD_MAXHZ=0)")
                + (sb ? ", stable damage boxes" : ", moving damage boxes (DM_PAD_STABLE=0)") + (hw ? ", HWUI canvas on the GPU (DM_PAD_HW=1)" : "")
                + (bench > 0 ? ", test knob " + bench + " frames/s (DM_PAD_BENCH)" : "") + (st ? ", stats every 10 s (DM_PAD_STATS)" : ""));
        if (p != partOn) forced = true;
        partOn = p; gapNs = g; statsOn = st; stableBoxes = sb; hwOn = hw; benchHz = bench;
        if (benchHz > 0 && !benchTicking && h != null) { benchTicking = true; h.post(benchTick); }
    }
    // [r9b] DM_PAD_BENCH: one step of the test knob (draw thread), then the next in 1000/N ms; stops when the switch goes 0 or the surface does
    private void benchTick() {
        Handler hh = h;
        if (hh == null || benchHz <= 0 || out == null) { benchTicking = false; if (benchShown >= 0) request(); return; }   // one more frame erases it
        benchPhase = (benchPhase + 1) & 0xffff; request();
        hh.postDelayed(benchTick, Math.max(1, 1000 / benchHz));
    }
    // the test knob's box for state ph (-1 = not shown: empty): stable = the whole circle it runs on, else the knob where it is
    private void benchRect(int ph, boolean stable, Rect r) {
        if (ph < 0 || surfW <= 0) { r.setEmpty(); return; }
        float cx = 0.17f * surfW, cy = 0.70f * surfH, R = 0.12f * surfH, kh = 0.3f * R, m = 3;
        if (stable) { float e = Math.max(R + 2, 0.8f * R + kh) + m; r.set((int) Math.floor(cx - e), (int) Math.floor(cy - e), (int) Math.ceil(cx + e), (int) Math.ceil(cy + e)); return; }
        double a = ph * (Math.PI / 30);   // 6 degrees a step: one turn a second at 60 frames/s, about 10 px a frame (a moving knob)
        float x = cx + 0.8f * R * (float) Math.cos(a), y = cy + 0.8f * R * (float) Math.sin(a), e = kh + m;
        r.set((int) Math.floor(x - e), (int) Math.floor(y - e), (int) Math.ceil(x + e), (int) Math.ceil(y + e));
    }
    private void benchPaint(Canvas c, int ph) {
        if (ph < 0 || surfW <= 0) return;
        if (benchLine == null) {
            benchLine = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG); benchLine.setStyle(android.graphics.Paint.Style.STROKE); benchLine.setStrokeWidth(2); benchLine.setColor(0xa0ffd040);
            benchFill = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG); benchFill.setColor(0xa0ffd040);
        }
        float cx = 0.17f * surfW, cy = 0.70f * surfH, R = 0.12f * surfH, kh = 0.3f * R;
        double a = ph * (Math.PI / 30);
        float x = cx + 0.8f * R * (float) Math.cos(a), y = cy + 0.8f * R * (float) Math.sin(a);
        c.drawCircle(cx, cy, R, benchLine);
        c.drawRect(x - kh, y - kh, x + kh, y + kh, benchFill);
    }

    PadSurface(Context c, Painter p) {
        super(c);
        painter = p;
        setZOrderMediaOverlay(true);
        getHolder().setFormat(PixelFormat.TRANSLUCENT);
        getHolder().addCallback(this);
        startThread();
    }
    private void startThread() {
        if (thread != null && thread.isAlive()) return;
        benchTicking = false;   // [r9b] a tick posted to the old (quit) thread never runs
        thread = new HandlerThread("dm-pad-draw", Process.THREAD_PRIORITY_DISPLAY);
        thread.start();
        h = new Handler(thread.getLooper());
    }

    // Any thread: draw once more soon (requests made while one is queued fold into it).
    // [r9] Not sooner than gapNs after the last frame (DM_PAD_MAXHZ): then posted for when that time is up.
    void request() {
        Handler hh = h; if (hh == null || !queued.compareAndSet(false, true)) return;
        long wait = (nextNs - System.nanoTime()) / 1000000;
        if (!(wait > 0 ? hh.postDelayed(drawTask, Math.min(wait, 100)) : hh.post(drawTask))) queued.set(false);
    }

    // ---- SurfaceHolder.Callback (UI thread): hand the surface over and return; nothing here waits for the draw thread
    @Override public void surfaceCreated(SurfaceHolder holder) {}
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int ht) {
        Surface s = holder.getSurface(), wrapped = null;
        if (!wrapMissing) try { wrapped = nativeWrap(s); } catch (UnsatisfiedLinkError e) { wrapMissing = true; android.util.Log.i("dm", "[java] pad surface: no nativeWrap in the library, drawing on SurfaceView's own Surface"); }
        final Surface use = wrapped != null ? wrapped : s; final boolean owned = wrapped != null;
        Handler hh = h; if (hh != null) hh.post(() -> adopt(use, owned, w, ht));
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { Handler hh = h; if (hh != null) hh.post(() -> adopt(null, false, 0, 0)); }
    // [r9b] the owner's visibility is kept apart from the moment the HWUI switch hides the surface to get a new native window
    @Override public void setVisibility(int v) { wantVis = v; super.setVisibility(v); }
    private void rawVisibility(int v) { super.setVisibility(v); }
    private void remakeSurface() {   // UI thread: hide (SurfaceView drops its surface on the next frame), show again 100 ms later
        if (wantVis != VISIBLE || getVisibility() != VISIBLE) return;
        android.util.Log.i("dm", "[java] pad surface: made again for the canvas switch (DM_PAD_HW)");
        rawVisibility(INVISIBLE);
        postDelayed(() -> { if (wantVis == VISIBLE && getVisibility() != VISIBLE) rawVisibility(VISIBLE); }, 100);
    }
    @Override protected void onAttachedToWindow() { super.onAttachedToWindow(); startThread(); }
    @Override protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        Handler hh = h; h = null; queued.set(false);
        if (hh != null) hh.post(() -> adopt(null, false, 0, 0));
        if (thread != null) thread.quitSafely();   // the posted adopt(null) still runs: quitSafely finishes what is due
    }

    // ---- draw thread
    private void adopt(Surface s, boolean owned, int w, int ht) {
        if (out != null && out != s && outOwned) try { out.release(); } catch (RuntimeException e) { /* gone already */ }
        out = s; outOwned = owned; forced = true; frames = 0; surfMode = 0; recreateAsked = false; surfW = w; surfH = ht;
        if (s != null && benchHz > 0 && !benchTicking && h != null) { benchTicking = true; h.post(benchTick); }
        if (s != null) { android.util.Log.i("dm", "[java] pad surface " + w + "x" + ht + " (draw thread dm-pad-draw" + (owned ? "" : ", SurfaceView's Surface") + ")"); drawNow(); }
    }
    private void drawNow() {
        queued.set(false);
        Surface s = out; if (s == null || !s.isValid()) return;
        long n0 = System.nanoTime(); readEnv(n0);
        if (gapNs > 0 && n0 < nextNs - 1000000) { request(); return; }   // early (a request raced the last frame): wait out the gap
        long cpu0 = statsOn ? android.os.Debug.threadCpuTimeNanos() : 0;
        // [r9b] the canvas kind is fixed for a native surface (a CPU-locked window cannot be given to EGL): a switch of DM_PAD_HW asks for a new one
        boolean wantHw = hwOn && outOwned && !hwBroken;
        int mode = surfMode != 0 ? surfMode : (wantHw ? 2 : 1);
        if (surfMode != 0 && (surfMode == 2) != wantHw && !recreateAsked) { recreateAsked = true; post(this::remakeSurface); }
        int bWant = benchHz > 0 && surfW > 0 ? benchPhase : -1;   // [r9b] the test knob (DM_PAD_BENCH)
        boolean bDue = bWant != benchShown;
        Object lock = painter.paintLock();
        boolean part = false;
        synchronized (lock) {
            long sig = painter.paintSignature(); if (sig == NOT_READY || (!forced && !again && !bDue && sig == shownSig)) return;
            if (mode == 1 && partOn && !forced && painter.damage(dirty)) {
                if (bDue) { benchRect(benchShown, stableBoxes, bt); dirty.union(bt); benchRect(bWant, stableBoxes, bt); dirty.union(bt); }
                if (dirty.isEmpty()) { shownSig = sig; again = false; benchShown = bWant; if (statsOn) { stSkip++; stat(n0, cpu0); } return; }   // nothing visible changed
                part = true;
            }
        }
        long nL = System.nanoTime(), lc0 = statsOn ? android.os.Debug.threadCpuTimeNanos() : 0;
        long t0 = SystemClock.uptimeMillis();
        Canvas c;
        try { c = mode == 2 ? s.lockHardwareCanvas() : s.lockCanvas(part ? dirty : null); }
        catch (RuntimeException e) {
            android.util.Log.i("dm", "[java] pad surface: " + (mode == 2 ? "lockHardwareCanvas" : "lockCanvas") + " failed (" + e + ")");
            if (mode == 2 && surfMode == 0) { hwBroken = true; android.util.Log.i("dm", "[java] pad surface: HWUI canvas off for this run, CPU canvas"); request(); }
            return;
        }
        long n1 = System.nanoTime(), lc1 = statsOn ? android.os.Debug.threadCpuTimeNanos() : 0;
        if (surfMode == 0) surfMode = mode;
        long waited = SystemClock.uptimeMillis() - t0;
        if (waited >= 500 && t0 - slowTold >= 5000) { slowTold = t0; android.util.Log.i("dm", "[java] pad draw thread waited " + waited + " ms for a buffer (the compositor / GPU was stalled; the UI thread did not wait)"); }
        int st = stallMs;
        if (st > 0 && (lastStall == 0 || t0 - lastStall >= 15000)) { lastStall = t0; android.util.Log.i("dm", "[java] pad draw thread: test stall " + st + " ms holding a buffer (dmPadStallMs)"); SystemClock.sleep(st); }
        // [r9] the rect the system really locked: it may grow it (to the whole buffer when it cannot copy the rest back from the last one)
        whole.set(0, 0, c.getWidth(), c.getHeight());
        boolean full = !part || dirty.contains(whole);
        if (full) dirty.set(whole);
        // [r9b] libgui copies back what the other buffers miss: none when this rect holds the last two (the buffers in turn); else likely a copy
        boolean moved = part && !(dirty.contains(prev1) && dirty.contains(prev2));
        prev2.set(prev1); prev1.set(dirty);
        long sig = NOT_READY, p0 = 0, p1 = 0, n2 = n1, pc0 = 0; boolean done = true;
        try {
            c.drawColor(0, PorterDuff.Mode.CLEAR);   // clipped to dirty on a partial frame
            synchronized (lock) {
                p0 = SystemClock.uptimeMillis(); sig = painter.paintSignature();
                if (sig != NOT_READY) { painter.paint(c); done = painter.painted(dirty, full); }
                p1 = SystemClock.uptimeMillis();
            }
            benchPaint(c, bWant);
        } finally {
            n2 = System.nanoTime(); if (statsOn) pc0 = android.os.Debug.threadCpuTimeNanos();
            try { s.unlockCanvasAndPost(c); } catch (RuntimeException e) { android.util.Log.i("dm", "[java] pad surface: post failed (" + e + ")"); sig = NOT_READY; }
        }
        benchShown = bWant;
        nextNs = n0 + gapNs;
        // the UI thread's touch handler waits for this lock while the pad is painted: say so when painting is slow (touch latency)
        if (p1 - p0 >= 8 && p0 - slowPaintTold >= 10000) { slowPaintTold = p0; android.util.Log.i("dm", "[java] pad paint took " + (p1 - p0) + " ms under the pad lock"); }
        if (statsOn) {
            long n3 = System.nanoTime(), pc1 = android.os.Debug.threadCpuTimeNanos();
            stPrepNs += nL - n0; stLockNs += n1 - nL; stLockCpu += lc1 - lc0; stLockMax = Math.max(stLockMax, n1 - nL);
            stPaintNs += n2 - n1; stPostNs += n3 - n2; stPostCpu += pc1 - pc0;
            if (moved) { stMoved++; stMovedCpu += lc1 - lc0; }
            stFrames++; if (!full) stPart++; stPx += (long) dirty.width() * dirty.height(); stAllPx += (long) whole.width() * whole.height(); stat(n0, cpu0);
        }
        if (sig == NOT_READY) { forced = true; return; }   // posted without the pad on it: whole next time
        shownSig = sig; forced = false; again = !done;
        if (again) request();
        if (frames++ == 0) android.util.Log.i("dm", "[java] pad surface: first frame in " + (SystemClock.uptimeMillis() - t0) + " ms (paint " + (p1 - p0) + " ms" + (mode == 2 ? ", HWUI canvas" : "") + ")");
    }
    private boolean hwBroken;   // [r9b] lockHardwareCanvas failed once: CPU canvas for the rest of the run
    // [r9] DM_PAD_STATS=1: one line every 10 s; a window starts at its first frame, the CPU time is this thread's from the start to the end of each frame
    private void stat(long n0, long cpu0) {
        if (stT0 == 0) { stT0 = n0; stRt0 = rtCpuNs(); }
        stCpu += android.os.Debug.threadCpuTimeNanos() - cpu0;
        long span = System.nanoTime() - stT0;
        if (span < 10000000000L) return;
        int f = Math.max(1, stFrames); double sec = span / 1e9;
        long rt1 = rtCpuNs(); String rt = stRt0 >= 0 && rt1 >= stRt0 ? String.format(java.util.Locale.ROOT, "%.2f ms/s", (rt1 - stRt0) / 1e6 / sec) : "n/a";
        int held = stFrames - stMoved;
        android.util.Log.i("dm", String.format(java.util.Locale.ROOT,
            "[java] pad draw stats %.1f s: %d frames (%.1f/s, %d partial, %d unchanged skipped), cpu %.2f ms/s = %.3f ms/frame; per frame: prep %.3f, lock %.3f (thread cpu %.3f, max %.2f), paint %.3f, post %.3f (thread cpu %.3f) ms;"
                + " lock cpu: rect moved (copy-back likely) %d frames %.3f ms, rect held %d frames %.3f ms; area %.1f %% of the surface (%s, %s, %s, %s); RenderThread cpu %s",
            sec, stFrames, stFrames / sec, stPart, stSkip, stCpu / 1e6 / sec, stCpu / 1e6 / f,
            stPrepNs / 1e6 / f, stLockNs / 1e6 / f, stLockCpu / 1e6 / f, stLockMax / 1e6, stPaintNs / 1e6 / f, stPostNs / 1e6 / f, stPostCpu / 1e6 / f,
            stMoved, stMoved > 0 ? stMovedCpu / 1e6 / stMoved : 0.0, held, held > 0 ? (stLockCpu - stMovedCpu) / 1e6 / held : 0.0,
            stAllPx > 0 ? 100.0 * stPx / stAllPx : 0.0, surfMode == 2 ? "HWUI canvas" : partOn ? "partial" : "DM_PAD_DIRTY=0", stableBoxes ? "stable boxes" : "moving boxes",
            gapNs > 0 ? "cap " + (1000000000L / gapNs) + "/s" : "no cap", benchHz > 0 ? "test knob " + benchHz + "/s" : "no test knob", rt));
        stT0 = 0; stCpu = 0; stLockNs = stPaintNs = stPostNs = stPx = stAllPx = 0; stFrames = stPart = stSkip = 0;
        stPrepNs = stLockCpu = stLockMax = stPostCpu = stMovedCpu = 0; stMoved = 0;
    }
    // [r9b] the CPU ns of the process's HWUI RenderThread (/proc/self/task/<tid>/schedstat, first field), -1 when not found
    private long rtCpuNs() {
        if (rtTid == 0) {
            java.io.File[] ts = new java.io.File("/proc/self/task").listFiles();
            if (ts != null) for (java.io.File t : ts) if ("RenderThread".equals(line(new java.io.File(t, "comm")))) { try { rtTid = Integer.parseInt(t.getName()); } catch (NumberFormatException e) { /* no */ } break; }
            if (rtTid == 0) return -1;   // not there yet: looked up again next window
        }
        String l = line(new java.io.File("/proc/self/task/" + rtTid + "/schedstat"));
        if (l == null) { rtTid = 0; return -1; }
        try { return Long.parseLong(l.split(" ")[0]); } catch (NumberFormatException e) { return -1; }
    }
    private static String line(java.io.File f) {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(f))) { String s = r.readLine(); return s == null ? null : s.trim(); }
        catch (java.io.IOException e) { return null; }
    }
}
