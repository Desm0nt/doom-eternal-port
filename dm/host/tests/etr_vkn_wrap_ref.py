#!/usr/bin/env python3
"""[ETERNAL route B 2.1 27.11] Reference journals of the five engine draw wrappers, by running the GAME'S OWN CODE (main.raw) in unicorn.

For dm/host/hle_etr_vkn_wrap.c (the C twins of W_Draw_A 0x328abd4, W_Draw_B 0x328b0d0, W_Draw_C 0x328b4c0, W_DrawInd 0x328b898,
W_DrawInd2 0x328bb84 and their inner W_BindUBOs 0x328ae24 / W_BindVB 0x328a46c). Each fixture: the memory the wrapper reads (the context's
cache, the draw record, the parameters, the geometry array, the program, the pools, the two global objects) filled from a xorshift64
stream, then fields overridden to steer the branches; the wrapper runs from its first instruction to its return with the NVN table cells
pointing at stubs: the command-buffer entries are journalled (kind, arguments, a hash of the bytes they point at), the two getters
(MemoryPoolGetBufferAddress, VertexStreamStateGetStride) answer as our drivers do (pool_t.mem, vs_st.stride), the engine functions the
twins call as engine code (RB_GL_State 0x32899d4, W_VB2 0x328a014) are journalled and skipped. Output: the journal and every byte the
wrapper changed in the context / command-buffer object, as C tables (etr_vkn_wrap_fix.inc) that etr_vkn_wrap_test.c replays against
the twins on the same memory. A write anywhere else (outside the context, the command buffer object and the stack) fails the generator.

usage: python etr_vkn_wrap_ref.py <main.raw> <out .inc>
"""
import struct, sys, zlib
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_PC

BASE, SIZE = 0x100000000, 0x7a00000
M64 = (1 << 64) - 1
# the regions (main offsets) - etr_vkn_wrap_test.c has the same table
R = dict(CTX=(0x7980000, 0xa00), REC=(0x7981000, 0x10), P=(0x7981100, 0x200), PAR=(0x7981400, 0x10), PUSH=(0x7981420, 0x10),
         PROG=(0x7982000, 0x3000), GEO=(0x7986000, 0x400), POOL=(0x7987000, 0x100), O58=(0x7988000, 0x600), O71=(0x7988800, 0x40),
         CB=(0x7989000, 0x40), NP0=(0x7989100, 0x10))
ORDER = ['CTX', 'REC', 'P', 'PAR', 'PUSH', 'PROG', 'GEO', 'POOL', 'O58', 'O71', 'CB', 'NP0']
ST = R['CTX'][0] + 0x110
STUBS, SENT, STK_LO, STK_HI = 0x7990000, 0x7998000, 0x79a0000, 0x79b0000
CELL_LO, CELL_HI = 0x76adb58, 0x76b0208
CELLS = {0x76af1c0: 'GBA', 0x76afcc8: 'STRIDE', 0x76afff0: 'UBU', 0x76afdb8: 'VBS', 0x76afdc8: 'UBOS', 0x76afda8: 'PROG',
         0x76afe60: 'DRAW', 0x76afe88: 'DRAWI'}
KIND = dict(UBU=1, VBS=2, UBOS=3, PROG=4, DRAW=5, DRAWI=6, E_GLSTATE=7, E_VB2=8)
ENGINE = {0x32899d4: 'E_GLSTATE', 0x328a014: 'E_VB2'}
WRAP = dict(A=0x328abd4, B=0x328b0d0, C=0x328b4c0, I=0x328b898, I2=0x328bb84)
WID = dict(A=0, B=1, C=2, I=3, I2=4)
G_O58, G_O71, G_NP0, G_POOLTAB = 0x7658128, 0x7671370, 0x65cc050, 0x78e4518
NPOOL = 8


class Rng:   # xorshift64 (the C test has the same)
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


def make_fixture(w, seed, var):
    """-> (overrides [(off, size, value, isptr)], args [(value, isptr)] * 12)"""
    r = Rng(seed * 0x9E3779B97F4A7C15 + var)
    ov = []
    def o(off, size, val, isptr=0): ov.append((off, size, val & ((1 << (8 * size)) - 1) if not isptr else val, isptr))
    o(G_O58, 8, R['O58'][0], 1); o(G_O71, 8, R['O71'][0], 1); o(G_NP0, 8, R['NP0'][0], 1); o(R['NP0'][0], 4, 0)
    for j in range(NPOOL):
        o(G_POOLTAB + 8 * j, 8, R['POOL'][0] + 32 * j, 1)
        o(R['POOL'][0] + 32 * j + 8, 8, ((j + 1) << 32) | (r.u64() & 0xfff000))
    o(ST + 0x5b8, 8, R['CB'][0], 1)
    o(ST + 0x5a8, 4, -1 if r.below(2) else r.below(0x10000) * 16)
    o(ST + 0x5ac, 4, -1 if r.below(2) else r.below(0x10000) * 16)
    o(ST + 0x268, 4, r.below(7))
    o(ST + 0x6d, 1, r.below(2))
    for k in range(8): o(ST + 0x220 + 8 * k, 4, 4 * (1 + r.below(16)))
    o(R['O58'][0] + 0x504, 2, r.below(NPOOL)); o(R['O71'][0] + 0x3c, 2, r.below(NPOOL))
    o(R['REC'][0] + 4, 4, 0 if r.below(3) == 0 else r.u64()); o(R['REC'][0] + 8, 4, 0 if r.below(3) == 0 else r.u64())
    o(R['P'][0] + 0xa4, 4, r.below(6)); o(R['P'][0] + 0x98, 4, r.below(3)); o(R['P'][0] + 0x9c, 4, r.below(7))
    for i in range(3):
        g = R['GEO'][0] + 0x148 * i
        o(g + 0x84, 2, r.below(NPOOL)); o(g + 0x3c, 2, r.below(NPOOL))
        o(g + 0x114, 4, r.below(2)); o(g + 0x141, 1, r.below(4)); o(g + 0x118, 4, r.below(4) << 8 | r.below(256))
    prog, geo, P, rec, par, push = R['PROG'][0], R['GEO'][0], R['P'][0], R['REC'][0], R['PAR'][0], R['PUSH'][0]
    n = [0, 1, 1, 1, 2, 3, -1][r.below(7)]
    if w in ('A', 'I2'):
        # word == cache word (no RB_GL_State) or not; the bound program the same or not; its id the bound one or not
        word = r.u64()
        if r.below(2): o(ST + 0x18, 8, word)
        if r.below(2): o(ST + 0x20, 8, prog, 1)
        if r.below(2): pid = r.u64(); o(prog + 0x38, 8, pid); o(ST + 0x28, 8, pid)
        if w == 'A':
            a = [(ST, 1), (prog, 1), (geo, 1), (word, 0), (push, 1)]
        else:
            a = [(ST, 1), (prog, 1), (geo, 1), (r.u64() & ~0xff, 0), (r.u64() & 0xffffffff, 0), (r.u64(), 0), (word, 0), (push, 1)]
    else:
        a = [(ST, 1), (rec, 1), (P, 1), (par, 1), (r.u64(), 0), (n & 0xffffffff, 0), (geo, 1), (r.u64(), 0),
             (r.u64() & ~0xff, 0), (r.u64() & 0xffffffff, 0), (r.u64(), 0), (r.u64() & 0xffffffff, 0)]
    a += [(0, 0)] * (12 - len(a))
    return ov, a


def run(main, w, seed, var):
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.mem_map(BASE, SIZE)
    uc.mem_write(BASE, main)
    rng = Rng(seed)
    init = {}
    for nm in ORDER:
        off, sz = R[nm]
        b = bytearray()
        while len(b) < sz: b += struct.pack('<Q', rng.u64())
        uc.mem_write(BASE + off, bytes(b[:sz]))
    ov, args = make_fixture(w, seed, var)
    for off, sz, val, isp in ov:
        v = BASE + val if isp else val
        uc.mem_write(BASE + off, (v & ((1 << (8 * sz)) - 1)).to_bytes(sz, 'little'))
    for nm in ('CTX', 'CB'):
        off, sz = R[nm]; init[nm] = bytes(uc.mem_read(BASE + off, sz))
    # cells -> stubs (ret); sentinel
    for c in range(CELL_LO, CELL_HI, 8):
        uc.mem_write(BASE + c, struct.pack('<Q', BASE + STUBS + (c - CELL_LO) // 2))
    for k in range(0, (CELL_HI - CELL_LO) // 2, 4): uc.mem_write(BASE + STUBS + k, struct.pack('<I', 0xd65f03c0))
    uc.mem_write(BASE + SENT, struct.pack('<I', 0xd65f03c0))
    jr, bad = [], []
    rd = lambda a, n: bytes(uc.mem_read(a, n))
    u64 = lambda a: struct.unpack('<Q', rd(a, 8))[0]
    X = lambda i: uc.reg_read(UC_ARM64_REG_X0 + i)

    def on_stub(uc_, pc, sz, _):
        cell = CELL_LO + (pc - BASE - STUBS) * 2
        nm = CELLS.get(cell)
        if nm is None: bad.append('unexpected NVN cell main+%#x' % cell); uc_.emu_stop(); return
        x = [X(i) for i in range(6)]
        if nm == 'GBA': uc_.reg_write(UC_ARM64_REG_X0, u64(x[0] + 8)); return
        if nm == 'STRIDE': uc_.reg_write(UC_ARM64_REG_X0, struct.unpack('<I', rd(x[0], 4))[0]); return
        i32 = lambda v: v & 0xffffffff
        if nm == 'UBU': e = (x[0], x[1], x[2], x[3], x[4], 0); h = fnv(rd(x[5], x[4])) if x[4] <= 256 else 0
        elif nm == 'VBS': n = i32(x[2]); e = (x[0], i32(x[1]), n, 0, 0, 0); h = fnv(rd(x[3], 16 * n)) if n < 64 else 0
        elif nm == 'UBOS': n = i32(x[3]); e = (x[0], i32(x[1]), i32(x[2]), n, 0, 0); h = fnv(rd(x[4], 16 * n)) if n < 64 else 0
        elif nm == 'PROG': e = (x[0], x[1], i32(x[2]), 0, 0, 0); h = 0
        elif nm == 'DRAW': e = (x[0], i32(x[1]), i32(x[2]), i32(x[3]), x[4], 0); h = 0
        else: e = (x[0], i32(x[1]), i32(x[2]), x[3], x[4], 0); h = 0
        jr.append((KIND[nm], tuple(norm(v) for v in e), h))

    def on_engine(uc_, pc, sz, _):
        nm = ENGINE[pc - BASE]
        x = [X(i) for i in range(3)]
        e = (x[0], x[1], x[2], 0, 0, 0) if nm == 'E_GLSTATE' else (x[0], x[1], x[2] & 0xffffffff, 0, 0, 0)
        jr.append((KIND[nm], tuple(norm(v) for v in e), 0))
        uc_.reg_write(UC_ARM64_REG_PC, uc_.reg_read(UC_ARM64_REG_LR))

    def on_write(uc_, acc, addr, sz, val, _):
        o = addr - BASE
        ok = any(R[nm][0] <= o and o + sz <= R[nm][0] + R[nm][1] for nm in ('CTX', 'CB')) or STK_LO <= o < STK_HI
        if not ok: bad.append('write of %d bytes at main+%#x (pc main+%#x)' % (sz, o, uc_.reg_read(UC_ARM64_REG_PC) - BASE))

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=BASE + STUBS, end=BASE + STUBS + (CELL_HI - CELL_LO) // 2)
    for a in ENGINE: uc.hook_add(UC_HOOK_CODE, on_engine, begin=BASE + a, end=BASE + a)
    uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
    sp = BASE + STK_HI - 0x1000
    for i, (v, isp) in enumerate(args[:8]): uc.reg_write(UC_ARM64_REG_X0 + i, (BASE + v if isp else v) & M64)
    for i, (v, isp) in enumerate(args[8:]): uc.mem_write(sp + 8 * i, struct.pack('<Q', (BASE + v if isp else v) & M64))
    uc.reg_write(UC_ARM64_REG_SP, sp); uc.reg_write(UC_ARM64_REG_LR, BASE + SENT)
    uc.emu_start(BASE + WRAP[w], BASE + SENT, count=200000)
    if uc.reg_read(UC_ARM64_REG_PC) != BASE + SENT: bad.append('did not return (pc main+%#x)' % (uc.reg_read(UC_ARM64_REG_PC) - BASE))
    if uc.reg_read(UC_ARM64_REG_SP) != sp: bad.append('sp not restored')
    md, rel = [], []
    for nm in ('CTX', 'CB'):
        off, sz = R[nm]; fin = bytearray(rd(BASE + off, sz))
        ch = [k for k in range(sz) if fin[k] != init[nm][k]]
        for q in sorted({k & ~7 for k in ch}):   # a pointer into the image written: its 8 bytes as an offset (the test adds its base)
            v = struct.unpack_from('<Q', fin, q)[0]
            if BASE <= v < BASE + SIZE: struct.pack_into('<Q', fin, q, v - BASE); rel.append(off + q); ch = sorted(set(ch) | set(range(q, q + 8)))
        md += [(off + k, fin[k]) for k in ch]
    if bad: raise SystemExit('%s seed %d var %d: %s' % (w, seed, var, '; '.join(bad[:4])))
    return ov, args, jr, md, rel


def main():
    raw = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]
    per = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    fx, OV, JE, MD, REL = [], [], [], [], []
    kinds = {}
    for w in WRAP:
        for v in range(per):
            seed = zlib.crc32(('%s-%d' % (w, v)).encode()) | 1
            ov, args, jr, md, rel = run(raw, w, seed, v)
            fx.append((WID[w], seed, len(OV), len(ov), args, len(JE), len(jr), len(MD), len(md), len(REL), len(rel)))
            REL += rel
            OV += ov; JE += jr; MD += [(o + (len(fx) - 1 << 32), b) for o, b in md]
            for k, _, _ in jr: kinds[k] = kinds.get(k, 0) + 1
    L = ['// generated by dm/host/tests/etr_vkn_wrap_ref.py (unicorn, the game\'s own code of main.raw, update v983040): %d fixtures,' % len(fx),
         '// %d journal entries (kinds %s), %d changed bytes. Do not edit.' % (len(JE), ' '.join('%d:%d' % kv for kv in sorted(kinds.items())), len(MD)),
         'static const wr_fov k_fov[] = {']
    ovs = ['{%#x, %d, %#xull, %d}' % (o, s, v & M64, p) for o, s, v, p in OV]
    L += ['    ' + ', '.join(ovs[i:i + 4]) + ',' for i in range(0, len(ovs), 4)] + ['};', 'static const wr_fje k_fje[] = {']
    L += ['    {%d, {%s}, %#xull},' % (k, ', '.join('%#xull' % a for a in e), h) for k, e, h in JE] + ['};']
    # the changed bytes as runs: {offset, length, position in k_fmb}
    runs, pool, fr = [], [], {}
    for o, b in MD:   # (o carries the fixture number above bit 32: a run never spans two fixtures)
        if runs and runs[-1][0] + runs[-1][1] == o: runs[-1][1] += 1
        else: runs.append([o, 1, len(pool)]); fr.setdefault(o >> 32, [len(runs) - 1, 0])
        fr[o >> 32][1] = len(runs) - fr[o >> 32][0]
        pool.append(b)
    rs = ['{%#x, %d, %d}' % (o & 0xffffffff, n, q) for o, n, q in runs]
    L += ['static const wr_fmd k_fmd[] = {'] + ['    ' + ', '.join(rs[i:i + 6]) + ',' for i in range(0, len(rs), 6)] + ['};']
    L += ['static const uint8_t k_fmb[] = {'] + ['    ' + ','.join('%#04x' % b for b in pool[i:i + 24]) + ',' for i in range(0, len(pool), 24)] + ['};']
    L += ['static const uint32_t k_frel[] = {'] + ['    ' + ', '.join('%#x' % r for r in REL[i:i + 8]) + ',' for i in range(0, len(REL), 8)] + ['    0};']
    L += ['static const wr_fix k_fix[] = {']
    for fi, (wid, seed, o0, on, args, j0, jn, m0, mn, r0, rn) in enumerate(fx):
        m0, mn = fr.get(fi, [0, 0])
        L.append('    {%d, %#xull, %d, %d, {%s}, %#x, %d, %d, %d, %d, %d, %d},' % (wid, seed, o0, on, ', '.join('%#xull' % (v & M64) for v, _ in args),
                                                                   sum(1 << i for i, (_, p) in enumerate(args) if p), j0, jn, m0, mn, r0, rn))
    L.append('};')
    open(out, 'w', newline='\n').write('\n'.join(L) + '\n')
    print('%d fixtures, %d journal entries %s, %d changed bytes -> %s' % (len(fx), len(JE), sorted(kinds.items()), len(MD), out))


if __name__ == '__main__':
    main()
