# [ETERNAL 6.3, 3.12] DM_NATIVE_TIME: the rewritten counter-read gate block + entry.S dm_tick_fast, run in an arm64 emulator (unicorn)
# from the built libdm.so (no arm64 machine in WSL; the phone is not touched).
# Usage: python ntime_fast_emu.py <libdm.so>
# For every destination register x0..x28, the fast path and the slow path, two counter frequencies (19.2 MHz: multiplier 2^32; 13 MHz):
#   - a site_gate block exactly as patch_nso.py emits it for Android (stp / mrs tpidr / ldur / adrp / ldr / add / ldr / ldr x29 / blr /
#     ldp / b back), rewritten the way hle_ntime.c dm_ntime_patch_gates does it, after the same word-shape check;
#   - fast: xN = (CNTVCT x mul >> 32) - offset; every other x register, sp, NZCV, FPSR, q0..q31 unchanged; returns after the mrs;
#   - slow (bit 63): arrives at dm_gate with lr = the block's return point, x29 = the guest's x29, every x register (x0..x28 incl. xN) the
#     guest's, sp = the guest's sp - 16 with the guest's x29 / x30 stored there (what dm_gate expects from the old block).
import struct, sys
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_INSN, UC_HOOK_CODE, UC_PROT_ALL
from unicorn.arm64_const import *

so = sys.argv[1]
f = open(so, 'rb'); elf = ELFFile(f)
sym = {s.name: s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols()} if elf.get_section_by_name('.symtab') else {}
if not sym: sym = {s.name: s['st_value'] for s in elf.get_section_by_name('.dynsym').iter_symbols()}
FAST, GATE, STATE = sym['dm_tick_fast'], sym['dm_gate'], sym['dm_tick_state']
text = elf.get_section_by_name('.text')
TXT_VA, TXT = text['sh_addr'], text.data()

def W(x): return struct.pack('<I', x & 0xFFFFFFFF)
# encoders = patch_nso.py
def STP_PRE(t, t2, n, off): return 0xA9800000 | (((off // 8) & 0x7F) << 15) | (t2 << 10) | (n << 5) | t
def LDP_POST(t, t2, n, off): return 0xA8C00000 | (((off // 8) & 0x7F) << 15) | (t2 << 10) | (n << 5) | t
def LDRX(t, n, imm12=0): return 0xF9400000 | (imm12 << 10) | (n << 5) | t
def LDUR(t, n, off): return 0xF8400000 | ((off & 0x1FF) << 12) | (n << 5) | t
def ADDR(d, n, m): return 0x8B000000 | (m << 16) | (n << 5) | d
def BLR(n): return 0xD63F0000 | (n << 5)
def ADRP(d, pc, target):
    off = ((target & ~0xFFF) - (pc & ~0xFFF)) >> 12
    return 0x90000000 | ((off & 3) << 29) | (((off >> 2) & 0x7FFFF) << 5) | d
def B(frm, to):
    assert -(1 << 27) <= to - frm < (1 << 27)
    return 0x14000000 | (((to - frm) >> 2) & 0x3FFFFFF)

KEYPAGE = 0x7000_0000; BLOCK = 0x5100_0000; SITE = 0x5000_0000; STACK = 0x4000_0000; TLS = 0x3000_0000
def block_words(site):
    w = [STP_PRE(29, 30, 31, -16), 0xD53BD040 | 30, LDUR(30, 30, -8)]   # mrs x30, tpidr_el0; ldur x30, [x30, #-8]
    w.append(ADRP(29, BLOCK + 4 * len(w), KEYPAGE)); w.append(LDRX(29, 29, 3)); w.append(ADDR(30, 30, 29)); w.append(LDRX(30, 30)); w.append(LDRX(29, 31))
    w.append(BLR(30)); ret = BLOCK + 4 * len(w); w.append(LDP_POST(29, 30, 31, 16)); w.append(B(BLOCK + 4 * len(w), site + 4))
    return w, ret
def patch(words, ret_idx, to):   # = hle_ntime.c dm_ntime_patch_gates
    r = lambda k: words[ret_idx + k]
    assert r(-1) == 0xD63F03C0 and r(-2) == 0xF94003FD and r(-3) == 0xF94003DE and r(-4) == 0x8B1D03DE and (r(-5) & 0xFFC003FF) == 0xF94003BD \
        and (r(-6) & 0x9F00001F) == 0x9000001D and r(0) == 0xA8C17BFD, 'block shape'
    words[ret_idx - 6] = 0xD2800000 | (to & 0xFFFF) << 5 | 30
    words[ret_idx - 5] = 0xF2A00000 | ((to >> 16) & 0xFFFF) << 5 | 30
    words[ret_idx - 4] = 0xF2C00000 | ((to >> 32) & 0xFFFF) << 5 | 30
    words[ret_idx - 3] = 0xF2E00000 | ((to >> 48) & 0xFFFF) << 5 | 30

fails = 0; runs = 0
def run(n, slow, frq, cnt, off, change=None):
    global fails, runs
    runs += 1
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    base = TXT_VA & ~0xFFFF; uc.mem_map(base, ((TXT_VA + len(TXT) - base) + 0xFFFF) & ~0xFFFF, UC_PROT_ALL); uc.mem_write(TXT_VA, TXT)
    sp_ = STATE & ~0xFFF; uc.mem_map(sp_, 0x1000, UC_PROT_ALL)
    mul = ((19200000 << 32) + frq // 2) // frq
    uc.mem_write(STATE, struct.pack('<QQ', (1 << 63) if slow else off, mul))
    for a in (KEYPAGE, BLOCK, SITE, STACK, TLS): uc.mem_map(a, 0x10000, UC_PROT_ALL)
    words, ret = block_words(SITE); ri = (ret - BLOCK) // 4
    patch(words, ri, FAST + 128 * n)
    uc.mem_write(BLOCK, b''.join(W(x) for x in words))
    uc.mem_write(SITE, W(B(SITE, BLOCK)) + W(0xD4200000))   # b block; brk #0 (the instruction after the original mrs)
    uc.mem_write(KEYPAGE + 3 * 8, struct.pack('<Q', 0x10))
    regs = {k: 0x1111_0000_0000 + 0x101 * k for k in range(31)}
    for k in range(29): uc.reg_write(UC_ARM64_REG_X0 + k, regs[k])
    uc.reg_write(UC_ARM64_REG_X29, regs[29]); uc.reg_write(UC_ARM64_REG_X30, regs[30])
    SP0 = STACK + 0x8000; uc.reg_write(UC_ARM64_REG_SP, SP0)
    uc.reg_write(UC_ARM64_REG_NZCV, 0x60000000)
    for q in range(32): uc.reg_write(UC_ARM64_REG_Q0 + q, (0x5A5A << 64) | (q * 0x1234567))
    uc.reg_write(UC_ARM64_REG_TPIDR_EL0, TLS + 0x100)
    def mrs(uc_, reg, cp, ud):   # CNTVCT_EL0 = op0 3 op1 3 CRn 14 CRm 0 op2 2
        if (cp.crn, cp.crm, cp.op0, cp.op1, cp.op2) == (14, 0, 3, 3, 2): state['mrs'] += 1; uc_.reg_write(reg, cnt); return 1
        return 0
    state = {'mrs': 0}
    uc.hook_add(UC_HOOK_INSN, mrs, None, 1, 0, UC_ARM64_INS_MRS)
    RELOAD = FAST + 128 * n + 24   # the state re-read after the counter (stp, adrp, add, ldar, tbnz, mrs, ldr)
    def at_gate(uc_, addr, size, ud):
        if addr == RELOAD and change is not None and not state.get('changed'):   # a freeze / thaw between the counter and the re-read
            state['changed'] = 1; uc_.mem_write(STATE, struct.pack('<Q', (1 << 63) if change == 'slow' else change))
        if addr == GATE: state['gate'] = {k: uc_.reg_read(UC_ARM64_REG_X0 + k) for k in range(29)} | {29: uc_.reg_read(UC_ARM64_REG_X29), 30: uc_.reg_read(UC_ARM64_REG_X30), 'sp': uc_.reg_read(UC_ARM64_REG_SP)}; uc_.emu_stop()
        if addr == SITE + 4: uc_.emu_stop()
    uc.hook_add(UC_HOOK_CODE, at_gate)
    uc.emu_start(SITE, 0, count=200)
    bad = []
    if change is not None and not state.get('changed'): bad.append('the re-read was not reached')
    if slow or change == 'slow':
        g = state.get('gate')
        if not g: bad.append('did not reach dm_gate')
        else:
            if g[30] != ret: bad.append(f'lr {g[30]:#x} != return point {ret:#x}')
            for k in range(30):
                if g[k] != regs[k] and not (change == 'slow' and k == n): bad.append(f'x{k} {g[k]:#x} != {regs[k]:#x}')   # xN: the mrs result, dead
            if g['sp'] != SP0 - 16: bad.append(f"sp {g['sp']:#x}")
            if struct.unpack('<QQ', uc.mem_read(SP0 - 16, 16)) != (regs[29], regs[30]): bad.append('saved x29 / x30')
    else:
        pc = uc.reg_read(UC_ARM64_REG_PC)
        if pc != SITE + 4: bad.append(f'pc {pc:#x}')
        want = ((cnt * mul) >> 32) - (change if change is not None else off) & (2**64 - 1)
        if state['mrs'] != (2 if change is not None else 1): bad.append(f"{state['mrs']} counter reads")
        for k in range(29):
            v = uc.reg_read(UC_ARM64_REG_X0 + k)
            if k == n and v != want: bad.append(f'x{n} = {v:#x}, want {want:#x}')
            if k != n and v != regs[k]: bad.append(f'x{k} clobbered')
        for k, r in ((29, UC_ARM64_REG_X29), (30, UC_ARM64_REG_X30)):
            if uc.reg_read(r) != regs[k]: bad.append(f'x{k} clobbered')
        if uc.reg_read(UC_ARM64_REG_SP) != SP0: bad.append('sp')
        if uc.reg_read(UC_ARM64_REG_NZCV) != 0x60000000: bad.append('nzcv')
        for q in range(32):
            if uc.reg_read(UC_ARM64_REG_Q0 + q) != (0x5A5A << 64) | (q * 0x1234567): bad.append(f'q{q}')
    if bad: fails += 1; print(f'FAIL x{n} slow={slow} frq={frq}: ' + '; '.join(bad[:6]))

for frq, cnt, off in ((19200000, 0x0000_1234_5678_9ABC, 0x1000), (13000000, 0x0000_0FED_CBA9_8765, 0x77777), (19200000, 1 << 55, 0)):
    for n in range(29):
        for slow in (0, 1): run(n, slow, frq, cnt, off)
        run(n, 0, frq, cnt, off, change=off + 0x5000)   # thawed with a new offset in between: retried with the new one
        run(n, 0, frq, cnt, off, change='slow')         # frozen in between: retried, goes to the gate
# dm_tick_bench(3, dm_tick_fast): three reads through x0's routine as a block makes them, returns to the caller with x19 / x20 / x29 / sp kept
def bench():
    global fails, runs
    runs += 1
    BENCH = sym['dm_tick_bench']
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    base = TXT_VA & ~0xFFFF; uc.mem_map(base, ((TXT_VA + len(TXT) - base) + 0xFFFF) & ~0xFFFF, UC_PROT_ALL); uc.mem_write(TXT_VA, TXT)
    uc.mem_map(STATE & ~0xFFF, 0x1000, UC_PROT_ALL); uc.mem_write(STATE, struct.pack('<QQ', 7, 1 << 32))
    uc.mem_map(STACK, 0x10000, UC_PROT_ALL); uc.mem_map(SITE, 0x10000, UC_PROT_ALL); uc.mem_write(SITE, W(0xD4200000))
    uc.reg_write(UC_ARM64_REG_SP, STACK + 0x8000); uc.reg_write(UC_ARM64_REG_X0, 3); uc.reg_write(UC_ARM64_REG_X1, FAST)
    uc.reg_write(UC_ARM64_REG_X19, 0x1919); uc.reg_write(UC_ARM64_REG_X20, 0x2020); uc.reg_write(UC_ARM64_REG_X29, 0x2929); uc.reg_write(UC_ARM64_REG_X30, SITE)
    reads = []
    def mrs(uc_, reg, cp, ud):
        if (cp.crn, cp.crm, cp.op0, cp.op1, cp.op2) == (14, 0, 3, 3, 2): reads.append(1); uc_.reg_write(reg, 100 + len(reads)); return 1
        return 0
    uc.hook_add(UC_HOOK_INSN, mrs, None, 1, 0, UC_ARM64_INS_MRS)
    uc.emu_start(BENCH, SITE, count=400)
    ok = uc.reg_read(UC_ARM64_REG_PC) == SITE and len(reads) == 3 and uc.reg_read(UC_ARM64_REG_X0) == 103 - 7 and uc.reg_read(UC_ARM64_REG_X19) == 0x1919         and uc.reg_read(UC_ARM64_REG_X20) == 0x2020 and uc.reg_read(UC_ARM64_REG_X29) == 0x2929 and uc.reg_read(UC_ARM64_REG_SP) == STACK + 0x8000
    if not ok: fails += 1; print('FAIL dm_tick_bench', hex(uc.reg_read(UC_ARM64_REG_PC)), len(reads), uc.reg_read(UC_ARM64_REG_X0))
bench()
print(f'ntime_fast_emu: {runs - fails} of {runs} passed (dm_tick_fast {FAST:#x}, dm_gate {GATE:#x}, dm_tick_state {STATE:#x})')
sys.exit(1 if fails else 0)
