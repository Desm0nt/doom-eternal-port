#!/usr/bin/env python3
"""[ETERNAL route B 3.3 29.11] Reference of what the two stream decoders WRITE and what they hand TexFlushOnly, by running the GAME'S OWN CODE
(main.raw, update v983040) in unicorn.

For dm/host/hle_etr_vkn_tex.c flushonly_fill (DM_VK_NATIVE_FLUSHRANGE): the decoders 0x33ab0c0 (decompressing) and 0x33abbf0 (memcpy chunks)
take the destination from slot +8 of the streamed image's vtable (the game's own 0x33c9b9c: `ldr x0, [x0, #0x40]`, run here), write the
stream there over one or more calls, and when it is complete call slot +0x10 (TexFlushOnly) with a request on their stack. Each fixture: the
image, the vtable (slot +8 = main+0x33c9b9c, slot +0x10 = a stub that captures x0 and the 0x30 request bytes), the job and the input from a
xorshift64 stream; the decoder runs from its first instruction to its return, repeatedly until it reports done ([x0] = 1). The two callees
are stubs: 0x34a2500 (the decompressor: x2 = the destination, x3 = the output count so far, x5 = the room; it writes a chunk at x2 + x3 and
answers {produced, consumed} at x1) and 0x356c450 (memcpy: done for real). Every byte the decoders (and the stubs on their behalf) write is
recorded. Output (etr_vkn_frange_fix.inc, C tables for etr_vkn_texfill_test.c run_ref): per fixture the destination, the written span, the
request {+0 pointer, +8 argument, +0x18 u32 bytes} and whether x0 of TexFlushOnly was the image. A write outside the destination, the
job, the status word and the stack fails the generator.

usage: python etr_vkn_frange_ref.py <main.raw> <out .inc> [fixtures per decoder]
"""
import struct, sys
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm64_const import (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X5, UC_ARM64_REG_SP,
                                 UC_ARM64_REG_LR, UC_ARM64_REG_PC)

BASE = 0x100000000
M64 = (1 << 64) - 1
D1, D2 = 0x33ab0c0, 0x33abbf0
SLOT8, DECOMP, MEMCPY = 0x33c9b9c, 0x34a2500, 0x356c450
WORK = 0x20000000          # fixture memory (outside main)
IMG, VT, OBJ, JOB, INP, ST, ARG = WORK, WORK + 0x1000, WORK + 0x2000, WORK + 0x3000, WORK + 0x4000, WORK + 0x5000, WORK + 0x6000
STUB_FLUSH, SENT = WORK + 0x7000, WORK + 0x7100
SRC = WORK + 0x10000       # memcpy sources
DEST = WORK + 0x100000     # the destination ("physical pages")
DEST_N = 0x100000
STK_LO, STK_HI = WORK + 0x300000, WORK + 0x310000


class Rng:   # xorshift64
    def __init__(self, s): self.s = s & M64 or 1
    def u64(self):
        s = self.s; s ^= (s << 13) & M64; s ^= s >> 7; s ^= (s << 17) & M64; self.s = s; return s
    def below(self, n): return self.u64() % n


def run(raw, dec, seed):
    r = Rng(seed * 0x9E3779B97F4A7C15 + dec)
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    size = (len(raw) + 0xffff) & ~0xffff
    uc.mem_map(BASE, size); uc.mem_write(BASE, raw)
    uc.mem_map(WORK, 0x400000)
    q = lambda a, v: uc.mem_write(a, struct.pack('<Q', v & M64))
    w32 = lambda a, v: uc.mem_write(a, struct.pack('<I', v & 0xffffffff))
    rq = lambda a: struct.unpack('<Q', bytes(uc.mem_read(a, 8)))[0]
    doff = r.below(0x40000) & ~0xf if r.below(2) else 0
    total = 16 + r.below(0x60000)
    arg = r.u64()
    q(IMG + 0x40, DEST + doff)                    # [img+0x40]: the destination slot +8 returns
    q(VT + 8, BASE + SLOT8); q(VT + 0x10, STUB_FLUSH)
    q(OBJ, VT); w32(OBJ + 0xc, total)             # x23: [x23] = the vtable; D1: [x23+0xc] = the output room
    q(ARG, IMG); q(ARG + 8, OBJ); q(ARG + 0x10, JOB)
    uc.mem_write(STUB_FLUSH, struct.pack('<I', 0xd65f03c0))   # ret (the hook below captures first)
    chunks = []
    if dec == D1:
        q(JOB + 0, 0x1234); q(JOB + 8, 0); q(JOB + 0x10, arg); q(JOB + 0x18, 1 << 20); q(JOB + 0x20, total); q(JOB + 0x28, 0); q(JOB + 0x30, 0)
        q(INP, SRC); q(INP + 8, 0x777); q(INP + 0x10, 0x55)
    else:
        q(JOB + 0, 0); q(JOB + 8, arg); q(JOB + 0x10, total); q(JOB + 0x18, 0)
        left = total
        while left:   # the chunks, then grouped into calls of 1-3 chunks
            n = min(left, 1 + r.below(max(1, total // 2)))
            chunks.append(n); left -= n
    writes = []       # (lo, hi) the decoders / stubs wrote in DEST
    cap = {}

    def on_write(u, access, a, n, v, ud):
        if DEST <= a < DEST + DEST_N: writes.append((a, a + n))
        elif not (JOB <= a < JOB + 0x100 or ST <= a < ST + 0x100 or STK_LO <= a < STK_HI or INP <= a < INP + 0x100):
            raise RuntimeError('write outside the fixture at %#x+%d' % (a, n))

    def on_code(u, a, n, ud):
        if a == BASE + DECOMP:   # x2 dest, x3 the output so far, x5 room, x1 -> {produced, consumed}
            x1, x2, x3, x5 = (u.reg_read(k) for k in (UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X5))
            k = min(x5 & M64, 1 + r.below(max(1, total // 2)))
            u.mem_write(x2 + x3, bytes((x3 + i) * 7 & 0xff for i in range(k))); writes.append((x2 + x3, x2 + x3 + k))
            q(x1, k); q(x1 + 8, 3 * k + 1)
            u.reg_write(UC_ARM64_REG_X0, 1); u.reg_write(UC_ARM64_REG_PC, u.reg_read(UC_ARM64_REG_LR))
        elif a == BASE + MEMCPY:
            x0, x1, x2 = (u.reg_read(k) for k in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2))
            u.mem_write(x0, bytes(u.mem_read(x1, x2))); writes.append((x0, x0 + x2))
            u.reg_write(UC_ARM64_REG_PC, u.reg_read(UC_ARM64_REG_LR))
        elif a == STUB_FLUSH:
            cap['x0'] = u.reg_read(UC_ARM64_REG_X0); cap['req'] = bytes(u.mem_read(u.reg_read(UC_ARM64_REG_X1), 0x30))
    uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
    uc.hook_add(UC_HOOK_CODE, on_code, begin=BASE + DECOMP, end=BASE + DECOMP)
    uc.hook_add(UC_HOOK_CODE, on_code, begin=BASE + MEMCPY, end=BASE + MEMCPY)
    uc.hook_add(UC_HOOK_CODE, on_code, begin=STUB_FLUSH, end=STUB_FLUSH)
    uc.mem_write(SENT, struct.pack('<I', 0xd65f03c0))
    calls, ci = 0, 0
    for _ in range(64):
        if dec == D2:
            g = chunks[ci:ci + 1 + r.below(3)]; ci += len(g)
            for j, n in enumerate(g):
                src = SRC + j * 0x80000 // 4
                uc.mem_write(src, bytes((j * 31 + i) & 0xff for i in range(n)))
                q(INP + 0x20 + 8 * j, src); q(INP + 0x60 + 8 * j, n)
            q(INP, INP + 0x20); q(INP + 8, INP + 0x60); q(INP + 0x10, len(g))
        w32(ST, 0xdead); q(ST + 8, 0)
        uc.reg_write(UC_ARM64_REG_X0, ST); uc.reg_write(UC_ARM64_REG_X1, ARG); uc.reg_write(UC_ARM64_REG_X2, INP)
        uc.reg_write(UC_ARM64_REG_SP, STK_HI - 0x100); uc.reg_write(UC_ARM64_REG_LR, SENT)
        uc.emu_start(BASE + dec, SENT, count=2000000)
        calls += 1
        st = struct.unpack('<I', bytes(uc.mem_read(ST, 4)))[0]
        if st == 1: break
        if st != 0: raise RuntimeError('decoder %#x status %d' % (dec, st))
    else:
        raise RuntimeError('decoder %#x never completed' % dec)
    if 'req' not in cap: raise RuntimeError('TexFlushOnly not called')
    lo = min(a for a, b in writes); hi = max(b for a, b in writes)
    cov = sorted(writes); at = lo   # the writes cover [lo, hi) without a hole
    for a, b in cov:
        if a > at: raise RuntimeError('hole in the written span at %#x' % at)
        at = max(at, b)
    req = cap['req']
    ptr, rarg = struct.unpack_from('<QQ', req, 0); nbytes = struct.unpack_from('<I', req, 0x18)[0]
    return dict(dec=dec, doff=doff, total=total, lo=lo - DEST, hi=hi - DEST, ptr=ptr - DEST, arg=rarg, bytes=nbytes,
                x0img=int(cap['x0'] == IMG), calls=calls, req=req)


def main():
    raw = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]; nf = int(sys.argv[3]) if len(sys.argv) > 3 else 12
    if struct.unpack_from('<I', raw, SLOT8)[0] != 0xf9402000: sys.exit('main+%#x is not `ldr x0, [x0, #0x40]`: not this build' % SLOT8)
    fx = [run(raw, d, s) for d in (D1, D2) for s in range(1, nf + 1)]
    L = ['// generated by dm/host/tests/etr_vkn_frange_ref.py (unicorn, the game\'s own code of main.raw, update v983040): %d fixtures,' % len(fx),
         '// the stream decoders 0x33ab0c0 / 0x33abbf0 to their TexFlushOnly; offsets from the destination base. Do not edit.',
         'typedef struct { uint32_t dec, doff, total, lo, hi, ptr, bytes, x0img, calls; uint64_t arg; uint8_t req[0x30]; } frange_fix;',
         'static const frange_fix k_frange_fix[] = {']
    for f in fx:
        L.append('    {%#x, %#x, %#x, %#x, %#x, %#x, %#x, %d, %d, %#xull, {%s}},' % (f['dec'], f['doff'], f['total'], f['lo'], f['hi'], f['ptr'] & 0xffffffff, f['bytes'],
                 f['x0img'], f['calls'], f['arg'], ', '.join('%#x' % b for b in f['req'])))
    L.append('};')
    open(out, 'w', newline='\n').write('\n'.join(L) + '\n')
    for f in fx:
        ok = f['lo'] == f['doff'] and f['hi'] == f['doff'] + f['total'] and f['ptr'] == f['doff'] and f['bytes'] == f['total'] and f['x0img']
        print('%s %#x seed: dest+%#x total %#x calls %d -> written [%#x, %#x), request ptr +%#x bytes %#x x0=img %d' % ('OK ' if ok else 'BAD', f['dec'], f['doff'], f['total'],
              f['calls'], f['lo'], f['hi'], f['ptr'], f['bytes'], f['x0img']))
    print('%d fixtures -> %s' % (len(fx), out))


if __name__ == '__main__':
    main()
