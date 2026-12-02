#!/usr/bin/env python3
"""[ETERNAL route B, Р6 2.12] What a pipeline list says about the slow builds: which of the records a run added could have been made
before the run, and how.

A route-B pipeline key (dm/gfx/vkn/vkn_pso.h, record in dm/host/hle_etr_vkn_warm.c) = the program (bundle keys of its stages) + the
variant (0 = its own stages, 1..15 the "в" writer kind, +0x40 merged) + the state word (blend / depth / stencil / raster) + the targets'
NVN formats + primitive / restart + the vertex layout. On Turnip only the STAGES (program + variant class, the layout) decide whether a
build compiles shaders (tens to hundreds of ms) or is a driver-cache hit (< 2 ms): the fixed-function state is packed at build time.

  etr_vkn_warm_cover.py cover LIST [--base N]   the records after the first N (default: all but the ones of the last run are unknown -
                                                give N = the "list N" of the run's first census line, e.g. 498) against the first N:
                                                  same stage set built before (Turnip: fast)  /  a new stage set (slow: compiles);
                                                  their state seen with another program (a programs x states product would hold it)
  etr_vkn_warm_cover.py stats LIST              programs, stage sets, states, the programs x states product size

LIST = files/dm/etr-vkn-pipeline-list.bin of the phone (records are appended in build order: a run's new ones are at the end).
"""
import argparse
import struct
import sys
from collections import Counter

HDR, REC, SUM_AT = 48, 384, 376


def fnv(b):
    h = 1469598103934665603
    for x in b:
        h = ((h ^ x) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def parse(r):
    skey = struct.unpack_from('<5Q', r, 0)
    word, = struct.unpack_from('<Q', r, 40)
    fmt = struct.unpack_from('<8H', r, 48)
    depth_fmt, pas = struct.unpack_from('<2H', r, 64)
    nrt, prim, restart, variant, stages, has_vtx, pncolor, psamples = struct.unpack_from('<8B', r, 68)
    vtx = r[112:372] if has_vtx else b''
    return dict(skey=skey, word=word, fmt=fmt[:nrt], depth=depth_fmt, nrt=nrt, prim=prim, restart=restart, variant=variant,
                stages=stages, vtx=vtx, pas=pas)


def records(path):
    data = open(path, 'rb').read()
    if len(data) < HDR or data[:8] not in (b'ETRVKNPL', b'ETRVKNSD'):
        raise SystemExit(f'{path}: not a route-B pipeline list / seed')
    out, bad = [], 0
    for i in range(HDR, len(data) - REC + 1, REC):
        r = data[i:i + REC]
        if struct.unpack_from('<Q', r, SUM_AT)[0] != fnv(r[:SUM_AT]):
            bad += 1
            continue
        out.append(parse(r))
    return out, bad


def cls(v):   # hle_etr_vkn_warm.c cls_of: -1 diagnostics, 0..15 own stages / writer kind, 16.. merged
    if v & (0x10 | 0x80):
        return -1
    return (v & 0x0F) | (16 if v & 0x40 else 0)


def prog(r):
    return (r['skey'], r['stages'])


def stage_set(r):
    return (r['skey'], r['stages'], cls(r['variant']))


def state(r):
    return (r['word'], r['fmt'], r['depth'], r['nrt'], r['prim'], r['restart'], r['vtx'])


def cover(args):
    recs, bad = records(args.list)
    n = args.base if args.base is not None else len(recs)
    base, new = recs[:n], recs[n:]
    print(f'{args.list}: {len(recs)} records ({bad} bad); base {len(base)}, after it {len(new)}')
    if not new:
        print('nothing after the base: give --base N (the run\'s first "list N" of the census)')
        return
    b_sets = {stage_set(r) for r in base}
    b_progs = {prog(r) for r in base}
    b_states = {state(r) for r in base}
    b_word_fmt = {(r['word'], r['fmt'], r['depth'], r['nrt'], r['prim']) for r in base}
    kinds = Counter()
    seen_sets = set(b_sets)
    for i, r in enumerate(new):
        ss = stage_set(r)
        if ss in seen_sets:
            k = 'stage set built before (fast on Turnip)'
        elif prog(r) in b_progs:
            k = 'program known, NEW variant class (compiles)'
        else:
            k = 'NEW program (compiles)'
        seen_sets.add(ss)
        st = 'state seen' if state(r) in b_states else 'state seen w/o vertex layout' if (r['word'], r['fmt'], r['depth'], r['nrt'], r['prim']) in b_word_fmt else 'NEW state'
        kinds[(k, st)] += 1
        if args.verbose:
            print(f'  #{n + i}: vs {r["skey"][0]:016x} fs {r["skey"][4]:016x} stages {r["stages"]:#x} variant {r["variant"]:#x}: {k}; {st}')
    print('the records after the base:')
    for (k, st), c in sorted(kinds.items(), key=lambda x: -x[1]):
        print(f'  {c:4d}  {k}; {st}')
    slow = sum(c for (k, _), c in kinds.items() if 'compiles' in k)
    print(f'predicted slow (a stage set never built before; on Turnip each compiles): {slow} of {len(new)}')
    print(f'the program pre-build (DM_VK_NATIVE_WARM_PROGS) covers every new stage set of a program the game sets at load '
          f'(all programs are set at load); a programs x states product of the base would hold '
          f'{sum(c for (_, st), c in kinds.items() if st == "state seen")} of {len(new)} keys exactly')


def stats(args):
    recs, bad = records(args.list)
    progs = {prog(r) for r in recs}
    sets = {stage_set(r) for r in recs}
    states = {state(r) for r in recs}
    print(f'{args.list}: {len(recs)} records ({bad} bad): programs {len(progs)}, stage sets {len(sets)}, states {len(states)} '
          f'(without the vertex layout {len({s[:6] for s in states})}); programs x states {len(progs) * len(states)}')
    c = Counter(cls(r['variant']) for r in recs)
    print('  by class: ' + ', '.join(f'{k}: {v}' for k, v in sorted(c.items())))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    a = sp.add_parser('cover'); a.add_argument('list'); a.add_argument('--base', type=int); a.add_argument('-v', '--verbose', action='store_true')
    a.set_defaults(fn=cover)
    a = sp.add_parser('stats'); a.add_argument('list'); a.set_defaults(fn=stats)
    args = ap.parse_args()
    args.fn(args)


if __name__ == '__main__':
    sys.exit(main())
