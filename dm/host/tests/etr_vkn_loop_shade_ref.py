#!/usr/bin/env python3
"""[ETERNAL route B 2.4 28.11] Reference journals of the six surface loops of the shading pass RB_DrawModelSurfaces 0x334cb80, by
running the GAME'S OWN CODE (main.raw, update v983040) in unicorn.

For dm/host/hle_etr_vkn_loop_shade.c (our own loop instead of the engine's). Three lists under [arg+0xc8] (32-byte entries, the record
r0 / r1 at entry+8, a u16 at entry+4), each walked by one of two loop copies chosen by the byte [[arg+8]+0x29] (0: "Q", per-model CPU
occlusion queries through the ring 0x788a888 / 0x788abf0 and 0x3302870; else "N", none):
  L1  entries +0       count +0x80000     Q head 0x334cfa8 / N head 0x334d8c8 -> 0x334ce84
  L2  entries +0x100010 count +0x180010   Q head 0x334d400 / N head 0x334db90 -> 0x334ceb0
  L3  entries +0x80008  count +0x100008   Q head 0x334d860 / N head 0x334de84 -> 0x334cf00 (the chunked list: w8 / w9 = the range)
Each fixture: the memory the loop reads (xorshift streams + overrides), the frame as the function builds it (x29-0x18 arg, sp+0x80 =
ctx+0x6c8, sp+0x88 = ctx+0x110), x25 the context, the head's live registers. The loop runs from its head to the continuation (its exit
block included). Its callees are journalled and skipped: W_Draw_B 0x328b0d0, W_DrawInd 0x328b898 (x0..x7, the four stack slots, a hash
of the 16 bytes at x3), the bind 0x328a7fc, the query end 0x3302870, the NVN cells ResetCounter / SetRenderEnable /
SetRenderEnableConditional. Output (etr_vkn_loop_shade_fix.inc): the memory, the journal (pointers into the fake image as offsets) and
every byte the loop changed in the context, the ring owners, the model table and the ring counter. Any other write, callee or unmapped
read fails the generator.

usage: python etr_vkn_loop_shade_ref.py <main.raw> <out .inc> [fixtures per loop]
"""
import struct, sys, zlib
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_X29

BASE, SIZE = 0x100000000, 0x8400000
M64 = (1 << 64) - 1
DATA = 0x7a00000
LIST = DATA                       # [arg+0xc8]
RING, OWN, TAB = DATA + 0x1a0000, DATA + 0x1b0000, DATA + 0x1c0000
ARG, CTX, L = DATA + 0x390000, DATA + 0x391000, DATA + 0x392000
PTRS, WORDS, FLAGS, E25, GEOT, EPT = DATA + 0x395000, DATA + 0x395400, DATA + 0x395800, DATA + 0x396400, DATA + 0x396800, DATA + 0x397000
E24K, EPI = DATA + 0x397400, DATA + 0x39c000
PROGT, POBJ, FMTT, DBG, CB = DATA + 0x398000, DATA + 0x399000, DATA + 0x39a000, DATA + 0x39b000, DATA + 0x39b100
STK_LO, STK_HI = DATA + 0x3a0000, DATA + 0x3b0000
CTXB = 0x9a0
STUBS, CELL_LO, CELL_HI = DATA + 0x3c0000, 0x76adb58, 0x76b0208
CELLS = {0x76b0000: 'RESET', 0x76b0010: 'REN', 0x76b0018: 'RENC'}
G_PROGT, G_LIM, G_FMT, G_REPB, G_CNT, G_RING, G_DBG = 0x767f608, 0x76724b0, 0x76724a8, 0x76a2978, 0x788a888, 0x788abf0, 0x78d07c0
F_B, F_IND, F_PROG, F_FLUSH, F_DBG = 0x328b0d0, 0x328b898, 0x328a7fc, 0x3302870, 0xcfd8a4
# w: (head, continuation, entries offset, count offset, Q)
LOOP = [(0x334cfa8, 0x334ce84, 0x0, 0x80000, 1), (0x334d400, 0x334ceb0, 0x100010, 0x180010, 1), (0x334d860, 0x334cf00, 0x80008, 0x100008, 1),
        (0x334d8c8, 0x334ce84, 0x0, 0x80000, 0), (0x334db90, 0x334ceb0, 0x100010, 0x180010, 0), (0x334de84, 0x334cf00, 0x80008, 0x100008, 0)]
# [2.4b 28.11] the loader's game patch fwd_direct (dm/host/loader.c gp_fwd_direct, applied in every fast run): the six `bl W_DrawInd` ->
# `bl W_Draw_B` with zero stack slots. Odd fixtures run the patched image (the phone's case), even ones the original.
FWD = [(0x334d388, 0xf9000bff), (0x334d38c, 0xb9000bff), (0x334d390, 0xf90003ff), (0x334d394, 0x97fcf74f), (0x334d7e8, 0xf9000bff), (0x334d7ec, 0xb9000bff),
       (0x334d7f0, 0xf90003ff), (0x334d7f4, 0x97fcf637), (0x334db1c, 0xf9000bff), (0x334db20, 0xb9000bff), (0x334db24, 0xf90003ff), (0x334db28, 0x97fcf56a),
       (0x334ddec, 0xf9000bff), (0x334ddf0, 0xb9000bff), (0x334ddf4, 0xf90003ff), (0x334ddf8, 0x97fcf4b6), (0x334e0e8, 0xf9000bff), (0x334e0ec, 0xb9000bff),
       (0x334e0f0, 0xf90003ff), (0x334e0f4, 0x97fcf3f7), (0x334e5ac, 0xf9000bff), (0x334e5b0, 0xb9000bff), (0x334e5b4, 0xf90003ff), (0x334e5b8, 0x97fcf2c6)]
WN = ['L1Q', 'L2Q', 'L3Q', 'L1N', 'L2N', 'L3N']
KIND = dict(B=1, IND=2, PROG=3, RESET=4, REN=5, RENC=6, FLUSH=7)
NLO, NIDX, NPROG, NFMT, NK = 4, 6, 3, 8, 28
K5 = [0, 1, 2, 3, 4, 5, 9, 31]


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
    """-> (fills [(off, size, seed)], overrides [(off, size, value, isptr)], s, e)"""
    r = Rng(seed)
    ov = []
    def o(off, size, val, isptr=0): ov.append((off, size, val if isptr else val & ((1 << (8 * size)) - 1), isptr))
    fills = [(CTX, CTXB, r.u64() | 1), (E25, 12 * NIDX + 32, r.u64() | 1), (GEOT, 40 * NIDX + 64, r.u64() | 1)]
    v6bc = [-1, -1, 5, 77][r.below(4)]
    o(CTX + 0x6bc, 4, v6bc); o(CTX + 0x6c8, 8, CB, 1)
    o(ARG + 0xc0, 8, L, 1); o(ARG + 0xc8, 8, LIST, 1); o(ARG + 0x118, 8, TAB - 0x201f8, 1); o(ARG + 0x148, 8, r.u64()); o(ARG + 0x150, 8, r.u64())
    o(L + 0, 8, PTRS, 1); o(L + 0xa8, 8, FLAGS, 1); o(L + 0x2528, 8, E25, 1); o(L + 0x2480, 8, GEOT, 1); o(L + 0x24f8, 8, EPT, 1)
    for k in range(4): o(L + 0x2498 + 24 * k, 8, E24K + 0x100 * k, 1)
    for lo in range(NLO):
        o(PTRS + 8 * lo, 8, WORDS + 16 * lo, 1); o(WORDS + 16 * lo, 4, r.u64())
        f = r.u64(); f = f | 1 << 18 if r.below(3) else f & ~(1 << 18); o(FLAGS + 8 * lo, 8, f)
        o(TAB + 8 * lo, 8, r.u64())
    lim = [0, 3, 8][r.below(3)]
    def word(): return r.below(NPROG) << 22 | r.below(min(lim + 2, NFMT)) << 10 | r.below(1024)
    for idx in range(NIDX):
        for k in range(4): o(E24K + 0x100 * k + 12 * idx, 4, word()); o(E24K + 0x100 * k + 12 * idx + 4, 8, r.u64())
        o(EPT + 8 * idx, 8, EPI + 0x200 * idx, 1)
        for k in range(NK): o(EPI + 0x200 * idx + 12 * k, 4, word()); o(EPI + 0x200 * idx + 12 * k + 4, 8, r.u64())
        o(E25 + 12 * idx, 4, [-1, v6bc, 5, 77, r.below(1 << 20)][r.below(5)])
    for p in range(NPROG): o(PROGT + 0x68 * p + 0x60, 8, POBJ + 0x100 * p, 1); o(POBJ + 0x100 * p, 8, r.u64())
    for k in range(NFMT): o(FMTT + 8 * k, 8, r.u64())
    o(G_PROGT, 8, PROGT, 1); o(G_LIM, 4, lim); o(G_FMT, 8, FMTT, 1); o(G_REPB, 8, r.u64()); o(G_DBG, 8, DBG, 1); o(DBG + 8, 4, 0)
    c0 = [0, 7, 4093, 8190, 1 << 33][r.below(5)]
    o(G_CNT, 8, c0); o(G_RING, 8, RING, 1)
    for j in range(20):
        if r.below(3): o(RING + 16 * ((c0 + j) % 4096), 8, OWN + 16 * j, 1); o(OWN + 16 * j, 8, r.u64()); o(OWN + 16 * j + 8, 8, r.u64())
    head, cont, eoff, coff, q = LOOP[w]
    n = [0, 1, 2, 3, 5, 8, 9, 13, 16, -1][r.below(10)]
    o(LIST + coff, 4, n)
    lo = r.below(NLO)
    for j in range(max(n, 0)):
        if r.below(3) == 0: lo = r.below(NLO)   # runs of one model, as the engine sorts them
        idx, sub = r.below(NIDX), r.below(8)
        r0 = lo | idx << 16 | (r.u64() & 0x1fff) << 34 | K5[r.below(len(K5))] << 47 | r.below(256) << 52 | r.below(2) << 60 | sub << 61
        r1 = r.u64(); c = r.below(5)
        if c <= 2: r1 = (r1 & ~(0xffff << 14)) | 0x4000 << 14
        a = LIST + eoff + 32 * j
        o(a, 8, r.u64()); o(a + 8, 8, r0); o(a + 16, 8, r1); o(a + 24, 8, r.u64())
    s, e = 0, 0
    if w in (2, 5):   # the chunk's range, as PARREC / the image's code hand it
        nn = max(n, 0)
        s = min([0, 0, 1, 2, 3, nn][r.below(6)], nn); e = min([nn, nn, s + 1, s + 3, 2, 0][r.below(6)], nn)
        if r.below(6) == 0: s, e = 0, 0
    return fills, ov, s, e


def fill_bytes(size, seed):
    r = Rng(seed); b = bytearray()
    while len(b) < size: b += struct.pack('<Q', r.u64())
    return bytes(b[:size])


TRACK = [(CTX, CTXB), (OWN, 16 * 20), (TAB, 8 * NLO), (G_CNT, 8)]


def run(main, w, seed, fwd=0):
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.mem_map(BASE, SIZE)
    uc.mem_write(BASE, main)
    if fwd:
        for a, v in FWD: uc.mem_write(BASE + a, struct.pack('<I', v))
    fills, ov, s, e = make_fixture(w, seed)
    for off, sz, fs in fills: uc.mem_write(BASE + off, fill_bytes(sz, fs))
    for off, sz, val, isp in ov:
        v = BASE + val if isp else val
        uc.mem_write(BASE + off, (v & ((1 << (8 * sz)) - 1)).to_bytes(sz, 'little'))
    init = [bytes(uc.mem_read(BASE + a, n)) for a, n in TRACK]
    for c in range(CELL_LO, CELL_HI, 8): uc.mem_write(BASE + c, struct.pack('<Q', BASE + STUBS + (c - CELL_LO) // 2))
    for k in range(0, (CELL_HI - CELL_LO) // 2, 4): uc.mem_write(BASE + STUBS + k, struct.pack('<I', 0xd65f03c0))
    jr, bad = [], []
    rd = lambda a, n: bytes(uc.mem_read(a, n))
    u64 = lambda a: struct.unpack('<Q', rd(a, 8))[0]
    X = lambda i: uc.reg_read(UC_ARM64_REG_X0 + i)
    u32 = lambda v: v & 0xffffffff
    def ret(uc_): uc_.reg_write(UC_ARM64_REG_PC, uc_.reg_read(UC_ARM64_REG_LR))
    def pad(t): t = tuple(t); return t + (0,) * (10 - len(t))

    def on_stub(uc_, pc, sz, _):
        cell = CELL_LO + (pc - BASE - STUBS) * 2
        nm = CELLS.get(cell)
        if nm is None: bad.append('unexpected NVN cell main+%#x' % cell); uc_.emu_stop(); return
        x = [X(i) for i in range(3)]
        jr.append((KIND[nm], pad((norm(x[0]), u32(x[1])) + ((x[2],) if nm == 'RENC' else ()))))

    def drawhook(kind):
        def h(uc_, pc, sz, _):
            x = [X(i) for i in range(8)]; sp = uc_.reg_read(UC_ARM64_REG_SP)
            st = [u64(sp + 8 * k) for k in range(4)]
            jr.append((kind, (norm(x[0]), norm(x[1]), norm(x[2]), u32(x[4]) | u32(x[5]) << 32, norm(x[6]), x[7], st[0], u32(st[1]) | u32(st[3]) << 32, st[2], fnv(rd(x[3], 16)))))
            ret(uc_)
        return h

    def on_prog(uc_, pc, sz, _):
        jr.append((KIND['PROG'], pad(norm(X(i)) for i in range(4)))); ret(uc_)

    def on_flush(uc_, pc, sz, _):
        jr.append((KIND['FLUSH'], pad((norm(X(0)), X(1))))); ret(uc_)

    def on_dbg(uc_, pc, sz, _):
        bad.append('the debug print 0xcfd8a4 ran'); uc_.emu_stop()

    def on_write(uc_, acc, addr, sz, val, _):
        o = addr - BASE
        if STK_LO <= o < STK_HI: return
        if not any(a <= o and o + sz <= a + n for a, n in TRACK):
            bad.append('write of %d bytes at main+%#x (pc main+%#x)' % (sz, o, uc_.reg_read(UC_ARM64_REG_PC) - BASE))

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=BASE + STUBS, end=BASE + STUBS + (CELL_HI - CELL_LO) // 2)
    uc.hook_add(UC_HOOK_CODE, drawhook(KIND['B']), begin=BASE + F_B, end=BASE + F_B)
    uc.hook_add(UC_HOOK_CODE, drawhook(KIND['IND']), begin=BASE + F_IND, end=BASE + F_IND)
    uc.hook_add(UC_HOOK_CODE, on_prog, begin=BASE + F_PROG, end=BASE + F_PROG)
    uc.hook_add(UC_HOOK_CODE, on_flush, begin=BASE + F_FLUSH, end=BASE + F_FLUSH)
    uc.hook_add(UC_HOOK_CODE, on_dbg, begin=BASE + F_DBG, end=BASE + F_DBG)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
    head, cont, eoff, coff, q = LOOP[w]
    sp = BASE + STK_HI - 0x8000   # (x29 = sp + 0x40c0, as the prologue leaves it)
    uc.mem_write(sp + 0x80, struct.pack('<Q', BASE + CTX + 0x6c8)); uc.mem_write(sp + 0x88, struct.pack('<Q', BASE + CTX + 0x110))
    uc.mem_write(sp + 0x40c0 - 0x18, struct.pack("<Q", BASE + ARG))   # x29 - 0x18 = arg
    for k in range(0x30, 0x80, 8): uc.mem_write(sp + k, struct.pack('<Q', 0x5151515151515151))   # (the loop's own slots: garbage before)
    uc.reg_write(UC_ARM64_REG_SP, sp); uc.reg_write(UC_ARM64_REG_X29, sp + 0x40c0)
    uc.reg_write(UC_ARM64_REG_X0 + 25, BASE + CTX); uc.reg_write(UC_ARM64_REG_LR, 0); uc.reg_write(UC_ARM64_REG_X0 + 22, 0x100018)   # (w22: set at the function start)
    cnt = struct.unpack('<i', rd(BASE + LIST + coff, 4))[0]
    if w in (2, 5):
        uc.reg_write(UC_ARM64_REG_X0 + 8, s & 0xffffffff); uc.reg_write(UC_ARM64_REG_X0 + 9, e & 0xffffffff)
        uc.reg_write(UC_ARM64_REG_X0 + 10, BASE + LIST + coff); uc.reg_write(UC_ARM64_REG_X0 + 14, BASE + LIST)
    else:
        uc.reg_write(UC_ARM64_REG_X0 + 8, BASE + LIST + coff); uc.reg_write(UC_ARM64_REG_X0 + 11, BASE + LIST); uc.reg_write(UC_ARM64_REG_X0 + 12, cnt & M64)
    for k in (19, 20, 21, 23, 24, 26, 27, 28): uc.reg_write(UC_ARM64_REG_X0 + k, 0x4242424200000000 | k)
    try:
        uc.emu_start(BASE + head, BASE + cont, count=600000)
    except Exception as ex:
        bad.append('%s at pc main+%#x' % (ex, uc.reg_read(UC_ARM64_REG_PC) - BASE))
    if uc.reg_read(UC_ARM64_REG_PC) != BASE + cont: bad.append('did not reach the continuation (pc main+%#x)' % (uc.reg_read(UC_ARM64_REG_PC) - BASE))
    if uc.reg_read(UC_ARM64_REG_SP) != sp: bad.append('sp moved')
    if X(22) & 0xffffffff != 0x100018: bad.append('w22 not 0x100018 at the continuation')
    if u64(sp + 0x80) != BASE + CTX + 0x6c8 or u64(sp + 0x88) != BASE + CTX + 0x110: bad.append('frame slots changed')
    md = []
    for (a, n), b0 in zip(TRACK, init):
        b1 = rd(BASE + a, n)
        md += [(a + k, b1[k]) for k in range(n) if b1[k] != b0[k]]
    if bad: raise SystemExit('%s seed %#x: %s' % (WN[w], seed, '; '.join(bad[:4])))
    return fills, ov, s, e, jr, md


def main():
    raw = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    per = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    fx, OV, JE, MD, FL = [], [], [], [], []
    kinds = {}
    for w in range(6):
        for v in range(per):
            seed = zlib.crc32(('lshd-%s-%d' % (WN[w], v)).encode()) | 1
            fills, ov, s, e, jr, md = run(raw, w, seed, v & 1)
            fx.append((w, seed, s & 0xffffffff, e & 0xffffffff, v & 1, len(FL), len(fills), len(OV), len(ov), len(JE), len(jr), len(MD), len(md)))
            FL += fills; OV += ov; JE += jr; MD += md
            for k, _ in jr: kinds[k] = kinds.get(k, 0) + 1
    L_ = ['// generated by dm/host/tests/etr_vkn_loop_shade_ref.py (unicorn, the game\'s own code of main.raw, update v983040): %d fixtures,' % len(fx),
          '// %d journal entries (kinds %s), %d changed bytes. Do not edit.' % (len(JE), ' '.join('%d:%d' % kv for kv in sorted(kinds.items())), len(MD)),
          'static const ls_ffl k_ffl[] = {'] + ['    ' + ', '.join('{%#x, %d, %#xull}' % f for f in FL[i:i + 3]) + ',' for i in range(0, len(FL), 3)] + ['};',
          'static const ls_fov k_fov[] = {']
    ovs = ['{%#x, %d, %#xull, %d}' % (o, s, v & M64, p) for o, s, v, p in OV]
    L_ += ['    ' + ', '.join(ovs[i:i + 4]) + ',' for i in range(0, len(ovs), 4)] + ['};', 'static const ls_fje k_fje[] = {']
    L_ += ['    {%d, {%s}},' % (k, ', '.join('%#xull' % a for a in e)) for k, e in JE] + ['    {0, {0}}};']
    L_ += ['static const ls_fmd k_fmd[] = {'] + ['    ' + ', '.join('{%#x, %#04x}' % m for m in MD[i:i + 8]) + ',' for i in range(0, len(MD), 8)] + ['    {0, 0}};']
    L_ += ['static const ls_fix k_fix[] = {']
    L_ += ['    {%d, %#xull, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d},' % (f[0], f[1], f[2] - (1 << 32) if f[2] >> 31 else f[2], f[3] - (1 << 32) if f[3] >> 31 else f[3], *f[4:]) for f in fx] + ['};']
    open(out, 'w', newline='\n').write('\n'.join(L_) + '\n')
    print('%d fixtures, %d journal entries %s, %d changed bytes -> %s' % (len(fx), len(JE), sorted(kinds.items()), len(MD), out))


if __name__ == '__main__':
    main()
