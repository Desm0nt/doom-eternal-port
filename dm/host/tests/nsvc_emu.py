# [ETERNAL 6.2, 3.12] DM_NATIVE_SVC: the SDK's own svc wrappers and gate blocks (work/patched/sdk.patched.bin, as the loader maps them),
# rewritten the way hle_nsvc.c dm_nsvc_patch_gates does it, run in an arm64 emulator (unicorn) against the built libdm.so: the gate path
# (the unrewritten block -> entry.S dm_gate -> gate_dispatch) and the direct path (the rewritten block -> entry.S dm_svcd_* -> dm_svc_direct)
# with the same handler model hooked in place of gate_dispatch / dm_svc_direct. No arm64 machine in WSL; the phone is not touched.
# Usage: python nsvc_emu.py <libdm.so> <sdk.patched.bin> <sdk.gates.tsv>
# For every SVC of the default set (and the profiler copies, which must be refused):
#   - the shape: 9 "svc; ret" wrappers and WaitSynchronization's "str x0; svc; ldr x2; str w1; add sp; ret"; the profiler's svc
#     intercept copies (other shape) are refused;
#   - both paths, called as a function from a caller with every register set: the handler sees the same x0..x8 and x19..x28 both ways,
#     regs[30] = the caller's return address on the direct path (the gate's block return point on the gate path);
#   - after the return to the caller: x0 (and x1..x7 for "svc; ret", *out for the out-value wrapper) equal both ways; x19..x29, sp,
#     d8..d15 the caller's (AAPCS); pc = the caller's return address.
import struct, sys
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_PROT_ALL
from unicorn.arm64_const import *

so, img_path, gates_path = sys.argv[1], sys.argv[2], sys.argv[3]
f = open(so, 'rb'); elf = ELFFile(f)
symsec = elf.get_section_by_name('.symtab') or elf.get_section_by_name('.dynsym')
sym = {s.name: s['st_value'] for s in symsec.iter_symbols()}
PLAIN_T, OUT32_T, DIRECT, GATE, DISPATCH = sym['dm_svcd_plain'], sym['dm_svcd_out32'], sym['dm_svc_direct'], sym['dm_gate'], sym['gate_dispatch']
text = elf.get_section_by_name('.text'); TXT_VA, TXT = text['sh_addr'], text.data()
IMG0 = open(img_path, 'rb').read()
rows = []
for line in open(gates_path):
    p = line.split('\t')
    if len(p) >= 4 and p[1] == 'svc': rows.append((int(p[0], 16), int(p[2]), int(p[3], 16)))   # ret, num, orig

def W(x): return struct.pack('<I', x & 0xFFFFFFFF)
def rd(img, off): return struct.unpack_from('<I', img, off)[0]
def B(frm, to): return 0x14000000 | (((to - frm) >> 2) & 0x3FFFFFF)
# = hle_nsvc.c dm_nsvc_shape / dm_nsvc_words / dm_nsvc_branch
RET, STP_FP, MRS_TP, LDUR_M8, ADD_KEY, LDR_GATE, LDR_FP, BLR, LDP_FP = 0xD65F03C0, 0xA9BF7BFD, 0xD53BD05E, 0xF85F83DE, 0x8B1D03DE, 0xF94003DE, 0xF94003FD, 0xD63F03C0, 0xA8C17BFD
STR_X0, LDR_X2, STR_W1, ADD_SP = 0xF81F0FE0, 0xF94003E2, 0xB9000041, 0x910043FF
def shape(img, s, r):
    R = lambda k: rd(img, r + 4 * k); S = lambda k: rd(img, s + 4 * k)
    if not (R(-9) == STP_FP and R(-8) == MRS_TP and R(-7) == LDUR_M8 and (R(-6) & 0x9F00001F) == 0x9000001D and (R(-5) & 0xFFC003FF) == 0xF94003BD
            and R(-4) == ADD_KEY and R(-3) == LDR_GATE and R(-2) == LDR_FP and R(-1) == BLR and R(0) == LDP_FP and R(1) == B(r + 4, s + 4)): return -1
    if S(0) != B(s, r - 36): return -2
    if S(-1) == RET and S(1) == RET: return 1
    if S(-2) == RET and S(-1) == STR_X0 and S(1) == LDR_X2 and S(2) == STR_W1 and S(3) == ADD_SP and S(4) == RET: return 2
    return -3
def words(to): return [0xD2800000 | (to & 0xFFFF) << 5 | 16, 0xF2A00000 | ((to >> 16) & 0xFFFF) << 5 | 16, 0xF2C00000 | ((to >> 32) & 0xFFFF) << 5 | 16,
                       0xF2E00000 | ((to >> 48) & 0xFFFF) << 5 | 16, 0xD61F0200]

IMG = 0x4000_0000; STACK = 0x7000_0000; TLS = 0x7100_0000; SENT = 0x7200_0000; OUT = 0x7300_0000; SLOTS = 0x7400_0000
DEFAULT = {0x0B, 0x11, 0x12, 0x17, 0x18, 0x1A, 0x1B, 0x27, 0x2C, 0x2D}
fails = 0; runs = 0
def fail(msg):
    global fails; fails += 1; print('FAIL ' + msg)

def model(num, regs, seen):   # the handler stand-in: records what it saw, writes x0..x7
    seen.append(list(regs))
    v = (num * 0x9E3779B1 + regs[0] * 3 + regs[1] * 5 + regs[2] * 7 + regs[3] * 11 + regs[8] * 13) & 0xFFFFFFFF
    regs[0] = v; regs[1] = v ^ 0xABCD1234
    for k in range(2, 8): regs[k] = (v * (k + 1)) & 0xFFFF_FFFF_FFFF
    return regs[0]

def run(num, ret, orig, direct, kind):
    global runs
    runs += 1
    img = bytearray(IMG0)
    s, r = orig, ret
    if direct:
        to = (PLAIN_T if kind == 1 else OUT32_T) + 8 * num
        for i, w in enumerate(words(to)): struct.pack_into('<I', img, r - 36 + 4 * i, w)
        if kind == 2: struct.pack_into('<I', img, s - 4, B(s - 4, r - 36))
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    base = TXT_VA & ~0xFFFF; uc.mem_map(base, ((TXT_VA + len(TXT) - base) + 0xFFFF) & ~0xFFFF, UC_PROT_ALL); uc.mem_write(TXT_VA, TXT)
    uc.mem_map(IMG, (len(img) + 0xFFFF) & ~0xFFFF, UC_PROT_ALL); uc.mem_write(IMG, bytes(img))
    for a in (STACK, TLS, SENT, OUT, SLOTS): uc.mem_map(a, 0x10000, UC_PROT_ALL)
    uc.mem_write(SENT, W(0xD4200000))   # brk #0 at the caller's return address
    # the gate block's slot: [tpidr_el0 - 8] + [module key page + off] -> dm_gate (as loader.c / thread.c set them)
    blk = r - 36; adrp = rd(IMG0, blk + 12); ldr = rd(IMG0, blk + 16)
    immlo, immhi = (adrp >> 29) & 3, (adrp >> 5) & 0x7FFFF; pg = ((immhi << 2 | immlo) << 12); pg = pg - (1 << 33) if pg & (1 << 32) else pg
    key = ((blk + 12) & ~0xFFF) + pg + ((ldr >> 10) & 0xFFF) * 8
    uc.mem_write(IMG + key, struct.pack('<Q', 0x40)); uc.mem_write(TLS + 0x100 - 8, struct.pack('<Q', SLOTS)); uc.mem_write(SLOTS + 0x40, struct.pack('<Q', GATE))
    uc.reg_write(UC_ARM64_REG_TPIDR_EL0, TLS + 0x100)
    regs0 = {k: 0x1111_0000_0000 + 0x1001 * k + num for k in range(31)}
    if kind == 2: regs0[0] = OUT + 0x80   # the out pointer
    for k in range(29): uc.reg_write(UC_ARM64_REG_X0 + k, regs0[k])
    uc.reg_write(UC_ARM64_REG_X29, regs0[29]); uc.reg_write(UC_ARM64_REG_X30, SENT)
    SP0 = STACK + 0x8000; uc.reg_write(UC_ARM64_REG_SP, SP0)
    for q in range(32): uc.reg_write(UC_ARM64_REG_Q0 + q, (0x5A5A << 64) | (q * 0x1234567 + 1))
    uc.mem_write(OUT + 0x80, struct.pack('<Q', 0xEEEE_EEEE_EEEE_EEEE))
    seen = []; called = []
    def hook(uc_, addr, size, ud):
        if addr in (DIRECT, DISPATCH):
            n = uc_.reg_read(UC_ARM64_REG_W0) if addr == DIRECT else None
            rp = uc_.reg_read(UC_ARM64_REG_X1)
            if addr == DISPATCH:
                rr = uc_.reg_read(UC_ARM64_REG_X0); n = {rt + IMG: nm for rt, nm, _ in rows}.get(rr, -1); called.append(('gate', rr))
            else: called.append(('direct', n))
            rg = list(struct.unpack('<32Q', uc_.mem_read(rp, 256)))
            v = model(n, rg, seen)
            uc_.mem_write(rp, struct.pack('<32Q', *rg)); uc_.reg_write(UC_ARM64_REG_X0, v)
            uc_.reg_write(UC_ARM64_REG_PC, uc_.reg_read(UC_ARM64_REG_X30))
    uc.hook_add(UC_HOOK_CODE, hook)
    entry = IMG + (s if kind == 1 else s - 4)
    try: uc.emu_start(entry, SENT, count=600)
    except Exception as e: fail(f'svc {num:#x} {"direct" if direct else "gate"}: emulation stopped: {e} at pc {uc.reg_read(UC_ARM64_REG_PC):#x}'); return None
    st = {'pc': uc.reg_read(UC_ARM64_REG_PC), 'sp': uc.reg_read(UC_ARM64_REG_SP), 'x': [uc.reg_read(UC_ARM64_REG_X0 + k) for k in range(29)] + [uc.reg_read(UC_ARM64_REG_X29)],
          'q': [uc.reg_read(UC_ARM64_REG_Q0 + q) for q in range(32)], 'out': struct.unpack('<Q', uc.mem_read(OUT + 0x80, 8))[0], 'seen': seen, 'called': called}
    path = 'direct' if direct else 'gate'
    if st['pc'] != SENT: fail(f'svc {num:#x} {path}: pc {st["pc"]:#x}, want the caller {SENT:#x}')
    if st['sp'] != SP0: fail(f'svc {num:#x} {path}: sp {st["sp"]:#x}')
    for k in range(19, 30):
        if st['x'][k] != regs0[k]: fail(f'svc {num:#x} {path}: x{k} {st["x"][k]:#x} != {regs0[k]:#x}')
    for q in range(8, 16):
        if st['q'][q] & (2**64 - 1) != ((q * 0x1234567 + 1)): fail(f'svc {num:#x} {path}: d{q} clobbered')
    if len(seen) != 1 or called[0][0] != path: fail(f'svc {num:#x} {path}: handler calls {called}'); return st
    h = seen[0]
    for k in list(range(9)) + list(range(19, 29)):
        if h[k] != regs0[k]: fail(f'svc {num:#x} {path}: the handler saw regs[{k}] {h[k]:#x}, want {regs0[k]:#x}')
    if direct and (h[30] != SENT or h[29] != regs0[29] or called[0][1] != num): fail(f'svc {num:#x} direct: regs[30] {h[30]:#x} (want the caller {SENT:#x}), regs[29] {h[29]:#x}, number {called[0][1]}')
    if not direct and h[30] != IMG + ret: fail(f'svc {num:#x} gate: regs[30] {h[30]:#x} != the block return point')
    return st

nd = {0x0B: 1, 0x11: 1, 0x12: 1, 0x17: 1, 0x18: 2, 0x1A: 1, 0x1B: 1, 0x27: 1, 0x2C: 1, 0x2D: 1}
shapes = {}
for ret, num, orig in rows:
    k = shape(IMG0, orig, ret)
    if num in DEFAULT and orig >= 0x396000:
        shapes[num] = k
        if k != nd[num]: fail(f'svc {num:#x} at sdk+{orig:#x}: shape {k}, want {nd[num]}')
    if orig < 0x396000 and k > 0: fail(f'svc {num:#x} at sdk+{orig:#x} (the profiler intercept copy): shape {k}, want refused')
if sorted(shapes) != sorted(DEFAULT): fail(f'default set rows found {sorted(shapes)}')
for ret, num, orig in rows:
    if num not in DEFAULT or orig < 0x396000: continue
    k = shapes[num]; g = run(num, ret, orig, 0, k); d = run(num, ret, orig, 1, k)
    if not g or not d: continue
    if k == 1 and g['x'][:8] != d['x'][:8]: fail(f'svc {num:#x}: x0..x7 differ: gate {[hex(x) for x in g["x"][:8]]} direct {[hex(x) for x in d["x"][:8]]}')
    if k == 2 and (g['x'][0] != d['x'][0] or g['out'] != d['out'] or d['out'] >> 32 != 0xEEEEEEEE): fail(f'svc {num:#x}: x0 {g["x"][0]:#x}/{d["x"][0]:#x}, *out {g["out"]:#x}/{d["out"]:#x}')
# a changed word anywhere in the shapes refuses the row
for ret, num, orig in rows:
    if num != 0x18 or orig < 0x396000: continue
    for off in (orig - 8, orig - 4, orig + 4, orig + 8, orig + 12, orig + 16, ret - 36, ret - 24, ret, ret + 4):
        runs += 1; img = bytearray(IMG0); struct.pack_into("<I", img, off, rd(img, off) ^ 1)
        if shape(img, orig, ret) > 0: fail(f'svc 0x18: a changed word at +{off:#x} still passes the shape check')
print(f'nsvc_emu: {runs - fails} of {runs} passed (dm_svcd_plain {PLAIN_T:#x}, dm_svcd_out32 {OUT32_T:#x}, dm_svc_direct {DIRECT:#x}, dm_gate {GATE:#x}; '
      f'shapes: {", ".join(f"{n:#x}:{"out32" if k == 2 else "plain"}" for n, k in sorted(shapes.items()))})')
sys.exit(1 if fails else 0)
