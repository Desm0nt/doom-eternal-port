#!/usr/bin/env python3
"""[relmods 3.12, port-common lse-select / KB APP-04] Eternal's own hand-made trampolines on a CPU WITHOUT LSE (unicorn, Cortex-A53 model:
ARMv8.0, ldadd / stadd raise an exception there). The ARMv8.0 forms are read from the sources, so the test runs what the phone writes:
  - hle_svc.c job slot code80[] (the empty-slot poll, the sleep count, SleepThread, the late job taken out and run)
  - hle_svc.c dm_ring_take(lse = 0) + the ring entry address the job / queue trace hooks compute after it
  - hle_etr_jobs2.c prio hit count (lse = 0) and hle_etr_dup.c =2 limit count (lse = 0): the words the C host tests check, run here
and, as a control, the LSE forms (code[], dm_ring_take(1)) must FAULT on the A53 model (else the model would prove nothing).
usage: python etr_lse_tramp_test.py <tree root (holds dm/)>        exit 0 = all passed
"""
import re, struct, sys
from unicorn import Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn.arm64_const import *

def c_words(expr_list, env):
    out = []
    for e in expr_list:
        e = re.sub(r'//[^\n]*', '', e).strip()
        if not e: continue
        e = re.sub(r'\b(0x[0-9A-Fa-f]+|\d+)[uU]\b', r'\1', e).replace('(uint32_t)', '')
        out.append(eval(e, {}, dict(env)) & 0xffffffff)
    return out

def array(src, name):
    m = re.search(r'(?:const )?uint32_t ' + name + r'\[\] = \{(.*?)\n    \};', src, re.S)
    if not m: raise SystemExit(f'FAIL: no {name}[] in hle_svc.c')
    body = re.sub(r'//[^\n]*', '', m.group(1))
    return [x for x in body.split(',') if x.strip()]

def ring_take(src, lse):
    m = re.search(r'static int dm_ring_take\(uint32_t \*c, int lse\) \{(.*?)\n\}', src, re.S)
    if not m: raise SystemExit('FAIL: no dm_ring_take in hle_svc.c')
    body = m.group(1)
    part = body[:body.index('return 2;')] if lse else body[body.index('return 2;'):]
    return [int(x, 16) for _, x in sorted((int(i), w) for i, w in re.findall(r'c\[(\d)\] = (0x[0-9A-Fa-f]+)u', part))]

CODE, DATA, STACK = 0x10000000, 0x20000000, 0x30000000
fails = []
def check(ok, what):
    print(('ok   ' if ok else 'FAIL ') + what)
    if not ok: fails.append(what)

def a53():
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM); uc.ctl_set_cpu_model(UC_CPU_ARM64_A53)
    for base in (CODE, DATA, STACK): uc.mem_map(base, 0x100000)
    uc.reg_write(UC_ARM64_REG_SP, STACK + 0x80000)
    return uc

def run_slot(words, tramp, sleep_thread, skips):
    """The job-slot trampoline: x8 = 0 (the slot was empty after the event), the job is posted during the first SleepThread."""
    uc = a53(); slot = DATA + 0x1000; job = CODE + 0x8000
    uc.mem_write(tramp, b''.join(struct.pack('<I', w) for w in words))
    # SleepThread: post the job late (slot = {job, arg}), clobber x9 / x10 as a call may, return
    st = [0x580000c9, 0x580000ea, 0xa9062a69, 0xd2800009, 0xd280000a, 0xd65f03c0]
    # ldr x9, =job (+0x18); ldr x10, =arg (+0x20); stp x9, x10, [x19, #0x60]; mov x9, #0; mov x10, #0; ret   (NDK clang's words)
    uc.mem_write(sleep_thread, b''.join(struct.pack('<I', w) for w in st) + struct.pack('<QQ', job, 0x1234))
    uc.mem_write(job, struct.pack('<I', 0xd65f03c0))   # the job: ret (we stop before it runs)
    uc.reg_write(UC_ARM64_REG_X19, slot); uc.reg_write(UC_ARM64_REG_X8, 0); uc.reg_write(UC_ARM64_REG_X30, CODE + 0x9000)
    uc.mem_write(slot + 0x60, b'\0' * 16); uc.mem_write(skips, struct.pack('<Q', 41))
    try:
        uc.emu_start(tramp, job, count=20_000_000)
    except UcError as e:
        return f'fault {e} at {uc.reg_read(UC_ARM64_REG_PC):#x}'
    pc = uc.reg_read(UC_ARM64_REG_PC)
    n = struct.unpack('<Q', uc.mem_read(skips, 8))[0]; s = struct.unpack('<QQ', uc.mem_read(slot + 0x60, 16))
    return pc, n, s, uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_SP)

def main():
    root = sys.argv[1] if len(sys.argv) > 1 else '.'
    svc = open(f'{root}/dm/host/hle_svc.c', encoding='utf-8').read().replace('\r\n', '\n')
    jobs2 = open(f'{root}/dm/host/hle_etr_jobs2.c', encoding='utf-8').read().replace('\r\n', '\n')
    dup = open(f'{root}/dm/host/hle_etr_dup.c', encoding='utf-8').read().replace('\r\n', '\n')
    tramp, sleep_thread, skips = CODE + 0x100, CODE + 0x4000, DATA + 0x2000
    env = {'tramp': tramp, 'sleep_thread': sleep_thread, 'skips_addr': skips}
    w80 = c_words(array(svc, 'code80'), env); w = c_words(array(svc, 'code'), env)
    check(len(w80) == 24 and len(w) == 22, f'job slot: code80 {len(w80)} words (24), code {len(w)} (22)')
    check(not any((x & 0x3f208c00) == 0x38200000 for x in w80[:22]), 'job slot code80: no LSE ld<op> / st<op> word')
    r = run_slot(w80, tramp, sleep_thread, skips)
    sp0 = STACK + 0x80000
    check(isinstance(r, tuple) and r[0] == CODE + 0x8000 and r[1] == 42 and r[2] == (0, 0) and r[3] == 0x1234 and r[4] == sp0,
          f'job slot code80 on A53: polled, counted the sleep (41 -> 42), took the late job out of the slot, branched to it, sp balanced: {r}')
    r = run_slot(w, tramp, sleep_thread, skips)
    check(isinstance(r, str) and 'fault' in r, f'control: the LSE job slot code (ldadd) faults on A53: {r}')
    # the ring take + the entry address (job / queue trace): x16 = &idx, idx = 0x3ffff (wraps), entry = ring + 64 + (old & 0x3ffff) * 64
    for lse in (0, 1):
        t = ring_take(svc, lse)
        check(len(t) == (2 if lse else 4), f'dm_ring_take({lse}): {len(t)} words')
        words = t + [0x92404631, 0x91010210, 0x8B111A10, 0xF9000200]   # and x17, #0x3ffff; add x16, #64; add x16, x17, lsl #6; str x0, [x16]
        uc = a53(); ring = DATA + 0x10000; uc.mem_map(DATA + 0x100000, 0x1000000)
        uc.mem_write(CODE, b''.join(struct.pack('<I', x) for x in words))
        uc.mem_write(ring, struct.pack('<Q', 0x3ffff + 0x40000 * 3)); uc.reg_write(UC_ARM64_REG_X16, ring); uc.reg_write(UC_ARM64_REG_X0, 0xabcdef)
        try:
            uc.emu_start(CODE, CODE + 4 * len(words)); res = (uc.reg_read(UC_ARM64_REG_X16), struct.unpack('<Q', uc.mem_read(ring, 8))[0])
            want = (ring + 64 + 0x3ffff * 64, 0x3ffff + 0x40000 * 3 + 1)
            ok = res == want and struct.unpack('<Q', uc.mem_read(want[0], 8))[0] == 0xabcdef
            check(ok if not lse else False, f'dm_ring_take({lse}) on A53: entry {res[0] - ring:#x} (want {want[0] - ring:#x}), index {res[1]:#x}')
        except UcError as e:
            check(lse == 1, f'dm_ring_take({lse}) on A53: {"faults as expected (control)" if lse else "FAULT " + str(e)}')
    # jobs2 prio hit count (x16 = the table, hits at +136) and dup =2 count (x16 = &count, then ldr x15 / b / add / str / b)
    m = re.search(r'\} else \{   // \[relmods 3\.12, APP-04\].*?t\[12\] = (0x[0-9a-f]+)u;.*?t\[13\] = (0x[0-9a-f]+)u;.*?t\[14\] = (0x[0-9a-f]+)u;', jobs2, re.S)
    check(m is not None, 'jobs2: the ARMv8.0 prio words found')
    if m:
        uc = a53(); tab = DATA + 0x3000; uc.mem_write(tab + 136, struct.pack('<Q', 7)); uc.reg_write(UC_ARM64_REG_X16, tab)
        uc.mem_write(CODE, b''.join(struct.pack('<I', int(x, 16)) for x in m.groups()))
        try: uc.emu_start(CODE, CODE + 12); n = struct.unpack('<Q', uc.mem_read(tab + 136, 8))[0]; check(n == 8, f'jobs2 prio hit count on A53: 7 -> {n}')
        except UcError as e: check(False, f'jobs2 prio hit count on A53: {e}')
    vals = dict(re.findall(r'(LDRX15X16|ADDX15ONE|STRX15X16) = (0x[0-9a-f]+)', dup))
    check(len(vals) == 3, 'dup: the ARMv8.0 count words found')
    if len(vals) == 3:
        b26 = lambda f, to: 0x14000000 | ((to - f) & 0x3ffffff)
        p = [0xd503201f] * 32; p[13] = int(vals['LDRX15X16'], 16); p[14] = b26(14, 26); p[26] = int(vals['ADDX15ONE'], 16); p[27] = int(vals['STRX15X16'], 16); p[28] = b26(28, 15)
        uc = a53(); cnt = DATA + 0x4000; uc.mem_write(cnt, struct.pack('<Q', 3)); uc.reg_write(UC_ARM64_REG_X16, cnt)
        uc.mem_write(CODE, b''.join(struct.pack('<I', x) for x in p))
        try: uc.emu_start(CODE + 13 * 4, CODE + 15 * 4); n = struct.unpack('<Q', uc.mem_read(cnt, 8))[0]; check(n == 4, f'dup =2 limit count on A53: 3 -> {n}, back at word 15')
        except UcError as e: check(False, f'dup =2 limit count on A53: {e}')
    print(f'etr_lse_tramp_test: {"all passed" if not fails else str(len(fails)) + " FAILED"}')
    return 1 if fails else 0

if __name__ == '__main__':
    sys.exit(main())
