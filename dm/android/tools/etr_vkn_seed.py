#!/usr/bin/env python3
"""[ETERNAL route B 3.3] The warm-up seed of route B (DM_VK_NATIVE=1): merge phones' pipeline lists into one portable seed.

Input: files/dm/etr-vkn-pipeline-list.bin of one or more phones (dm/host/hle_etr_vkn_warm.c: a 48-byte header "ETRVKNPL" bound to
the device, then 384-byte records with an FNV-1a checksum). Output: etr-vkn-seed.bin = header "ETRVKNSD" (no device: vendor, device,
driver, uuid zero) + the good records of all inputs, de-duplicated by their portable identity (the record without its recorded
render-pass VkFormats: a device makes its passes from the NVN formats by its own rule). Put it into the shader directory (or its
parent, files/dm) next to the packs; DM_VK_NATIVE_SEED=1 pre-builds its records when their programs load, =2 only compares.

  etr_vkn_seed.py build -o etr-vkn-seed.bin list1.bin [list2.bin ...]
  etr_vkn_seed.py dump list-or-seed.bin
"""
import argparse
import struct
import sys

HDR, REC, SUM_AT = 48, 384, 376
PCOLOR, PDEPTH_END = 76, 112
MAGIC_LIST, MAGIC_SEED, VERSION = b'ETRVKNPL', b'ETRVKNSD', 1


def fnv(b):
    h = 1469598103934665603
    for x in b:
        h = ((h ^ x) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def records(path):
    """The good records of a list or a seed file (bytes each) and the count of bad ones."""
    data = open(path, 'rb').read()
    if len(data) < HDR or data[:8] not in (MAGIC_LIST, MAGIC_SEED):
        raise SystemExit(f'{path}: not a route-B pipeline list / seed')
    version, rec_size = struct.unpack_from('<II', data, 8)
    if version != VERSION or rec_size != REC:
        raise SystemExit(f'{path}: version {version} / record size {rec_size}, want {VERSION} / {REC}')
    good, bad = [], 0
    for i in range(HDR, len(data) - REC + 1, REC):
        r = data[i:i + REC]
        if struct.unpack_from('<Q', r, SUM_AT)[0] != fnv(r[:SUM_AT]):
            bad += 1
            continue
        good.append(r)
    return good, bad, (len(data) - HDR) % REC


def ident(r):
    return r[:PCOLOR] + bytes(PDEPTH_END - PCOLOR) + r[PDEPTH_END:SUM_AT]


def build(args):
    seen, out, total_bad = set(), [], 0
    for p in args.lists:
        good, bad, torn = records(p)
        total_bad += bad
        new = 0
        for r in good:
            k = ident(r)
            if k not in seen:
                seen.add(k)
                out.append(r)
                new += 1
        print(f'{p}: {len(good)} records, {new} new, {bad} bad{", a torn tail" if torn else ""}')
    hdr = MAGIC_SEED + struct.pack('<IIIIII', VERSION, REC, 0, 0, 0, len(out)) + bytes(16)
    assert len(hdr) == HDR
    with open(args.o, 'wb') as f:
        f.write(hdr)
        for r in out:
            f.write(r)
    print(f'{args.o}: {len(out)} records ({total_bad} bad dropped)')


def dump(args):
    good, bad, torn = records(args.file)
    for n, r in enumerate(good):
        skey = struct.unpack_from('<5Q', r, 0)
        word, = struct.unpack_from('<Q', r, 40)
        fmt = struct.unpack_from('<8H', r, 48)
        dfmt, pas, nrt, prim, restart, variant, stages, has_vtx, pnc, psam = struct.unpack_from('<HHBBBBBBBB', r, 64)
        pcolor = struct.unpack_from('<8I', r, PCOLOR)
        pdepth, = struct.unpack_from('<I', r, 108)
        keys = ' '.join(f'{k:016x}' if k else '-' for k in skey)
        print(f'{n:5d} keys {keys} word {word:#018x} rt {nrt} fmt {list(fmt[:nrt])} depth {dfmt:#x} prim {prim} restart {restart} '
              f'variant {variant} vtx {has_vtx} pass {pnc}x{list(pcolor[:pnc])} depth {pdepth} samples {psam}')
    print(f'{len(good)} records, {bad} bad{", a torn tail" if torn else ""}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    b.add_argument('-o', required=True)
    b.add_argument('lists', nargs='+')
    d = sub.add_parser('dump')
    d.add_argument('file')
    a = ap.parse_args()
    (build if a.cmd == 'build' else dump)(a)


if __name__ == '__main__':
    sys.exit(main())
