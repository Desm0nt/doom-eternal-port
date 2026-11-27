#!/usr/bin/env python3
"""[replay 27.11] Touch recording -> replay script for frontend-common TouchReplay.java (DM_TOUCH_REPLAY=<file> in dm/env).

Inputs (either):
  * an adb capture: `adb shell getevent -t /dev/input/eventN > X.getevent` (timestamps = CLOCK_MONOTONIC on Android), with
    `getevent -lp /dev/input/eventN > X.getevent-lp` next to it (axis ranges), optionally X.launch-mono (a `logcat -v monotonic` line of
    ActivityTaskManager START: its first number = the launch time) and a logcat (`-v monotonic` or plain) holding the game's
    "[anchor] <name> #<n> mono <s> s" lines (hle_eternal_ui.c console Printf hook) and "[replay] anchor start mono <s> s" (TouchReplay.begin);
  * an in-app recording (DM_TOUCH_RECORD=<file>, header "dm-touch-rec 1"): window pixels, anchors inside.

Phases: every phase is anchored on a game event; its events are timed from that event, so loading / video lengths stop mattering.
  --plan start,load+1   (default) phase 1 from the app start, phase 2 from the 1st LevelLoadCompleted after phase 1's last touch.
  Anchor names: start, launch (a load screen starts), load (idLoadScreen::LevelLoadCompleted), map ("Map loaded in"), video (bink start).
  Spec: name (= name+1 relative), name+K (K-th after the previous phase's last event), name#N (N-th since the app start).
  Without anchor times for the recording the phase split is the largest gaps between touches (len(plan)-1 of them) and a phase's anchor is
  put --lead seconds (default 1.5) before its first touch; with a logcat the real anchor times are used (--logcat).

Coordinates: adb captures stay raw panel units ("natural W H"): the phone turns them by its own display rotation at replay (same
orientation as when recorded); --rotation 0..3 [--screen 2400x1080] writes window pixels instead.

  python touch_rec.py work/ab/rec/f35-r4-merge0.getevent -o work/ab/rec/f35-r4-merge0.replay
  python touch_rec.py X.getevent --logcat other_run.logcat --rebase --plan video+2,load+1   (anchor times borrowed from a later run)
  python touch_rec.py rec.dmrec --plan start,load+1 -o rec.replay
"""
import argparse, json, os, re, sys

ABS_MT_SLOT, ABS_MT_TRACKING_ID, ABS_MT_POSITION_X, ABS_MT_POSITION_Y, ABS_X, ABS_Y = 0x2f, 0x39, 0x35, 0x36, 0x00, 0x01
LABELS = {'ABS_MT_SLOT': ABS_MT_SLOT, 'ABS_MT_TRACKING_ID': ABS_MT_TRACKING_ID, 'ABS_MT_POSITION_X': ABS_MT_POSITION_X,
          'ABS_MT_POSITION_Y': ABS_MT_POSITION_Y, 'ABS_X': ABS_X, 'ABS_Y': ABS_Y, 'SYN_REPORT': 0, 'EV_SYN': 0, 'EV_KEY': 1, 'EV_ABS': 3}
LINE = re.compile(r'^\s*\[\s*([0-9]+\.[0-9]+)\]\s*(?:/dev/input/\S+:\s*)?(\S+)\s+(\S+)\s+(\S+)\s*$')


def num(tok):
    if tok in LABELS: return LABELS[tok]
    if tok in ('DOWN', 'UP'): return 1 if tok == 'DOWN' else 0
    v = int(tok, 16)
    return v - (1 << 32) if v >= 1 << 31 else v


def read_lp(path):
    rng = {}
    if path and os.path.exists(path):
        for l in open(path, encoding='utf-8', errors='replace'):
            m = re.search(r'(ABS_MT_POSITION_X|ABS_MT_POSITION_Y|ABS_X|ABS_Y|\b0035\b|\b0036\b)\s*:.*?min\s+(-?\d+),\s*max\s+(-?\d+)', l)
            if m:
                k = {'0035': 'ABS_MT_POSITION_X', '0036': 'ABS_MT_POSITION_Y'}.get(m.group(1), m.group(1))
                rng[k] = (int(m.group(2)), int(m.group(3)))
    x = rng.get('ABS_MT_POSITION_X') or rng.get('ABS_X'); y = rng.get('ABS_MT_POSITION_Y') or rng.get('ABS_Y')
    return x, y


def parse_getevent(path):
    """-> frames: list of (t_seconds, [(slot, 'd'|'m'|'u', x, y), ...]) in raw panel units (protocol B, single-touch fallback)."""
    slots, cur, frames, dirty = {}, 0, [], set()
    for l in open(path, encoding='utf-8', errors='replace'):
        m = LINE.match(l)
        if not m: continue
        t = float(m.group(1)); ty, code, val = num(m.group(2)), num(m.group(3)), num(m.group(4))
        if ty == 3:
            if code == ABS_MT_SLOT: cur = val; continue
            s = slots.setdefault(cur, {'id': -1, 'x': 0, 'y': 0, 'down': False, 'new': False, 'up': False})
            if code == ABS_MT_TRACKING_ID:
                if val < 0: s['up'] = s['down']
                else: s['id'] = val; s['new'] = True
                dirty.add(cur)
            elif code in (ABS_MT_POSITION_X, ABS_X): s['x'] = val; dirty.add(cur)
            elif code in (ABS_MT_POSITION_Y, ABS_Y): s['y'] = val; dirty.add(cur)
        elif ty == 0 and code == 0:   # SYN_REPORT: one frame
            ev = []
            for k in sorted(dirty):
                s = slots[k]
                if s['new'] and not s['down']: ev.append((k, 'd', s['x'], s['y'])); s['down'] = True
                elif s['up']: ev.append((k, 'u', s['x'], s['y'])); s['down'] = False
                elif s['down']: ev.append((k, 'm', s['x'], s['y']))
                s['new'] = s['up'] = False
            dirty.clear()
            if ev: frames.append((t, ev))
    return frames


def parse_dmrec(path):
    frames, anchors, screen, start = {}, {}, None, None
    for l in open(path, encoding='utf-8', errors='replace'):
        w = l.split()
        if not w: continue
        if w[0] == 'screen': screen = (float(w[1]), float(w[2]))
        elif w[0] == 'start': start = float(w[1]) / 1000
        elif w[0] == 'a': anchors.setdefault(w[1], {})[int(w[2])] = float(w[3]) / 1000
        elif w[0] == 'e': frames.setdefault(float(w[1]) / 1000, []).append((int(w[2]), w[3], float(w[4]), float(w[5])))
    if start is not None: anchors.setdefault('start', {})[1] = start
    return sorted(frames.items()), anchors, screen


def read_anchors(paths, launch):
    """[anchor] lines of a logcat -> {name: {n: mono seconds}}; plus start (TouchReplay.begin) / the activity launch."""
    an = {}
    for p in paths or []:
        for l in open(p, encoding='utf-8', errors='replace'):
            m = re.search(r'\[anchor\] (\w+) #(\d+) mono ([0-9.]+) s', l)
            if m: an.setdefault(m.group(1), {})[int(m.group(2))] = float(m.group(3)); continue
            m = re.search(r'\[replay\] anchor start mono ([0-9.]+) s', l)
            if m: an.setdefault('start', {})[1] = float(m.group(1))
    if 'start' not in an and launch is not None: an['start'] = {1: launch}
    return an


def parse_plan(s):
    out = []
    for p in s.split(','):
        p = p.strip(); m = re.fullmatch(r'(\w+?)(?:([#+])(\d+))?', p)
        if not m: sys.exit('bad --plan entry ' + p)
        name, kind, n = m.group(1), m.group(2) or ('#' if m.group(1) == 'start' else '+'), int(m.group(3) or 1)
        out.append((name, kind, n))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('input'); ap.add_argument('-o', '--out')
    ap.add_argument('--lp', help='getevent -lp output (default <input>-lp)')
    ap.add_argument('--launch', type=float, help='app launch, CLOCK_MONOTONIC s (default from <base>.launch-mono)')
    ap.add_argument('--logcat', action='append', help='logcat with [anchor] lines (several allowed)')
    ap.add_argument('--rebase', action='store_true', help='the logcat is from ANOTHER run: shift its anchors so its app start '
                    '([replay] anchor start) falls on the launch of this recording (approximate: load / video lengths vary between runs)')
    ap.add_argument('--plan', default='start,load+1'); ap.add_argument('--lead', type=float, default=1.5)
    ap.add_argument('--rotation', type=int, choices=range(4)); ap.add_argument('--screen', default='2400x1080')
    a = ap.parse_args()
    base = re.sub(r'\.(getevent|dmrec|txt)$', '', a.input)
    head = open(a.input, encoding='utf-8', errors='replace').readline()
    if head.startswith('dm-touch-rec'):
        frames, anchors, screen = parse_dmrec(a.input); unit = 'screen %g %g' % screen
        conv = lambda x, y: (x, y)
    else:
        frames = parse_getevent(a.input)
        xr, yr = read_lp(a.lp or a.input + '-lp')
        if not xr: sys.exit('no axis ranges: give --lp (getevent -lp output)')
        W, H = xr[1] - xr[0] + 1, yr[1] - yr[0] + 1
        launch = a.launch
        if launch is None and os.path.exists(base + '.launch-mono'):
            m = re.match(r'\s*([0-9]+\.[0-9]+)', open(base + '.launch-mono', encoding='utf-8', errors='replace').read())
            launch = float(m.group(1)) if m else None
        if launch is None and os.path.exists(base + '.anchor.json'):
            try: launch = json.load(open(base + '.anchor.json')).get('launch_monotonic')
            except Exception: pass
        anchors = read_anchors(a.logcat, None if a.rebase else launch)
        if a.rebase:
            if launch is None or 'start' not in anchors: sys.exit('--rebase needs the recording launch and a [replay] anchor start line')
            d = launch - anchors['start'][1]
            anchors = {k: {n: t + d for n, t in v.items()} for k, v in anchors.items()}
        if a.rotation is None:
            unit = 'natural %d %d' % (W, H); conv = lambda x, y: (x - xr[0], y - yr[0])
        else:
            SW, SH = (float(v) for v in a.screen.lower().split('x'))
            def conv(x, y, r=a.rotation):
                u, v = (x - xr[0]) / W, (y - yr[0]) / H
                sx, sy = [(u, v), (v, 1 - u), (1 - u, 1 - v), (1 - v, u)][r]
                return sx * SW, sy * SH
            unit = 'screen %g %g' % (SW, SH)
    if not frames: sys.exit('no touch frames in ' + a.input)
    plan = parse_plan(a.plan)
    # phase boundaries (index of each phase's first frame)
    downs = [i for i, (t, ev) in enumerate(frames) if any(e[1] == 'd' for e in ev)]
    starts, abase, notes = [0], [], []
    def lookup(name, kind, n, after):
        occ = sorted(anchors.get(name, {}).items())
        if kind == '#': return dict(occ).get(n)
        later = [t for _, t in occ if after is None or t > after]
        return later[n - 1] if len(later) >= n else None
    have = all(p[0] in anchors for p in plan)
    if have:   # pass 1: a phase starts at the first frame at / after its anchor (relative anchors: after the previous anchor)
        prev = None
        for k, (name, kind, n) in enumerate(plan):
            t = lookup(name, kind, n, prev)
            if t is None: have = False; break
            if k: starts.append(next((i for i, (ft, _) in enumerate(frames) if ft >= t and i >= starts[-1]), len(frames)))
            prev = t
    if not have:
        starts = [0]
        if len(plan) > 1:   # the largest gaps before a touch-down
            gaps = sorted(((frames[i][0] - frames[i - 1][0], i) for i in downs if i > 0), reverse=True)[:len(plan) - 1]
            starts += sorted(i for _, i in gaps)
        while len(starts) < len(plan): starts.append(len(frames))
    prev_end = None
    for k, (name, kind, n) in enumerate(plan):   # pass 2: the anchor time (relative: after the previous phase's last event, as the replay does)
        t_an = lookup(name, kind, n, prev_end)
        first = frames[starts[k]][0] if starts[k] < len(frames) else None
        if t_an is None or (first is not None and t_an > first):
            if t_an is not None: notes.append('phase %d: %s %s%d at %.3f is after its first touch %.3f: lead used' % (k + 1, name, kind, n, t_an, first))
            else: notes.append('phase %d: no time for %s %s%d in the recording: put %.1f s before its first touch' % (k + 1, name, kind, n, a.lead))
            t_an = (first if first is not None else 0) - a.lead
        abase.append(t_an)
        end = (starts[k + 1] if k + 1 < len(plan) else len(frames)) - 1
        if end >= 0 and end >= starts[k]: prev_end = frames[end][0]
    starts = starts[:len(plan)]
    out = ['dm-touch-replay 1', '# from %s (%d frames, %d touch-downs)' % (os.path.basename(a.input), len(frames), len(downs)), unit]
    summary = []
    for k, (name, kind, n) in enumerate(plan):
        lo = starts[k]; hi = starts[k + 1] if k + 1 < len(starts) else len(frames)
        if lo >= hi: notes.append('phase %d (%s) has no events' % (k + 1, name)); continue
        out.append('phase %s %s' % (name, ('%d' % n) if kind == '#' else '+%d' % n))
        nd = 0
        for t, ev in frames[lo:hi]:
            ms = (t - abase[k]) * 1000
            for slot, c, x, y in ev:
                sx, sy = conv(x, y); nd += c == 'd'
                out.append('e %.1f %d %s %.1f %.1f' % (ms, slot, c, sx, sy))
        summary.append('phase %d %s%s%d: %d frames, %d touch-downs, %.1f..%.1f s after the anchor' % (
            k + 1, name, kind, n, hi - lo, nd, frames[lo][0] - abase[k], frames[hi - 1][0] - abase[k]))
    dst = a.out or base + '.replay'
    open(dst, 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')
    print('%s -> %s (%s)' % (a.input, dst, unit))
    for s in summary + notes: print('  ' + s)


if __name__ == '__main__':
    main()
