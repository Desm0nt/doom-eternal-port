"""Export DOOM Eternal's (Switch) precompiled NVN shaders from renderProgResource entries.

Where: type 'renderProgResource' in base/gameresources.resources (variations 48 and 311, one entry each per program),
base/gameresources_patch1.resources and base/gameresources_patch2.resources (variation 311 only).  Kraken-compressed.
renderProgResource payload = id header (parameter names, binding tables, ...) + one GLSLCoutput blob (magic 0x19866891,
same container as DOOM 2016's .sb minus the 8-byte id wrapper) + 4 trailing bytes.  GLSLCoutput:
    g+0x44 u32 total size  g+0x48 u32 first section data offset  g+0x4c u32 section count
    g+0x90 + i*0x90: section header (36 x u32): [0] size [1] data offset [2] type (0 = GPU code) [11] NVN stage
        (0 vs, 1 ps, 2 gs, 5 cs) [12] control offset (0) [13] code offset [14] code size [15] control size
    control section (magic 0x98761234) = what the game hands to nvnProgramSetShaders; code area (graphics: 0x30-byte
    0x12345678 header + SPH + instructions + c1; compute: instructions + c1).
Key (same as DOOM 2016 / d2r-mobile, xbg_shader_key.c): sha256(control[:0x880]).hexdigest()[:16].
Variation 311 = retail (RES_VAR_RENDERPROG_SWITCH_RETAIL: the patches ship only it), 48 = the instrumented
non-retail build (every program carries a tracebuffer_t SSBO); the two share no key.
Output per unique key: rec/<key>.rec = bytes(0x38) + code area + control section (the record layout of
doom-port/tools/doom_shader_jobs.py that dmsh_build.job_for / dmsh_vk.job_for expect), plus shaders.tsv listing every
(program, stage) occurrence and report.txt.  Collisions (same key, different code or control bytes) are reported and
make the tool exit 1.
Optional --glslc also writes glslc/<container>/<name>.var<V>.glslc (the raw GLSLCoutput blob per program).

Usage: eternal_shaders.py [romfs] [out] [--glslc]     (defaults work/romfs, work/shaders-nx)
"""
import hashlib, struct, sys
from collections import Counter
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from eternal_resources import Resources

ROOT = Path(__file__).resolve().parents[1]
GLSLC_MAGIC = 0x19866891
CTRL, GPU = bytes.fromhex('34127698'), bytes.fromhex('78563412')
NVN_STAGE = {0: 'vs', 1: 'ps', 2: 'gs', 3: 'hs', 4: 'ds', 5: 'cs'}
CONTAINERS = ['gameresources.resources', 'gameresources_patch1.resources', 'gameresources_patch2.resources']


def find_glslc(d):
    """offset of the GLSLCoutput blob (validated by its total size), or None"""
    m = struct.pack('<I', GLSLC_MAGIC)
    i = d.find(m)
    while i >= 0:
        if i + 0x50 <= len(d):
            total, doff, nsec = struct.unpack_from('<3I', d, i + 0x44)
            if 0 < nsec < 8 and i + total <= len(d) and doff <= total:
                return i
        i = d.find(m, i + 4)
    return None


def parse_glslc(g, name):
    """-> [(stage, code_area, control)] in container order"""
    total, doff, nsec = struct.unpack_from('<3I', g, 0x44)
    secs = []
    for i in range(nsec):
        h = struct.unpack_from('<36I', g, 0x90 + i * 0x90)
        assert h[2] == 0 and h[0] == h[14] + h[15] == h[20] and h[12] == 0, (name, i, h[:21])
        base = h[1]
        ctrl, code = g[base + h[12]:base + h[12] + h[15]], g[base + h[13]:base + h[13] + h[14]]
        stage = NVN_STAGE[h[11]]
        assert ctrl[:4] == CTRL, (name, i)
        assert (code[:4] == GPU) == (stage != 'cs'), (name, i, stage)
        c1o, c1t = struct.unpack_from('<2I', ctrl, 0x700)
        assert c1o <= c1t == len(code), (name, i, c1o, c1t, len(code))
        secs.append((stage, code, ctrl))
    return secs


def main(argv):
    glslc = '--glslc' in argv
    argv = [a for a in argv if a != '--glslc']
    romfs = Path(argv[0]) if argv else ROOT / 'work' / 'romfs'
    out = Path(argv[1]) if len(argv) > 1 else ROOT / 'work' / 'shaders-nx'
    (out / 'rec').mkdir(parents=True, exist_ok=True)
    recs, rows, stats, problems = {}, [], Counter(), []
    for cname in CONTAINERS:
        r = Resources(romfs / 'base' / cname)
        for e in r.select('renderProgResource'):
            d = r.read(e)
            go = find_glslc(d)
            if go is None:
                problems.append(f'no GLSLCoutput: {cname} {e.name} var{e.variation}')
                continue
            total = struct.unpack_from('<I', d, go + 0x44)[0]
            g = d[go:go + total]
            stats[f'trailing bytes {len(d) - go - total}'] += 1
            if find_glslc(d[go + total:]) is not None:
                problems.append(f'second GLSLCoutput: {cname} {e.name}')
            if glslc:
                p = out / 'glslc' / cname.split('.')[0] / f'{e.name.replace("$", "@").replace("=", "_")}.var{e.variation}.glslc'
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(g)
            secs = parse_glslc(g, e.name)
            stats['programs ' + '+'.join(s for s, _, _ in secs)] += 1
            for stage, code, ctrl in secs:
                key = hashlib.sha256(ctrl[:0x880]).hexdigest()[:16]
                rec = bytes(0x38) + code + ctrl
                if key in recs:
                    if recs[key] != rec:
                        problems.append(f'KEY COLLISION {key}: {cname} {e.name} {stage}')
                else:
                    recs[key] = rec
                    (out / 'rec' / f'{key}.rec').write_bytes(rec)
                rows.append(f'{key}\t{stage}\t{e.name}\t{e.variation}\t{cname}\t{e.index}\t{e.version}\t'
                            f'{len(code)}\t{len(ctrl)}\t{go}\n')
    # live = the copy the resource manager resolves: packagemapspec.json lists patch2 before patch1 before the base
    # file, so the newest container holding (program, variation) wins
    prio = {c: i for i, c in enumerate(CONTAINERS)}
    win = {}
    for r in rows:
        f = r.split('\t')
        win[(f[2], f[3])] = max(win.get((f[2], f[3]), -1), prio[f[4]])
    out_rows, live = [], set()
    for r in rows:
        f = r.rstrip('\n').split('\t')
        is_live = prio[f[4]] == win[(f[2], f[3])]
        if is_live and f[3] == '311': live.add(f[0])
        out_rows.append('\t'.join(f + ['1' if is_live else '0']) + '\n')
    rows = out_rows
    stats[f'live retail (variation 311) unique keys: {len(live)}'] = len(live)
    (out / 'shaders.tsv').write_text('key\tstage\tprogram\tvariation\tcontainer\tentry\tversion\tcode\tcontrol\tglslc_off\tlive\n'
                                     + ''.join(rows))
    st = Counter(r.split('\t')[1] for r in rows)
    ukst = Counter()
    seen = set()
    for r in rows:
        k, s = r.split('\t')[:2]
        if k not in seen: seen.add(k); ukst[s] += 1
    rep = [f'{len(rows)} stage occurrences, {len(recs)} unique keys',
           'occurrences per stage: ' + ', '.join(f'{k}={v}' for k, v in sorted(st.items())),
           'unique keys per stage: ' + ', '.join(f'{k}={v}' for k, v in sorted(ukst.items())),
           *[f'{v:6d} {k}' for k, v in sorted(stats.items())], *problems]
    (out / 'report.txt').write_text('\n'.join(rep) + '\n')
    print('\n'.join(rep[:20]))
    if len(problems) > 20: print('...', len(problems), 'problems, see report.txt')
    return 1 if any('COLLISION' in p for p in problems) else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
