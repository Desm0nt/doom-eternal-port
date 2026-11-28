package com.xiaoboluo.d2r;

// [replay 27.11] Repeatable phone runs without a hand on the screen: plays a recorded touch script into the activity's own touch path, and
// records the real touches in the same terms for the next time. Shared front end (frontend-common/java), self-contained: Android APIs only;
// a port wires three calls (DOOM Eternal's DmActivity is the first):
//   TouchReplay.begin(activity, anchors)  right after nativeStart (dm/env is in the environment by then)
//   if (TouchReplay.filter(this, e)) return true;  first line of Activity.dispatchTouchEvent (records; drops real touches while replaying)
//   anchors = (name, n) -> CLOCK_MONOTONIC ns of the n-th occurrence of a game event (n = 0: how many so far; -1 = not yet / unknown).
//     DOOM Eternal: the game console's Printf hook (hle_eternal_ui.c): "launch" a load screen starts, "load" idLoadScreen::LevelLoadCompleted,
//     "map" "Map loaded in ... seconds", "video" a bink video starts. "start" (= begin(), the app start) is always there.
// Switches (dm/env, read once at begin()):
//   DM_TOUCH_REPLAY=<file>      play this script (a path relative to DM_RUNTIME_DIR, i.e. Download/<game>/dm/, or absolute)
//   DM_TOUCH_REPLAY_REAL=1      real touches still reach the game during a replay (default: dropped until the script ends)
//   DM_TOUCH_REPLAY_WAIT=<s>    longest wait for a phase's anchor before the replay gives up (default 300)
//   DM_TOUCH_RECORD=<file>      record the real touches + every anchor occurrence (tools/touch_rec.py turns it into a script)
// Script (tools/touch_rec.py writes it; text, '#' comments):
//   dm-touch-replay 1
//   screen W H            coordinates are window pixels of a W x H window (scaled to this window), or
//   natural W H           coordinates are raw touch panel units (W x H = the axis ranges, portrait); turned by this display's rotation
//   phase <anchor> [N|+K] [-> the following events' times are ms from that anchor: start; name N = its N-th occurrence since the app start;
//                         name +K = its K-th occurrence after the previous phase's last event]
//   e <ms> <id> d|m|u <x> <y>   one pointer of one touch frame; lines with the same ms are one frame
// At the end: "[replay] done: <n> events in <f> frames, <p> phases, lag max <ms> mean <ms>" (lag = dispatch time - due time).
// Recording ("dm-touch-rec 1"): "screen W H", "start <uptime ms>", "e <uptime ms> <id> d|m|u <x> <y>" (every batched sample),
// "a <name> <n> <uptime ms>" (anchor occurrences, polled every 250 ms with their own native time). Times = SystemClock.uptimeMillis().
import android.app.Activity;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Locale;

final class TouchReplay {
    interface Anchors { long time(String name, int n); }
    static final String[] ANCHOR_NAMES = {"launch", "load", "map", "video"};
    private static final String TAG = "dm";

    private static Activity act;
    private static Anchors anchors;
    interface End { void on(boolean ok); }
    static End onEnd;   // [replay 28.11] the port's end hook (true = played to the end): DM_REPLAY_END_CMD
    private static Handler ui;
    private static long startMs;
    private static TouchReplay play;      // the running replay, null when none / finished
    private static boolean allowReal, injecting;
    private static BufferedWriter rec;    // the running recording
    private static boolean recDirty;
    private static final int[] recSeen = new int[ANCHOR_NAMES.length];

    static void begin(Activity a, Anchors src) {
        if (act != null) return;
        act = a; anchors = src; ui = new Handler(Looper.getMainLooper()); startMs = SystemClock.uptimeMillis();
        String dir = env("DM_RUNTIME_DIR");
        Log.i(TAG, String.format(Locale.ROOT, "[replay] anchor start mono %.3f s (app start, TouchReplay.begin)", startMs / 1000.0));
        String r = env("DM_TOUCH_RECORD");
        if (!r.isEmpty()) {
            File f = resolve(dir, r);
            try {
                rec = new BufferedWriter(new FileWriter(f, false));
                View d = a.getWindow().getDecorView();
                rec.write("dm-touch-rec 1\nscreen " + d.getWidth() + " " + d.getHeight() + "\nstart " + startMs + "\n");
                recDirty = true;
                Log.i(TAG, "[record] touches -> " + f);
                ui.postDelayed(TouchReplay::recPoll, 250);
            } catch (IOException e) { Log.e(TAG, "[record] cannot write " + f + ": " + e); rec = null; }
        }
        String p = env("DM_TOUCH_REPLAY");
        if (!p.isEmpty()) {
            File f = resolve(dir, p);
            try {
                TouchReplay t = new TouchReplay();
                t.load(f);
                allowReal = env("DM_TOUCH_REPLAY_REAL").equals("1");
                String w = env("DM_TOUCH_REPLAY_WAIT"); t.waitMs = 300000;
                try { if (!w.isEmpty()) t.waitMs = (long) (Double.parseDouble(w) * 1000); } catch (NumberFormatException e) { /* default */ }
                play = t;
                Log.i(TAG, "[replay] " + f + ": " + t.events.size() + " events, " + t.phases.size() + " phases, " + (t.natural ? "panel" : "window") + " units "
                    + t.srcW + "x" + t.srcH + (allowReal ? ", real touches pass" : ", real touches dropped until it ends"));
                ui.post(t::step);
            } catch (Exception e) { Log.e(TAG, "[replay] cannot read " + f + ": " + e); }
        }
    }

    // First thing in Activity.dispatchTouchEvent: true = drop this (real) event.
    static boolean filter(Activity a, MotionEvent e) {
        if (injecting) return false;
        if (rec != null) record(e);
        return play != null && !allowReal;
    }

    private static String env(String k) { try { String v = android.system.Os.getenv(k); return v == null ? "" : v.trim(); } catch (Throwable t) { return ""; } }
    private static File resolve(String dir, String p) { File f = new File(p); return f.isAbsolute() || dir.isEmpty() ? f : new File(dir, p); }
    private static long anchorMs(String name, int n) {
        if (name.equals("start")) return n == 0 ? 1 : n == 1 ? startMs : -1;
        try { long t = anchors == null ? -1 : anchors.time(name, n); return t < 0 ? -1 : n == 0 ? t : t / 1000000L; } catch (Throwable t) { return -1; }
    }

    // ---- recording
    private static void record(MotionEvent e) {
        try {
            int a = e.getActionMasked(), ai = e.getActionIndex(), n = e.getPointerCount();
            StringBuilder b = new StringBuilder();
            for (int h = 0, hs = e.getHistorySize(); h < hs; h++)
                for (int k = 0; k < n; k++) line(b, e.getHistoricalEventTime(h), e.getPointerId(k), 'm', e.getHistoricalX(k, h), e.getHistoricalY(k, h));
            for (int k = 0; k < n; k++) {
                char c = 'm';
                if ((a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN) && k == ai) c = 'd';
                else if ((a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) && k == ai) c = 'u';
                else if (a == MotionEvent.ACTION_CANCEL) c = 'u';
                line(b, e.getEventTime(), e.getPointerId(k), c, e.getX(k), e.getY(k));
            }
            rec.write(b.toString()); recDirty = true;
        } catch (IOException x) { Log.e(TAG, "[record] write: " + x); rec = null; }
    }
    private static void line(StringBuilder b, long t, int id, char c, float x, float y) {
        b.append("e ").append(t).append(' ').append(id).append(' ').append(c).append(' ')
         .append(String.format(Locale.ROOT, "%.1f %.1f", x, y)).append('\n');
    }
    private static void recPoll() {
        if (rec == null) return;
        try {
            for (int k = 0; k < ANCHOR_NAMES.length; k++) {
                long c = anchorMs(ANCHOR_NAMES[k], 0);
                while (c > recSeen[k]) {
                    int n = ++recSeen[k]; long t = anchorMs(ANCHOR_NAMES[k], n);
                    rec.write("a " + ANCHOR_NAMES[k] + " " + n + " " + t + "\n"); recDirty = true;
                    Log.i(TAG, "[record] anchor " + ANCHOR_NAMES[k] + " #" + n + " at " + t);
                }
            }
            if (recDirty) { rec.flush(); recDirty = false; }
        } catch (IOException x) { Log.e(TAG, "[record] write: " + x); rec = null; return; }
        ui.postDelayed(TouchReplay::recPoll, 250);
    }

    // ---- replay
    private static final class Phase { String name; int n; boolean rel; int first; long base = -1, waitFrom; }
    private static final class Ev { long t; int id; char a; float x, y; int phase; }
    private final ArrayList<Phase> phases = new ArrayList<>();
    private final ArrayList<Ev> events = new ArrayList<>();
    private boolean natural; private float srcW = 1, srcH = 1;
    private long waitMs;
    private int ph = -1, ev, frames, sends; private long lastDispatch = -1, lagMax, lagSum; private long downTime;
    private final ArrayList<Integer> ids = new ArrayList<>();          // pointers down, in index order
    private final ArrayList<float[]> pos = new ArrayList<>();          // their current window positions

    private void load(File f) throws IOException {
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            String l; int lineNo = 0;
            while ((l = r.readLine()) != null) {
                lineNo++; int c = l.indexOf('#'); if (c >= 0) l = l.substring(0, c); l = l.trim(); if (l.isEmpty()) continue;
                String[] w = l.split("\\s+");
                switch (w[0]) {
                    case "dm-touch-replay": break;
                    case "screen": case "natural": natural = w[0].equals("natural"); srcW = Float.parseFloat(w[1]); srcH = Float.parseFloat(w[2]); break;
                    case "phase": {
                        Phase p = new Phase(); p.name = w[1]; p.n = 1; p.first = events.size();
                        if (w.length > 2) { p.rel = w[2].startsWith("+"); p.n = Integer.parseInt(p.rel ? w[2].substring(1) : w[2]); }
                        phases.add(p); break;
                    }
                    case "e": {
                        if (phases.isEmpty()) { Phase p = new Phase(); p.name = "start"; p.n = 1; phases.add(p); }
                        Ev e = new Ev(); e.t = (long) Double.parseDouble(w[1]); e.id = Integer.parseInt(w[2]); e.a = w[3].charAt(0);
                        e.x = Float.parseFloat(w[4]); e.y = Float.parseFloat(w[5]); e.phase = phases.size() - 1; events.add(e); break;
                    }
                    default: throw new IOException("line " + lineNo + ": " + l);
                }
            }
        }
    }

    private float[] map(float x, float y) {
        View d = act.getWindow().getDecorView();
        int[] o = new int[2]; d.getLocationOnScreen(o);
        if (!natural) return new float[] {x * d.getWidth() / srcW, y * d.getHeight() / srcH};
        android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        act.getWindowManager().getDefaultDisplay().getRealMetrics(m);
        float u = x / srcW, v = y / srcH, sx, sy, W = m.widthPixels, H = m.heightPixels;
        switch (act.getWindowManager().getDefaultDisplay().getRotation()) {
            case Surface.ROTATION_90: sx = v * W; sy = (1 - u) * H; break;
            case Surface.ROTATION_180: sx = (1 - u) * W; sy = (1 - v) * H; break;
            case Surface.ROTATION_270: sx = (1 - v) * W; sy = u * H; break;
            default: sx = u * W; sy = v * H;
        }
        return new float[] {sx - o[0], sy - o[1]};
    }

    private void step() {
        if (play != this) return;
        long now = SystemClock.uptimeMillis();
        if (ev >= events.size()) { finish(null); return; }
        Ev e0 = events.get(ev);
        if (e0.phase != ph) {   // entering the next phase: find its anchor
            Phase p = phases.get(e0.phase);
            if (p.waitFrom == 0) { p.waitFrom = now; Log.i(TAG, "[replay] phase " + (e0.phase + 1) + "/" + phases.size() + ": waiting for " + p.name + (p.rel ? " +" : " #") + p.n); }
            long b = -1;
            if (!p.rel) b = anchorMs(p.name, p.n);
            else {
                long count = anchorMs(p.name, 0); int k = 0;
                for (int n = 1; n <= count && b < 0; n++) { long t = anchorMs(p.name, n); if (t > lastDispatch && ++k == p.n) b = t; }
            }
            if (b < 0) {
                if (now - p.waitFrom > waitMs) { finish("no " + p.name + (p.rel ? " +" : " #") + p.n + " within " + waitMs / 1000 + " s"); return; }
                ui.postDelayed(this::step, 50); return;
            }
            p.base = b; ph = e0.phase;
            Log.i(TAG, String.format(Locale.ROOT, "[replay] phase %d/%d: %s%s%d at mono %.3f s (waited %.1f s); its first event %.1f s later",
                ph + 1, phases.size(), p.name, p.rel ? " +" : " #", p.n, b / 1000.0, (now - p.waitFrom) / 1000.0, e0.t / 1000.0));
        }
        Phase p = phases.get(ph);
        // every frame due by now goes out (moves of consecutive frames batched into one event with history, as the input system does)
        MotionEvent pend = null; long pendDue = 0;
        while (ev < events.size() && events.get(ev).phase == ph && p.base + events.get(ev).t <= now) {
            long t = events.get(ev).t; int end = ev; boolean onlyMoves = true;
            while (end < events.size() && events.get(end).phase == ph && events.get(end).t == t) { onlyMoves &= events.get(end).a == 'm'; end++; }
            long due = p.base + t;
            if (onlyMoves && !ids.isEmpty()) {
                for (int i = ev; i < end; i++) { Ev e = events.get(i); int k = ids.indexOf(e.id); if (k >= 0) pos.set(k, map(e.x, e.y)); }
                if (pend == null) { pend = motion(MotionEvent.ACTION_MOVE, due); pendDue = due; }
                else pend.addBatch(due, coords(), 0);
            } else {
                if (pend != null) { send(pend, pendDue, now); pend = null; }
                for (int i = ev; i < end; i++) { Ev e = events.get(i); if (e.a == 'm') { int k = ids.indexOf(e.id); if (k >= 0) pos.set(k, map(e.x, e.y)); } }
                for (int i = ev; i < end; i++) {
                    Ev e = events.get(i); int k = ids.indexOf(e.id);
                    if (e.a == 'd' && k < 0) {
                        int at = 0; while (at < ids.size() && ids.get(at) < e.id) at++;
                        ids.add(at, e.id); pos.add(at, map(e.x, e.y));
                        if (ids.size() == 1) downTime = due;
                        send(motion(ids.size() == 1 ? MotionEvent.ACTION_DOWN : MotionEvent.ACTION_POINTER_DOWN | (at << MotionEvent.ACTION_POINTER_INDEX_SHIFT), due), due, now);
                    } else if (e.a == 'u' && k >= 0) {
                        pos.set(k, map(e.x, e.y));
                        send(motion(ids.size() == 1 ? MotionEvent.ACTION_UP : MotionEvent.ACTION_POINTER_UP | (k << MotionEvent.ACTION_POINTER_INDEX_SHIFT), due), due, now);
                        ids.remove(k); pos.remove(k);
                    }
                }
            }
            frames++; ev = end; lastDispatch = due;
        }
        if (pend != null) send(pend, pendDue, now);
        if (ev >= events.size()) { finish(null); return; }
        Ev n = events.get(ev);
        if (n.phase != ph) ui.post(this::step); else ui.postAtTime(this::step, p.base + n.t);
    }
    private MotionEvent.PointerCoords[] coords() {
        MotionEvent.PointerCoords[] c = new MotionEvent.PointerCoords[ids.size()];
        for (int i = 0; i < c.length; i++) { c[i] = new MotionEvent.PointerCoords(); c[i].x = pos.get(i)[0]; c[i].y = pos.get(i)[1]; c[i].pressure = 1; c[i].size = 0.05f; }
        return c;
    }
    private MotionEvent motion(int action, long t) {
        MotionEvent.PointerProperties[] pp = new MotionEvent.PointerProperties[ids.size()];
        for (int i = 0; i < pp.length; i++) { pp[i] = new MotionEvent.PointerProperties(); pp[i].id = ids.get(i); pp[i].toolType = MotionEvent.TOOL_TYPE_FINGER; }
        return MotionEvent.obtain(downTime, t, action, pp.length, pp, coords(), 0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
    }
    private void send(MotionEvent m, long due, long now) {
        long lag = Math.max(0, now - due); lagMax = Math.max(lagMax, lag); lagSum += lag; sends++;
        injecting = true;
        try { act.dispatchTouchEvent(m); } catch (Throwable t) { Log.e(TAG, "[replay] dispatch: " + t); }
        finally { injecting = false; m.recycle(); }
    }
    private void finish(String why) {
        if (!ids.isEmpty()) {   // fingers still down: lift them
            long t = SystemClock.uptimeMillis();
            while (!ids.isEmpty()) { int k = ids.size() - 1; send(motion(ids.size() == 1 ? MotionEvent.ACTION_UP : MotionEvent.ACTION_POINTER_UP | (k << MotionEvent.ACTION_POINTER_INDEX_SHIFT), t), t, t); ids.remove(k); pos.remove(k); }
        }
        Log.i(TAG, String.format(Locale.ROOT, "[replay] %s: %d of %d events in %d frames (%d MotionEvents), %d phases, lag max %d ms mean %.1f ms",
            why == null ? "done" : "stopped (" + why + ")", ev, events.size(), frames, sends, Math.max(0, ph + 1), lagMax, sends > 0 ? (double) lagSum / sends : 0.0));
        play = null;
        if (onEnd != null) try { onEnd.on(why == null); } catch (Throwable t) { Log.e(TAG, "[replay] end hook: " + t); }
    }
}
