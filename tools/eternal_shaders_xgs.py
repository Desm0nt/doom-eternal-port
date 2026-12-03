"""DOOM Eternal: build a complete shader pack (XGS1 bundles) with the patched translator, then check and document it.

Runs, in order (nothing outside <out>, <out>.meta and the translator build dir is written; src/dm stays unmodified):
  1. tools/build_dmsh_xlate_eternal.py <build>                -> the patched translator (Ryujinx copy + tools/dmsh_xlate_eternal_patches)
  2. src/dm/gfx/tools/dmsh_vk_eternal.py (imported unchanged)  -> <out>/<key>.xgs, <out>/_vk_build.json / .txt, <out>/_chain.json, META <out>.meta
  3. geometry interface compaction (G6): a geometry shader whose input locations reach past the device budget
     (maxGeometryInputComponents 64 on Adreno / turnip: VUID-RuntimeSpirv-Location-06272) gets ONE order-preserving location map shared by
     every interface linked to it (vertex outputs -> geometry inputs, geometry outputs -> pixel inputs, through every live program), so each
     producer / consumer pair still matches and a host that drops the geometry stage still sees vertex outputs at the pixel input locations.
     Applied to the SPIR-V in the bundle (Location literals only; sizes and everything else unchanged) and re-validated.
  4. spirv-val (--target-env vulkan1.1, NDK shader-tools) on the SPIR-V of EVERY bundle in <out>
  5. <out>/_fixes.json + _dropped.txt: every translator note that means a dropped / unsupported / approximated operation, per key, and the
     fix decisions ([gmem] resolved global memory, [attr] integer vertex inputs, [surface] inventory, interface maps)
  6. with --compare <installed pack>: <out>/_diff.json + _diff.txt, every key whose bundle bytes changed and why (each change must be explained)
Pool lengths are pinned: POOL_TEX = POOL_SAMP = 65536 (the installed pack; a default-4096 build differs in the 1211 pool-array bundles);
--pool N overrides deliberately, an environment POOL_TEX / POOL_SAMP that disagrees is refused.
Usage: eternal_shaders_xgs.py <out dir> [--keys live|all|@file] [--jobs work/shaders-jobs] [--build work/shaders-fix/build]
                              [--compare work/shaders-live65k] [--old-meta <meta dir of a rebuild of the compared pack>] [--pool 65536] [-j 8]
"""
import argparse, collections, concurrent.futures as cf, hashlib, json, os, re, shutil, struct, subprocess, sys, uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# [setup] the game tree: DM_ETERNAL_DM (a checkout's dm/), else <repository>/dm, else <repository>/src/dm (the port's own layout)
DM = Path(os.environ['DM_ETERNAL_DM']) if os.environ.get('DM_ETERNAL_DM') else next((p for p in (ROOT / 'dm', ROOT / 'src' / 'dm') if p.is_dir()), ROOT / 'dm')
TOOLS = DM / 'gfx' / 'tools'
GS_INPUT_COMPONENTS = 64      # maxGeometryInputComponents (turnip on Adreno 750; VVL counts locations * 4 + built-in components)
GS_BUILTIN_IN = 5             # gl_in[].gl_Position (4) + gl_PointSize (1); no clip / cull distance input after G6


def insts(w):
    i = 5
    while i < len(w):
        n = w[i] >> 16
        if n == 0: raise ValueError('zero-length instruction')
        yield i, w[i] & 0xffff, w[i + 1:i + n]; i += n


def words(b): return list(struct.unpack('<%dI' % (len(b) // 4), b))


def iface(w):
    """{var: (storage class, location)} of the Location-decorated, non-built-in Input / Output variables, plus Location decoration word index"""
    loc, bi, sc, at = {}, set(), {}, {}
    for i, op, a in insts(w):
        if op == 71 and a[1] == 30: loc[a[0]] = a[2]; at[a[0]] = i + 3
        elif op == 71 and a[1] == 11: bi.add(a[0])
        elif op == 59: sc[a[1]] = a[2]
    return {v: (sc.get(v), l) for v, l in loc.items() if v not in bi and sc.get(v) in (1, 3)}, at


def side_locs(spv, side):
    want = 1 if side == 'in' else 3
    return sorted({l for sc, l in iface(words(spv))[0].values() if sc == want})


def remap(spv, side, m):
    w = words(spv); vs, at = iface(w); want = 1 if side == 'in' else 3; n = 0
    for v, (sc, l) in vs.items():
        if sc == want and l in m and m[l] != l: w[at[v]] = m[l]; n += 1
    return struct.pack('<%dI' % len(w), *w), n


def spirv_val(val, spv, tmp):
    if not val: return True, ['spirv-val not found: not checked']   # [setup] optional: it only checks
    p = tmp / (uuid.uuid4().hex + '.spv'); p.write_bytes(spv)
    r = subprocess.run([str(val), '--target-env', 'vulkan1.1', str(p)], capture_output=True, text=True, errors='replace')
    p.unlink(missing_ok=True)
    return r.returncode == 0, (r.stderr.strip() or r.stdout.strip()).splitlines()[:1]


def xgs_split(data):
    h = struct.unpack_from('<8I', data, 0)
    if h[0] != 0x31534758 or h[1] != 1: raise ValueError('not an XGS1 bundle')
    return h, data[len(data) - h[6]:]


# ---- note classification (every "translator:" message that means a lost, unsupported or approximated operation) ----
DROPPED = [
    ('global memory op dropped', r'Failed to (reserve|find) storage buffer'),
    ('unimplemented instruction', r'is not implemented|Unimplemented'),
    ('invalid / unsupported encoding', r'^Invalid |encoding|Invalid barrier|Invalid reduction|Invalid atomic|Invalid load size|Invalid store size'),
    ('output not supported by the host (write dropped)', r'is not supported by the host'),
    ('attribute not valid for the stage', r'is not valid'),
    ('barrier removed', r'barrier will be removed'),
    ('bindless handle not found (texture op removed)', r'Failed to find handle source'),
    ('image format defaulted', r'Unknown format for texture|Unsupported format for texture'),
    ('not enough locations', r'No enough'),
    ('indirect branch targets not found', r'Failed to find targets for BRX'),
]


def classify(notes):
    out = []
    for n in notes:
        if n.startswith('c1 read out of bounds'): out.append(('c1 read out of bounds (reads 0)', n)); continue
        if n.startswith('FP64 lowered'): out.append(('FP64 lowered to FP32 (precision)', n)); continue
        if not n.startswith('translator: '): continue
        t = n[len('translator: '):]
        if t.startswith('['):
            m = re.match(r'\[surface\] SU(LD|ST)\.D \S+ size=(U8|S8|U16|S16) ba=True', t)
            if m: out.append(('sub-word byte-addressed surface access (typed, texel size assumed)', n))
            continue
        for cat, rx in DROPPED:
            if re.search(rx, t): out.append((cat, n)); break
        else: out.append(('other translator message', n))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out', type=Path); ap.add_argument('--keys', default='live'); ap.add_argument('--jobs', type=Path, default=ROOT / 'work' / 'shaders-jobs')
    ap.add_argument('--build', type=Path, default=ROOT / 'work' / 'shaders-fix' / 'build'); ap.add_argument('--compare', type=Path)
    ap.add_argument('--old-meta', type=Path); ap.add_argument('--pool', type=int, default=65536); ap.add_argument('-j', type=int, default=int(os.environ.get('J', '8')))
    ap.add_argument('--no-build', action='store_true', help='reuse the translator in --build')
    ap.add_argument('--rec', type=Path, default=ROOT / 'work' / 'shaders-nx' / 'rec', help='records of tools/eternal_shaders.py')
    ap.add_argument('--meta', type=Path, help='per-key SPIR-V and notes (default <out>.meta)')
    ap.add_argument('--spirv-val', default=os.environ.get('SPIRV_VAL', ''), help='spirv-val executable (optional: checks only)')
    a = ap.parse_args()
    out = a.out.resolve(); meta = a.meta.resolve() if a.meta else Path(str(out) + '.meta')
    if out.name.startswith('shaders-live') and out.parent == (ROOT / 'work').resolve(): sys.exit('[red] refusing to overwrite an installed-pack directory')
    for k in ('POOL_TEX', 'POOL_SAMP'):
        if os.environ.get(k) not in (None, str(a.pool)): sys.exit(f'[red] {k}={os.environ[k]} disagrees with the pinned pool length {a.pool} (pass --pool)')
    os.environ['POOL_TEX'] = os.environ['POOL_SAMP'] = str(a.pool)
    for d in (out, meta):
        if d.exists(): shutil.rmtree(d)
    out.mkdir(parents=True); meta.mkdir()
    # 1. translator
    sys.path.insert(0, str(Path(__file__).resolve().parent)); import build_dmsh_xlate_eternal as bx
    if not a.no_build:
        sys.argv = ['build_dmsh_xlate_eternal.py', str(a.build.resolve())]; bx.main()
    xlate = a.build.resolve() / 'bin' / ('dmsh_xlate.exe' if os.name == 'nt' else 'dmsh_xlate')
    # [setup] spirv-opt is never used: the Python capability trim is what the reference packs used (an SPIRV-Tools with
    # --trim-capabilities would give other bytes); spirv-val, when found, only checks
    val = a.spirv_val if a.spirv_val and shutil.which(a.spirv_val) else ''
    os.environ.update(XLATE=str(xlate), REC=str(a.rec.resolve()), SPIRV_OPT='dm-no-spirv-opt', SPIRV_VAL=val or 'dm-no-spirv-val',
                      META=str(meta), J=str(a.j))
    # 2. translation + packing (dmsh_vk_eternal unchanged)
    sys.path.insert(0, str(TOOLS)); import dmsh_vk_eternal as dve
    keys = [str(a.jobs / 'live.txt')] if a.keys == 'live' else [] if a.keys == 'all' else [a.keys[1:]]
    sys.argv = ['dmsh_vk_eternal.py', str(a.jobs), str(out)] + ['@' + k for k in keys]
    try: dve.main(); rc = 0
    except SystemExit as e: rc = e.code or 0
    if rc: print(f'[red] dmsh_vk_eternal exited {rc}: see {out / "_vk_build.txt"}')
    build = json.load(open(out / '_vk_build.json', encoding='utf-8')); by = {r['key']: r for r in build}
    ok = {k for k, r in by.items() if r['st'] == 'ok'}
    # 3. geometry interface compaction
    jobs = {}
    for ln in open(a.jobs / 'jobs.tsv'):
        c = ln.rstrip('\n').split('\t')
        if c[0] != 'key': jobs[c[0]] = (c[1], c[5].split(','))
    progs = collections.defaultdict(dict)
    for k, (st, srcs) in jobs.items():
        for s in srcs: progs[s][st] = k
    par = {}
    def find(x):
        while par.setdefault(x, x) != x: x = par[x]
        return x
    edges = []
    for p in progs.values():
        chain = [p[s] for s in ('vs', 'gs', 'ps') if s in p]
        if len(chain) < 2 or not all(k in ok for k in chain): continue
        for x, y in zip(chain, chain[1:]): par[find((x, 'out'))] = find((y, 'in')); edges.append((x, y))
    groups = collections.defaultdict(set)
    for x in list(par): groups[find(x)].add(x)
    spv = {k: (meta / (k + '.spv')).read_bytes() for k in ok}
    remaps, done = [], set()
    for g in sorted(k for k in ok if jobs[k][0] == 'gs'):
        gin = side_locs(spv[g], 'in')
        if not gin or (max(gin) + 1) * 4 + GS_BUILTIN_IN <= GS_INPUT_COMPONENTS or g in done: continue
        members = groups.get(find((g, 'in')), set()) | groups.get(find((g, 'out')), set())
        used = sorted({l for k, s in members for l in side_locs(spv[k], s)})
        m = {l: i for i, l in enumerate(used)}
        if (len(used)) * 4 + GS_BUILTIN_IN > GS_INPUT_COMPONENTS:
            remaps.append({'gs': g, 'status': 'does not fit', 'locations': used}); continue
        ch = []
        for k, s in sorted(members):
            new, n = remap(spv[k], s, m)
            if n: spv[k] = new; ch.append(f'{k}.{s}')
            done.add(k)
        remaps.append({'gs': g, 'status': 'compacted', 'map': {str(x): y for x, y in m.items() if x != y}, 'members': sorted(f'{k}.{s}' for k, s in members), 'rewritten': ch})
    touched = {x.split('.')[0] for r in remaps if r['status'] == 'compacted' for x in r['rewritten']}
    tmp = out.parent / (out.name + '.tmp'); tmp.mkdir(exist_ok=True)
    for k in sorted(touched):
        okv, msg = spirv_val(val, spv[k], tmp)
        if not okv: sys.exit(f'[red] {k}: remapped SPIR-V fails spirv-val: {msg}')
        p = out / (k + '.xgs'); data = p.read_bytes(); h, old = xgs_split(data)
        if old != (meta / (k + '.spv')).read_bytes() or len(old) != len(spv[k]): sys.exit(f'[red] {k}: bundle SPIR-V differs from META')
        p.write_bytes(data[:len(data) - h[6]] + spv[k]); (meta / (k + '.spv')).write_bytes(spv[k])
        vj = meta / (k + '.vk.json'); v = json.load(open(vj, encoding='utf-8')); v['sha256'] = hashlib.sha256(spv[k]).hexdigest()
        json.dump(v, open(vj, 'w', encoding='utf-8'), ensure_ascii=False)
        by[k].setdefault('notes', []).append('[iface] interface locations remapped ' + json.dumps(next(r['map'] for r in remaps if r['status'] == 'compacted' and any(x.startswith(k + '.') for x in r['rewritten']))))
    # every producer -> consumer edge still matches (each consumer input location is an output of the producer)
    bad_edges = [f'{x}->{y} {sorted(set(side_locs(spv[y], "in")) - set(side_locs(spv[x], "out")))}' for x, y in sorted(set(edges))
                 if jobs[y][0] == 'gs' and set(side_locs(spv[y], 'in')) - set(side_locs(spv[x], 'out'))]
    gs_over = [g for g in ok if jobs[g][0] == 'gs' and side_locs(spv[g], 'in') and (max(side_locs(spv[g], 'in')) + 1) * 4 + GS_BUILTIN_IN > GS_INPUT_COMPONENTS]
    # 4. spirv-val on every bundle
    files = sorted(out.glob('*.xgs'))
    def val1(p):
        h, s = xgs_split(p.read_bytes()); r = spirv_val(val, s, tmp); return p.stem, r
    with cf.ThreadPoolExecutor(a.j) as ex: vres = dict(ex.map(val1, files))
    shutil.rmtree(tmp, ignore_errors=True)
    vbad = {k: m for k, (good, m) in vres.items() if not good}
    # 5. dropped-op report and fix decisions
    rep = {'keys': len(by), 'ok': len(ok), 'bundles': len(files), 'spirv_val': {'checked': len(vres), 'failed': vbad},
           'interface_compaction': remaps, 'interface_mismatch_after': bad_edges, 'gs_inputs_over_budget_after': sorted(gs_over),
           'dropped': {}, 'decisions': collections.defaultdict(dict)}
    cats = collections.Counter()
    for k, r in sorted(by.items()):
        d = classify(r.get('notes', []))
        if d: rep['dropped'][k] = [{'category': c, 'note': n} for c, n in d]
        for c, _ in d: cats[c] += 1
        for n in r.get('notes', []):
            m = re.search(r'\[(gmem|attr|surface|iface)\]', n)
            if m: rep['decisions'][m.group(1)].setdefault(k, []).append(n.replace('translator: ', ''))
    rep['dropped_by_category'] = dict(cats.most_common())
    json.dump(rep, open(out / '_fixes.json', 'w', encoding='utf-8'), indent=1, ensure_ascii=False)
    lines = [f'{len(ok)}/{len(by)} stages translated; {len(files)} bundles; spirv-val failures {len(vbad)}',
             f'geometry interfaces compacted: {sum(r["status"] == "compacted" for r in remaps)}, not fitting {sum(r["status"] != "compacted" for r in remaps)}; '
             f'GS inputs still over budget {len(gs_over)}; producer/consumer mismatches {len(bad_edges)}', '', 'dropped / unsupported / approximated operations by category:']
    lines += [f'  {n:5d}  {c}' for c, n in cats.most_common()]
    lines += ['', 'per key:']
    for k, d in sorted(rep['dropped'].items()):
        for e in d: lines.append(f'  {k} {by[k]["stage"]}  [{e["category"]}] {e["note"][:300]}')
    (out / '_dropped.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    # chain manifest: add this script, the translator build script and the patch sources
    ch = json.load(open(out / '_chain.json'))
    for f in (Path(__file__).resolve(), Path(__file__).resolve().parent / 'build_dmsh_xlate_eternal.py', *sorted((Path(__file__).resolve().parent / 'dmsh_xlate_eternal_patches').glob('*'))):
        ch[f.name] = hashlib.sha256(f.read_bytes()).hexdigest()[:16]
    ch['xlate_tree_source'] = bx.source_sha(); ch['postpass'] = {'gs_compaction': len(touched), 'gs_input_budget': GS_INPUT_COMPONENTS}
    ch.pop('chain', None); ch['chain'] = hashlib.sha256(json.dumps(ch, sort_keys=True).encode()).hexdigest()[:12]
    json.dump(ch, open(out / '_chain.json', 'w'), indent=1, sort_keys=True)
    json.dump([by[k] for k in sorted(by)], open(out / '_vk_build.json', 'w', encoding='utf-8'), ensure_ascii=False, indent=0)
    # 6. diff against the installed pack
    if a.compare: diff(out, meta, a.compare.resolve(), a.old_meta.resolve() if a.old_meta else None, by, jobs, remaps)
    print('\n'.join(lines[:3 + len(cats) + 1]))
    print('pack:', out, ' meta:', meta, ' chain', ch['chain'])
    sys.exit(1 if rc or vbad or bad_edges or gs_over else 0)


def spv_facts(s):
    w = words(s); f = {'cull': False, 'clip': False, 'img_fmt': {}, 'in_types': {}, 'sbufs': 0}
    for i, op, a in insts(w):
        if op == 72 and a[2] == 11 and a[3] == 4: f['cull'] = True
        if op == 72 and a[2] == 11 and a[3] == 3: f['clip'] = True
    return f


def diff(out, meta, old_dir, old_meta, by, jobs, remaps):
    old_build = {}
    if (old_dir / '_vk_build.json').exists(): old_build = {r['key']: r for r in json.load(open(old_dir / '_vk_build.json', encoding='utf-8'))}
    new = {p.stem: p for p in out.glob('*.xgs')}; old = {p.stem: p for p in old_dir.glob('*.xgs')}
    iface_keys = {x.split('.')[0] for r in remaps if r['status'] == 'compacted' for x in r['rewritten']}
    rows, why_count = [], collections.Counter()
    for k in sorted(set(new) | set(old)):
        if k not in new or k not in old: rows.append({'key': k, 'change': 'added' if k in new else 'removed', 'reasons': []}); continue
        a_, b_ = old[k].read_bytes(), new[k].read_bytes()
        if a_ == b_: continue
        ha, sa = xgs_split(a_); hb, sb = xgs_split(b_)
        fa, fb = spv_facts(sa), spv_facts(sb); notes = by.get(k, {}).get('notes', []); onotes = old_build.get(k, {}).get('notes', [])
        why = []
        if fa['cull'] and not fb['cull']: why.append('G6 gl_PerVertex: CullDistance removed' + (', ClipDistance[8] removed (unused)' if fa['clip'] and not fb['clip'] else ''))
        if k in iface_keys: why.append('G6 geometry interface locations compacted')
        if any('[attr]' in n and 'declared uint' in n for n in notes): why.append('G5 integer vertex input declared uint')
        if any('[gmem]' in n for n in notes) or any('Failed to reserve storage buffer' in n or 'Failed to find storage buffer' in n for n in onotes):
            why.append('G1 global memory ops restored')
        if any(re.search(r'\[surface\] SULD\.D \S+ size=(U8|S8|U16|S16) ba=False', n) for n in notes): why.append('G4 sub-word SULD.D image declared formatless (integer)')
        if any('64-bits F2I' in n for n in onotes): why.append('F2I.64 implemented')
        if ha[3] != hb[3] or a_[32:32 + 32 * ha[3]] != b_[32:32 + 32 * hb[3]]: why.append('binding table changed')
        if not why: why.append('UNEXPLAINED')
        for w in why: why_count[w.split(':')[0] if w.startswith('G6 gl_PerVertex') else w] += 1
        rows.append({'key': k, 'stage': jobs.get(k, ('?',))[0], 'change': 'changed', 'old_sha256': hashlib.sha256(a_).hexdigest(), 'new_sha256': hashlib.sha256(b_).hexdigest(), 'reasons': why})
    unchanged = len(set(new) & set(old)) - sum(r['change'] == 'changed' for r in rows)
    summ = {'compared_with': str(old_dir), 'changed': sum(r['change'] == 'changed' for r in rows), 'unchanged': unchanged,
            'added': [r['key'] for r in rows if r['change'] == 'added'], 'removed': [r['key'] for r in rows if r['change'] == 'removed'],
            'reasons': dict(why_count.most_common()), 'unexplained': [r['key'] for r in rows if 'UNEXPLAINED' in r['reasons']], 'keys': rows}
    json.dump(summ, open(out / '_diff.json', 'w', encoding='utf-8'), indent=1)
    lines = [f'vs {old_dir}: changed {summ["changed"]}, unchanged {unchanged}, added {len(summ["added"])}, removed {len(summ["removed"])}, unexplained {len(summ["unexplained"])}']
    lines += [f'  {n:5d}  {w}' for w, n in why_count.most_common()]
    lines += [''] + [f'{r["key"]} {r.get("stage", "")} {r["change"]}: ' + '; '.join(r['reasons']) for r in rows]
    (out / '_diff.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('\n'.join(lines[:1 + len(why_count)]))


if __name__ == '__main__':
    main()
