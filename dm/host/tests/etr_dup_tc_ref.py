#!/usr/bin/env python3
"""[dup 3.12] DM_ETR_DUP_TCREC against the GAME'S OWN CODE (main.raw, update v983040) in unicorn.

The two copies of the triangle-cull record block of the front end 0x331f420 (block 1 from 0x331f708, block 2 from 0x3321828: the
surface's index count, the index counter [x28+0x258] (atomic), the 0x900000 limit, the query slot [x28+0x260] (atomic), the record
{0, 1, firstIndex} at [0x7882668] + slot * 20 and the multi-record loop) run on random fixtures: once as the image has them, then with
the four windows patched to the trampoline page hle_etr_dup.c built (tc_page.bin from etr_dup_test, built for BASE / PAGE / FLAG / CNT)
for every flag value. Expected:
  flag 0  the same exit, registers (x16 aside) and memory
  flag 2  as 0, and the count byte-for-byte 1 exactly when the original refused the slot at the index limit
  flag 1  the same exit and slot unless the original hit the limit (then: a slot); the index counter untouched; record words 2
          (firstIndex) relative to 0; every other byte and the live registers the same
  flag 3  as 1 and the record buffer untouched
usage: python etr_dup_tc_ref.py <main.raw> <tc_page.bin> [fixtures per block]
"""
import random, struct, sys
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import *

BASE, SIZE = 0x100000000, 0x8400000
PAGE, FLAG, CNT = 0x200000000, 0x200001000, 0x200001008
DATA = 0x300000000
CTX, IDXC, SLOTC, LIMS, P20, CNTT, SURF, MULT, MROW, REC = (DATA + o for o in (0x0, 0x1000, 0x1040, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x8000, 0x100000))
REC_SZ = 16384 * 20
STK = 0x400000000; STK_SZ = 0x10000
SITES = [0x331f730, 0x331f7a0, 0x3321844, 0x33218c8]
BLOCK = {1: dict(start=0x331f708, stops=(0x331f7b4, 0x331fc18), ok=0x331f7b4),
         2: dict(start=0x3321828, stops=(0x33218e4, 0x3321de0), ok=0x33218e4)}
G_REC = 0x7882668
LIMIT = 0x900000
X = [UC_ARM64_REG_X0 + i for i in range(29)] + [UC_ARM64_REG_X29, UC_ARM64_REG_X30]


def build(raw, page_words, offs, patched):
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM64_MAX)   # LSE (stadd)
    uc.mem_map(BASE, SIZE); uc.mem_write(BASE, raw[:SIZE])
    uc.mem_map(PAGE, 0x2000); uc.mem_map(DATA, 0x200000); uc.mem_map(STK, STK_SZ)
    if patched:
        uc.mem_write(PAGE, struct.pack('<%dI' % len(page_words), *page_words))
        for i, s in enumerate(SITES):
            t = PAGE + 4 * offs[i]
            uc.mem_write(BASE + s, struct.pack('<IIQ', 0x58000050, 0xd61f0200, t))
    return uc


def fixture(rng, blk):
    f = {}
    f['count'] = rng.choice([3, 36, 300, 6000, 0x3000])
    kind = rng.random()
    f['idx0'] = (LIMIT - f['count'] + rng.randint(-2, 2)) if kind < 0.25 else rng.randint(0, 0x500000)
    f['slot0'] = rng.choice([1, 2, 500, 0x3ffe, 0x3fff, 0x4000]) if rng.random() < 0.3 else rng.randint(1, 3000)
    f['nrec'] = rng.choice([1, 1, 2, 3, 4])
    f['flags'] = rng.getrandbits(64) & ~(1 << 63)
    f['word'] = (f['nrec'] << 4) | (1 << 3) | (rng.getrandbits(32) & 0xffff000f & ~(0xff << 4))
    f['f20'] = rng.getrandbits(64)
    f['pidx'] = rng.randint(0, 7)
    f['p4'] = rng.randint(0, 3)
    f['x23'] = rng.randint(0, 5)
    f['mcounts'] = [rng.randint(1, 5000) for _ in range(8)]
    f['d9'] = rng.getrandbits(64)
    f['spill28'] = rng.getrandbits(64)
    f['regs'] = [rng.getrandbits(64) for _ in range(31)]
    return f


def setup(uc, f, blk):
    w = lambda a, fmt, *v: uc.mem_write(a, struct.pack(fmt, *v))
    uc.mem_write(DATA, bytes(0x200000)); uc.mem_write(STK, bytes(STK_SZ))
    w(CTX + 0x258, '<Q', IDXC); w(CTX + 0x260, '<Q', SLOTC); w(CTX + 0x18, '<Q', LIMS)
    w(IDXC, '<I', f['idx0'] & 0xffffffff); w(SLOTC, '<I', f['slot0']); w(LIMS + 0x3c, '<I', LIMIT)
    w(BASE + G_REC, '<Q', REC)
    w(P20 + 0x11c, '<i', f['pidx']); w(P20 + 0x20, '<Q', f['f20']); w(P20 + 0x50, '<Q', MULT); w(P20 + 4, '<I', f['p4'])
    cbase = CNTT  # x21 + x23 * 0x14 = the count row
    w(cbase + f['x23'] * 0x14 + f['pidx'] * 4, '<I', f['count'])
    w(SURF, '<Q', f['flags']); w(SURF + 8, '<I', f['word'])
    w(MULT + f['p4'] * 0x28 + f['pidx'] * 8, '<Q', MROW)
    for k in range(8): w(MROW + 0xc4 + k * 0x148, '<I', f['mcounts'][k])
    sp = STK + 0x8000; fp = sp + 0x100
    w(fp - 0x28, '<Q', f['spill28']); w(sp + 0x30, '<Q', CTX)
    for i, r in enumerate(X): uc.reg_write(r, f['regs'][i])
    uc.reg_write(UC_ARM64_REG_SP, sp); uc.reg_write(UC_ARM64_REG_X29, fp)
    uc.reg_write(UC_ARM64_REG_X28, CTX); uc.reg_write(UC_ARM64_REG_X20, P20); uc.reg_write(UC_ARM64_REG_X21, CNTT)
    uc.reg_write(UC_ARM64_REG_X23, f['x23']); uc.reg_write(UC_ARM64_REG_X24, SURF)
    uc.reg_write(UC_ARM64_REG_X7, BASE + 0x50b67dc); uc.reg_write(UC_ARM64_REG_X22, 0x80008)
    uc.reg_write(UC_ARM64_REG_D9, f['d9'])


def run(uc, blk):
    b = BLOCK[blk]; out = {}
    def hook(u, addr, size, ud):
        if addr - BASE in b['stops']: out['stop'] = addr - BASE; u.emu_stop()
    h = uc.hook_add(UC_HOOK_CODE, hook)
    uc.emu_start(BASE + b['start'], BASE + 0x3330000, count=20000)
    uc.hook_del(h)
    out['regs'] = [uc.reg_read(r) for r in X]
    out['mem'] = bytes(uc.mem_read(DATA, 0x200000))
    out['cnt'] = struct.unpack('<Q', bytes(uc.mem_read(CNT, 8)))[0]
    return out


def main():
    raw = open(sys.argv[1], 'rb').read()
    pg = open(sys.argv[2], 'rb').read()
    words = list(struct.unpack('<128I', pg[:512])); offs = list(struct.unpack('<4I', pg[512:528]))
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 150
    rng = random.Random(0xd0b)
    fails = checks = 0; seen = dict(limit=0, slot_full=0, multi=0, ok=0)
    def check(c, msg):
        nonlocal fails, checks
        checks += 1
        if not c:
            fails += 1
            if fails < 30: print('FAIL', msg)
    ref = build(raw, None, None, False); pat = build(raw, words, offs, True)
    rec_lo, rec_hi = REC - DATA, REC - DATA + REC_SZ + 256   # the multi-record loop runs past the ring at slot 0x3ffe + n (the game's own)
    for blk in (1, 2):
        for k in range(n):
            f = fixture(rng, blk)
            setup(ref, f, blk); ref.mem_write(REC, b'\0' * REC_SZ); o = run(ref, blk)
            lim = ((f['idx0'] + f['count']) & 0xffffffff) >= LIMIT
            seen['limit'] += lim; seen['multi'] += f['nrec'] > 1; seen['ok'] += o['stop'] == BLOCK[blk]['ok']
            seen['slot_full'] += (not lim) and o['stop'] != BLOCK[blk]['ok']
            for flag in (0, 2, 1, 3):
                setup(pat, f, blk); pat.mem_write(REC, b'\0' * REC_SZ); pat.mem_write(FLAG, bytes([flag])); pat.mem_write(CNT, b'\0' * 8)
                p = run(pat, blk); tag = 'block %d fixture %d flag %d' % (blk, k, flag)
                if flag in (0, 2):
                    check(p['stop'] == o['stop'], tag + ': exit %#x vs %#x' % (p['stop'], o['stop']))
                    check(p['mem'] == o['mem'], tag + ': memory differs')
                    bad = [i for i in range(31) if i not in (15, 16) and p['regs'][i] != o['regs'][i]]   # x15 / x16: dead at the exits (next use a def)
                    check(not bad, tag + ': registers differ: %s' % bad)
                    check(p['cnt'] == (1 if (flag == 2 and lim) else 0), tag + ': count %d, limit hit %d' % (p['cnt'], lim))
                    continue
                if lim:   # the original refused the slot at the limit; the skip gives one (when the slot counter has room)
                    check(p['cnt'] == 0, tag + ': no count at 1 / 3')
                    continue
                check(p['stop'] == o['stop'], tag + ': exit %#x vs %#x' % (p['stop'], o['stop']))
                idx_off = IDXC - DATA
                check(p['mem'][idx_off:idx_off + 4] == struct.pack('<I', f['idx0'] & 0xffffffff), tag + ': the index counter was written')
                pm, om = bytearray(p['mem']), bytearray(o['mem'])
                pm[idx_off:idx_off + 4] = om[idx_off:idx_off + 4] = b'\0' * 4
                if flag == 3:
                    check(not any(pm[rec_lo:rec_hi]), tag + ': records written at 3')
                    pm[rec_lo:rec_hi] = om[rec_lo:rec_hi] = b'\0' * (rec_hi - rec_lo)
                elif o['stop'] == BLOCK[blk]['ok']:
                    slot = struct.unpack('<I', o['mem'][SLOTC - DATA:SLOTC - DATA + 4])[0] - f['nrec']
                    for r in range(f['nrec']):
                        a = rec_lo + (slot + r) * 20 + 8
                        if 0 <= slot + r < 16384 + 8:
                            fo, fp_ = struct.unpack('<I', om[a:a + 4])[0], struct.unpack('<I', pm[a:a + 4])[0]
                            check((fo - fp_) & 0xffffffff == f['idx0'] & 0xffffffff, tag + ': record %d firstIndex %#x vs %#x (idx0 %#x)' % (r, fp_, fo, f['idx0']))
                            pm[a:a + 4] = om[a:a + 4] = b'\0' * 4
                if pm != om:
                    d = [i for i in range(len(pm)) if pm[i] != om[i]]
                    check(False, tag + ': memory beyond the counter / firstIndex differs at DATA+%s (stop %#x, slot0 %#x, nrec %d)' % ([hex(x) for x in d[:6]], o['stop'], f['slot0'], f['nrec']))
                else: check(True, '')
                live = [i for i in range(31) if i not in (10, 11, 12, 13, 14, 15, 16)]
                bad = [i for i in live if p['regs'][i] != o['regs'][i]]
                check(not bad, tag + ': live registers differ: %s' % bad)
    print('etr_dup_tc_ref: %d checks, %d failed; fixtures %d (limit hits %d, slot counter full %d, multi-record %d, a slot %d)' %
          (checks, fails, 2 * n, seen['limit'], seen['slot_full'], seen['multi'], seen['ok']))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
