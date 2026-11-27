#!/usr/bin/env python3
"""[ETERNAL route B 2.3 27.11] Reference journals of the three surface loops of the pre-pass RB_Draw_3313f20, by running the GAME'S OWN
CODE (main.raw, update v983040) in unicorn.

For dm/host/hle_etr_vkn_loop_pre.c (our own loop instead of the engine's). The function 0x3313f20 has three copies of one loop body:
  A  0x3314834 .. exit 0x331455c   list +0x280030 (count +0x300028), the range of chunk i: [n i, n (i + 1)) clamped (PARREC splits it)
  B  0x3314b6c .. exit 0x3314454   list +0x200028 (count +0x280020), the whole list, chunk 0 only
  C  0x3314e8c .. exit 0x331467c   list +0x300038 (count +0x380030), the whole list, chunk 0 only
Each fixture: the memory the loop reads (random parts as xorshift64 streams, the rest as overrides) (the job / arg / context, the surface records, the engine tables at arg+0x18: +0 word pointers,
+0xa8 flags, +0x24b0 the 12-byte draw entries, +0x2528 the view-slot entries, +0x2480 the geometry table; the program table 0x767f608,
the vertex-format table 0x76724a8 / its size 0x76724b0, the counter base 0x76a2978, the flags word [0x7882728]+8) generated from a
xorshift64 stream; the loop runs from its entry to its exit with a frame as the function builds it (sp+0x30 job, sp+0x48 arg, x29 =
sp+0xb0, x22 the context, w27 the chunk index, w25 = 12). Its callees are journalled and skipped: W_Draw_C 0x328b4c0 (x0..x7, the four
stack slots, a hash of the 16 bytes at x3), the program / vertex-state bind 0x328a7fc (x0..x3), the NVN cells ResetCounter 0x76b0000 /
ReportCounter 0x76afff8. Output (etr_vkn_loop_pre_fix.inc): the memory as overrides, the journal (pointers into the fake image as
offsets) and every context byte the loop changed. A write outside the context and the stack, another callee, or a read of unmapped
memory fails the generator.

usage: python etr_vkn_loop_pre_ref.py <main.raw> <out .inc> [fixtures per loop]
"""
import struct, sys, zlib
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_X29

BASE, SIZE = 0x100000000, 0x8400000
M64 = (1 << 64) - 1
DATA = 0x7a00000
LIST = DATA
ARG, JOB, CTX, L = DATA + 0x390000, DATA + 0x390200, DATA + 0x391000, DATA + 0x392000
PTRS, WORDS, FLAGS, E24, E25, GEOT = DATA + 0x395000, DATA + 0x395400, DATA + 0x395800, DATA + 0x396000, DATA + 0x396400, DATA + 0x396800
PROGT, POBJ, FMTT, FWOBJ, CB = DATA + 0x398000, DATA + 0x399000, DATA + 0x39a000, DATA + 0x39b000, DATA + 0x39b100
STK_LO, STK_HI = DATA + 0x3a0000, DATA + 0x3b0000
CTXB = 0x9a0
STUBS, CELL_LO, CELL_HI = DATA + 0x3c0000, 0x76adb58, 0x76b0208
CELLS = {0x76b0000: 'RESET', 0x76afff8: 'REPORT'}
G_FW, G_PROGT, G_LIM, G_FMT, G_REPB = 0x7882728, 0x767f608, 0x76724b0, 0x76724a8, 0x76a2978
F_DRAWC, F_PROG = 0x328b4c0, 0x328a7fc
LOOP = dict(A=(0x3314834, 0x331455c, 0x280030, 0x300028), B=(0x3314b6c, 0x3314454, 0x200028, 0x280020), C=(0x3314e8c, 0x331467c, 0x300038, 0x380030))
WID = dict(A=0, B=1, C=2)
KIND = dict(DRAWC=1, PROG=2, RESET=3, REPORT=4)
NLO, NIDX, NPROG, NFMT = 4, 6, 3, 8


class Rng:   # xorshift64
    def __init__(self, s): self.s = s & M64 or 1
    def u64(self):
        s = self.s; s ^= (s << 13) & M64; s ^= s >> 7; s ^= (s << 17) & M64; self.s = s; return s
    def below(self, n): return self.u64() % n


def fnv(b):
    h = 0xcbf29ce484222325
    for x in b: h = ((h ^ x) * 0x100000001b3) & M64
    return h


def norm(v):
    return 0xF000000000000000 | (v - BASE) if BASE <= v < BASE + SIZE else v


def make_fixture(w, seed):
    """-> (fills [(off, size, seed)], overrides [(off, size, value, isptr)], chunk index)"""
    r = Rng(seed)
    ov = []
    def o(off, size, val, isptr=0): ov.append((off, size, val if isptr else val & ((1 << (8 * size)) - 1), isptr))
    fills = [(CTX, CTXB, r.u64() | 1), (E25, 12 * NIDX + 32, r.u64() | 1), (GEOT, 40 * NIDX + 64, r.u64() | 1)]   # xorshift64 streams (the C test has the same)
    v6bc = [-1, -1, 5, 77][r.below(4)]
    o(CTX + 0x6bc, 4, v6bc); o(CTX + 0x6c8, 8, CB, 1)
    o(ARG + 0x18, 8, L, 1); o(ARG + 0x68, 8, LIST, 1); o(ARG + 0x8, 8, r.u64()); o(JOB + 0x10, 4, 0)
    o(L + 0, 8, PTRS, 1); o(L + 0xa8, 8, FLAGS, 1); o(L + 0x24b0, 8, E24, 1); o(L + 0x2528, 8, E25, 1); o(L + 0x2480, 8, GEOT, 1)
    for lo in range(NLO):
        o(PTRS + 8 * lo, 8, WORDS + 16 * lo, 1); o(WORDS + 16 * lo, 4, r.u64())
        f = r.u64(); f = f | 1 << 18 if r.below(3) else f & ~(1 << 18); o(FLAGS + 8 * lo, 8, f)
    lim = [0, 3, 8][r.below(3)]
    for idx in range(NIDX):
        p = r.below(NPROG); kk = r.below(min(lim + 2, NFMT))
        o(E24 + 12 * idx, 4, p << 22 | kk << 10 | r.below(1024)); o(E24 + 12 * idx + 4, 4, r.u64()); o(E24 + 12 * idx + 8, 4, r.u64())
        o(E25 + 12 * idx, 4, [-1, v6bc, 5, 77, r.below(1 << 20)][r.below(5)])
    for p in range(NPROG): o(PROGT + 0x68 * p + 0x60, 8, POBJ + 0x100 * p, 1); o(POBJ + 0x100 * p, 8, r.u64())
    for k in range(NFMT): o(FMTT + 8 * k, 8, r.u64())
    o(G_FW, 8, FWOBJ, 1); o(FWOBJ + 8, 4, r.u64()); o(G_PROGT, 8, PROGT, 1); o(G_LIM, 4, lim); o(G_FMT, 8, FMTT, 1); o(G_REPB, 8, r.u64())
    entry, exit_, roff, coff = LOOP[w]
    n = [0, 1, 2, 3, 5, 8, 9, 13, 16, -1][r.below(10)]
    i = 1 if w == 'A' and r.below(8) == 0 else 0
    o(LIST + coff, 4, n)
    for j in range(max(n, 0)):
        lo, idx, sub = r.below(NLO), r.below(NIDX), r.below(8)
        r0 = lo | idx << 16 | (r.u64() & 0x3ffff) << 34 | r.below(256) << 52 | r.below(2) << 60 | sub << 61
        r1 = r.u64(); c = r.below(6)
        if c == 0: r1 = (r1 & ~(0xffff << 14)) | 0x4000 << 14
        elif c <= 2: r1 &= ~(0x3fff << 14)
        o(LIST + roff + 32 * j, 8, r0); o(LIST + roff + 32 * j + 8, 8, r1)
        o(LIST + roff + 32 * j + 16, 8, r.u64()); o(LIST + roff + 32 * j + 24, 8, r.u64())
    return fills, ov, i


def fill_bytes(size, seed):
    r = Rng(seed); b = bytearray()
    while len(b) < size: b += struct.pack('<Q', r.u64())
    return bytes(b[:size])


def run(main, w, seed):
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.mem_map(BASE, SIZE)
    uc.mem_write(BASE, main)
    fills, ov, chunk = make_fixture(w, seed)
    for off, sz, fs in fills: uc.mem_write(BASE + off, fill_bytes(sz, fs))
    for off, sz, val, isp in ov:
        v = BASE + val if isp else val
        uc.mem_write(BASE + off, (v & ((1 << (8 * sz)) - 1)).to_bytes(sz, 'little'))
    init = bytes(uc.mem_read(BASE + CTX, CTXB))
    for c in range(CELL_LO, CELL_HI, 8): uc.mem_write(BASE + c, struct.pack('<Q', BASE + STUBS + (c - CELL_LO) // 2))
    for k in range(0, (CELL_HI - CELL_LO) // 2, 4): uc.mem_write(BASE + STUBS + k, struct.pack('<I', 0xd65f03c0))
    jr, bad = [], []
    rd = lambda a, n: bytes(uc.mem_read(a, n))
    u64 = lambda a: struct.unpack('<Q', rd(a, 8))[0]
    X = lambda i: uc.reg_read(UC_ARM64_REG_X0 + i)
    u32 = lambda v: v & 0xffffffff

    def ret(uc_): uc_.reg_write(UC_ARM64_REG_PC, uc_.reg_read(UC_ARM64_REG_LR))

    def on_stub(uc_, pc, sz, _):
        cell = CELL_LO + (pc - BASE - STUBS) * 2
        nm = CELLS.get(cell)
        if nm is None: bad.append('unexpected NVN cell main+%#x' % cell); uc_.emu_stop(); return
        x = [X(i) for i in range(3)]
        e = (norm(x[0]), u32(x[1])) if nm == 'RESET' else (norm(x[0]), u32(x[1]), norm(x[2]))
        jr.append((KIND[nm], e + (0,) * (10 - len(e))))

    def on_drawc(uc_, pc, sz, _):
        x = [X(i) for i in range(8)]; sp = uc_.reg_read(UC_ARM64_REG_SP)
        s = [u64(sp + 8 * k) for k in range(4)]
        e = (x[0], x[1], x[2], u32(x[4]) | u32(x[5]) << 32, x[6], x[7], s[0], s[2], u32(s[1]) | u32(s[3]) << 32)
        jr.append((KIND['DRAWC'], tuple(v if k in (3, 8) else norm(v) for k, v in enumerate(e)) + (fnv(rd(x[3], 16)),)))   # (packed n / slot words: values)
        ret(uc_)

    def on_prog(uc_, pc, sz, _):
        x = [X(i) for i in range(4)]
        jr.append((KIND['PROG'], tuple(norm(v) for v in x) + (0,) * 6))
        ret(uc_)

    def on_write(uc_, acc, addr, sz, val, _):
        o = addr - BASE
        if not (CTX <= o and o + sz <= CTX + CTXB) and not (STK_LO <= o < STK_HI):
            bad.append('write of %d bytes at main+%#x (pc main+%#x)' % (sz, o, uc_.reg_read(UC_ARM64_REG_PC) - BASE))

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=BASE + STUBS, end=BASE + STUBS + (CELL_HI - CELL_LO) // 2)
    uc.hook_add(UC_HOOK_CODE, on_drawc, begin=BASE + F_DRAWC, end=BASE + F_DRAWC)
    uc.hook_add(UC_HOOK_CODE, on_prog, begin=BASE + F_PROG, end=BASE + F_PROG)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
    entry, exit_, roff, coff = LOOP[w]
    sp = BASE + STK_HI - 0x2000
    uc.mem_write(sp + 0x30, struct.pack('<Q', BASE + JOB)); uc.mem_write(sp + 0x48, struct.pack('<Q', BASE + ARG))
    uc.mem_write(sp + 0xb0 - 0x18, struct.pack('<Q', BASE + CTX + 0x110))   # x29-0x18 = st, as the setup stores it (x19 = ctx+0x110; loop B reads it)
    uc.reg_write(UC_ARM64_REG_SP, sp); uc.reg_write(UC_ARM64_REG_X29, sp + 0xb0)
    uc.reg_write(UC_ARM64_REG_X0 + 22, BASE + CTX); uc.reg_write(UC_ARM64_REG_X0 + 27, chunk); uc.reg_write(UC_ARM64_REG_X0 + 25, 12)
    uc.reg_write(UC_ARM64_REG_X0 + 19, BASE + ARG); uc.reg_write(UC_ARM64_REG_LR, 0)
    try:
        uc.emu_start(BASE + entry, BASE + exit_, count=400000)
    except Exception as ex:
        bad.append('%s at pc main+%#x' % (ex, uc.reg_read(UC_ARM64_REG_PC) - BASE))
    if uc.reg_read(UC_ARM64_REG_PC) != BASE + exit_: bad.append('did not reach the exit (pc main+%#x)' % (uc.reg_read(UC_ARM64_REG_PC) - BASE))
    if uc.reg_read(UC_ARM64_REG_SP) != sp: bad.append('sp moved')
    fin = rd(BASE + CTX, CTXB)
    md = [(CTX + k, fin[k]) for k in range(CTXB) if fin[k] != init[k]]
    if bad: raise SystemExit('%s seed %#x: %s' % (w, seed, '; '.join(bad[:4])))
    return fills, ov, chunk, jr, md


def main():
    raw = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    per = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    fx, OV, JE, MD, FL = [], [], [], [], []
    kinds = {}
    for w in LOOP:
        for v in range(per):
            seed = zlib.crc32(('lpre-%s-%d' % (w, v)).encode()) | 1
            fills, ov, chunk, jr, md = run(raw, w, seed)
            fx.append((WID[w], seed, chunk, len(FL), len(fills), len(OV), len(ov), len(JE), len(jr), len(MD), len(md)))
            FL += fills; OV += ov; JE += jr; MD += md
            for k, _ in jr: kinds[k] = kinds.get(k, 0) + 1
    L_ = ['// generated by dm/host/tests/etr_vkn_loop_pre_ref.py (unicorn, the game\'s own code of main.raw, update v983040): %d fixtures,' % len(fx),
          '// %d journal entries (kinds %s), %d changed context bytes. Do not edit.' % (len(JE), ' '.join('%d:%d' % kv for kv in sorted(kinds.items())), len(MD)),
          'static const lp_ffl k_ffl[] = {'] + ['    ' + ', '.join('{%#x, %d, %#xull}' % f for f in FL[i:i + 3]) + ',' for i in range(0, len(FL), 3)] + ['};',
          'static const lp_fov k_fov[] = {']
    ovs = ['{%#x, %d, %#xull, %d}' % (o, s, v & M64, p) for o, s, v, p in OV]
    L_ += ['    ' + ', '.join(ovs[i:i + 4]) + ',' for i in range(0, len(ovs), 4)] + ['};', 'static const lp_fje k_fje[] = {']
    L_ += ['    {%d, {%s}},' % (k, ', '.join('%#xull' % a for a in e)) for k, e in JE] + ['    {0, {0}}};']
    L_ += ['static const lp_fmd k_fmd[] = {'] + ['    ' + ', '.join('{%#x, %#04x}' % m for m in MD[i:i + 8]) + ',' for i in range(0, len(MD), 8)] + ['    {0, 0}};']
    L_ += ['static const lp_fix k_fix[] = {']
    L_ += ['    {%d, %#xull, %d, %d, %d, %d, %d, %d, %d, %d, %d},' % f for f in fx] + ['};']
    open(out, 'w', newline='\n').write('\n'.join(L_) + '\n')
    print('%d fixtures, %d journal entries %s, %d changed context bytes -> %s' % (len(fx), len(JE), sorted(kinds.items()), len(MD), out))


if __name__ == '__main__':
    main()
