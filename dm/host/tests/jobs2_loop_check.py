#!/usr/bin/env python3
# [jobs2 3.12] Runs the trampolines of hle_etr_jobs2.c on the game's own code (main.raw, unicorn, aarch64): the idle worker loop
# main+0x2d1be78 with the park / sleep patches (the spin limit from the cell, the help call, the sleep count), the job creation
# main+0x2d17200 with the priority table, the wrapper main+0x2d173b0 with the Inner event. The trampolines come from
# etr_jobs2_test (tramps.bin: base, trampoline base, cell, counters, table; words). Windows python with unicorn + capstone.
#   python jobs2_loop_check.py <tramps.bin> [main.raw]
import struct, sys
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import *
import unicorn.arm64_const as A64

tb = open(sys.argv[1], "rb").read()
MB, TB, CELL, CNT, TAB, _ = struct.unpack_from("<6Q", tb, 0)
TR = tb[48:]
RAW = open(sys.argv[2] if len(sys.argv) > 2 else r"work/exefs-update/main.raw", "rb").read()
P_SITE, S_SITE, R_SITE, W_SITE = 0x2d1c060, 0x2d1c17c, 0x2d17200, 0x2d173b0
TICK, ACQ = 0x356c840, 0x356cf50
MGR, STK, TLS, HELP, DECL, STOP = 0x40000000, 0x50000000, 0x51000000, 0x52000000, 0x53000000, 0x54000000
fails = 0; checks = 0
def check(c, what):
    global fails, checks
    checks += 1
    if not c: fails += 1; print("FAIL", what)

def absjump(t): return struct.pack("<IIQ", 0x58000050, 0xd61f0200, t)

def machine():
    u = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    u.ctl_set_cpu_model(UC_CPU_ARM64_MAX)   # (LSE: ldadd / stadd)
    size = (len(RAW) + 0xfff) & ~0xfff
    u.mem_map(MB, size); u.mem_write(MB, RAW)
    u.mem_map(TB, 0x1000); u.mem_write(TB, TR[:0x400])
    for a in (CELL & ~0xfff, MGR, STK, TLS, HELP, DECL, STOP): u.mem_map(a, 0x10000 if a != MGR else 0x100000)
    u.mem_write(HELP, struct.pack("<I", 0xd65f03c0))   # ret (the help function: x0 set by the hook)
    u.mem_write(MB + P_SITE, absjump(TB)); u.mem_write(MB + S_SITE, absjump(TB + 0x100))
    u.mem_write(MB + R_SITE, absjump(TB + 0x200)); u.mem_write(MB + W_SITE, absjump(TB + 0x300))
    return u

def worker(limit, help_on, group, help_rets, respin=0):
    u = machine()
    st = {"tick": 1000, "acq": [], "help": 0, "start": None}
    u.mem_write(CELL, struct.pack("<qIIQ", limit, 1 if help_on else 0, respin, HELP if help_on else 0))
    pool = MGR + 0xc0180
    u.mem_write(MGR + 0x200, struct.pack("<I", 0x1f))                 # allowed priorities (x26)
    u.mem_write(pool + 0x18, struct.pack("<Q", 0xabc0))               # group 0's semaphore
    u.mem_write(TLS + 0x44, bytes([group]))
    sp = STK + 0x8000
    u.mem_write(sp + 0x08, struct.pack("<Q", pool + 0x90 + 2 * 8))   # the sleep total slot of worker 2
    u.mem_write(sp + 0x10, struct.pack("<QQQ", pool + 0x18, pool + 0x68 + 2 * 8, 0x1000))   # semaphore cell, start slot, sleeper increment
    u.mem_write(sp + 0x28, struct.pack("<Q", TLS))
    regs = {UC_ARM64_REG_X19: MGR, UC_ARM64_REG_X24: pool, UC_ARM64_REG_X26: MGR + 0x200, UC_ARM64_REG_X25: 2, UC_ARM64_REG_X21: 960,
            UC_ARM64_REG_X23: 0, UC_ARM64_REG_X27: 0x1000000, UC_ARM64_REG_SP: sp}
    for r, v in regs.items(): u.reg_write(r, v)
    def hook(uc, addr, size, _):
        if addr == MB + TICK:
            st["tick"] += 19; uc.reg_write(UC_ARM64_REG_X0, st["tick"]); uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_LR))
        elif addr == MB + ACQ:
            st["acq"].append((st["tick"], uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X23)))
            st.setdefault("t_acq", []).append(st["tick"])
            if len(st["acq"]) >= 2: uc.emu_stop()
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_LR))
        elif addr == HELP:
            r = help_rets[st["help"]] if st["help"] < len(help_rets) else 0
            st["help"] += 1; uc.reg_write(UC_ARM64_REG_X0, r)
            for k in range(1, 19): uc.reg_write(getattr(A64, "UC_ARM64_REG_X%d" % k), 0xdead0000 + k)   # clobber caller-saved
        elif addr == MB + 0x2d1c124 and not st["acq"]:   # (the newest spin start before the first sleep)
            st["start"] = uc.reg_read(UC_ARM64_REG_X0)
    u.hook_add(UC_HOOK_CODE, hook)
    u.emu_start(MB + 0x2d1c02c, 0, count=2000000)
    state = struct.unpack("<Q", u.mem_read(pool, 8))[0]
    cnt = struct.unpack("<Q", u.mem_read(CNT + 2 * 64, 8))[0]
    tot = struct.unpack("<Q", u.mem_read(pool + 0x90 + 16, 8))[0]; start_slot = struct.unpack("<Q", u.mem_read(pool + 0x68 + 16, 8))[0]
    return st, state, cnt, tot, start_slot

# A: the game's own limit (cell < 0 -> x21 = 960 ticks = 50 us)
st, state, cnt, tot, ss = worker(-1, False, 0, [])
spun = st["acq"][0][0] - st["start"] if st["acq"] and st["start"] else -1
print("A game limit: spun %d ticks before the first sleep, acquires %d, sleep count %d, pool state %#x, total %d" % (spun, len(st["acq"]), cnt, state, tot))
check(len(st["acq"]) == 2 and st["acq"][0][1] == 0xabc0, "A: slept on group 0's semaphore twice")
check(960 <= spun <= 960 + 3 * 19 + 19, "A: spun ~960 ticks")
check(cnt == 1, "A: the sleep counted once after the first wake (the second sleep is stopped before)")
check(state == 0x2000, "A: two sleepers registered (+0x1000 each)")
check(ss != 0 and tot > 0, "A: start slot of the second sleep set, the first sleep's total added")
check(st["t_acq"][1] - st["t_acq"][0] < 10 * 19, "A: as the game, a woken worker without a job sleeps again at once (%d ticks)" % (st["t_acq"][1] - st["t_acq"][0]))
# A2: respin: the woken worker spins a new window before the second sleep
st, state, cnt, tot, ss = worker(-1, False, 0, [], respin=1)
gap = st["t_acq"][1] - st["t_acq"][0]
print("A2 respin: between the two sleeps %d ticks, sleep count %d" % (gap, cnt))
check(960 <= gap <= 960 + 8 * 19 and cnt == 1, "A2: a new spin window after the wake")
# B: 1000 us from the cell
st, state, cnt, tot, ss = worker(19200, False, 0, [])
spun = st["acq"][0][0] - st["start"]
print("B 1000 us: spun %d ticks, acquires %d, sleep count %d" % (spun, len(st["acq"]), cnt))
check(19200 <= spun <= 19200 + 4 * 19, "B: spun ~19200 ticks")
check(cnt == 1, "B: sleep count")
# B0: 0 us -> sleeps at the first spin step after the start
st, state, cnt, tot, ss = worker(0, False, 0, [])
spun = st["acq"][0][0] - st["start"]
print("B0 0 us: spun %d ticks" % spun)
check(0 <= spun <= 3 * 19, "B0: no spin")
# C: help on, group 0: called every spin step; the first call did work (x23 = 0: a new window), later ones did not (the window runs out)
st, state, cnt, tot, ss = worker(-1, True, 0, [1, 0])
spun = st["acq"][0][0] - st["start"] if st["start"] else -1
print("C help: help calls %d, spun %d ticks after the restart, acquires %d" % (st["help"], spun, len(st["acq"])))
check(st["help"] > 10, "C: help called on every spin step while the flag is up")
check(len(st["acq"]) == 2, "C: still sleeps when the help has nothing")
check(960 <= spun <= 960 + 3 * 19 + 19, "C: the window after the help is the full limit")
# D: help on, but the worker is in group 1 (platform: a small stack): never called
st, state, cnt, tot, ss = worker(-1, True, 1, [1])
print("D group 1: help calls %d, acquires %d" % (st["help"], len(st["acq"])))
check(st["help"] == 0 and len(st["acq"]) == 2, "D: no help in group 1")

# the job creation: priority by decl.fn
def creation(n, fns, prios, fn, prio):
    u = machine()
    u.mem_write(TAB, struct.pack("<II", n, 0) + b"".join(struct.pack("<Q", f) for f in (fns + [0] * 8)[:8]) + b"".join(struct.pack("<Q", p) for p in (prios + [0] * 8)[:8]) + struct.pack("<Q", 0))
    u.mem_write(DECL, struct.pack("<QQ", fn, 0x77))
    sp = STK + 0x8000
    for r, v in {UC_ARM64_REG_X0: MGR, UC_ARM64_REG_X1: DECL, UC_ARM64_REG_X2: prio, UC_ARM64_REG_SP: sp, UC_ARM64_REG_X29: 0x1111, UC_ARM64_REG_LR: STOP,
                 UC_ARM64_REG_X23: 0x2323, UC_ARM64_REG_X22: 0x2222, UC_ARM64_REG_X21: 0x2121}.items(): u.reg_write(r, v)
    u.emu_start(MB + R_SITE, MB + 0x2d17210, count=1000)
    w2 = u.reg_read(UC_ARM64_REG_X2) & 0xffffffff; nsp = u.reg_read(UC_ARM64_REG_SP)
    stk = struct.unpack("<6Q", u.mem_read(nsp, 48)); hits = struct.unpack("<Q", u.mem_read(TAB + 136, 8))[0]
    pc = u.reg_read(UC_ARM64_REG_PC)
    return w2, nsp, stk, hits, pc, sp, u.reg_read(UC_ARM64_REG_X1), u.reg_read(UC_ARM64_REG_X0)
for (n, fns, prios, fn, p0, want, wh) in [(0, [], [], 0x1234, 3, 3, 0), (2, [0x5555, 0x1234], [4, 0], 0x1234, 3, 0, 1), (2, [0x5555, 0x1234], [4, 0], 0x9999, 3, 3, 0),
                                          (1, [0x1234], [5], 0x1234, 1, 5, 1), (8, list(range(1, 9)), [0, 1, 2, 3, 4, 5, 0, 1], 8, 4, 1, 1)]:
    w2, nsp, stk, hits, pc, sp, x1, x0 = creation(n, fns, prios, fn, p0)
    print("prio n=%d fn=%#x: w2 %d -> %d, hits %d, sp -0x%x, at main+%#x" % (n, fn, p0, w2, hits, sp - nsp, pc - MB))
    check(w2 == want and hits == wh, "prio: priority %d -> %d (want %d), hits %d" % (p0, w2, want, hits))
    check(pc == MB + 0x2d17210 and sp - nsp == 0x40 and stk[0] == 0x1111 and stk[1] == STOP and stk[2] == 0x2323 and stk[4] == 0x2222 and stk[5] == 0x2121, "prio: the prologue ran")
    check(x1 == DECL and x0 == MGR, "prio: x0 / x1 kept")
# the wrapper: Inner
u = machine()
RING = CNT + 0x800
u.mem_write(RING, struct.pack("<Q", 5))
u.mem_write(DECL, struct.pack("<QQ", 0xfeed, 0x77))
sp = STK + 0x8000
for r, v in {UC_ARM64_REG_X0: DECL, UC_ARM64_REG_SP: sp, UC_ARM64_REG_X29: 0x1111, UC_ARM64_REG_LR: 0x4242, UC_ARM64_REG_X21: 0x2121, UC_ARM64_REG_X20: 0x2020, UC_ARM64_REG_X19: 0x1919}.items(): u.reg_write(r, v)
u.emu_start(MB + W_SITE, MB + 0x2d173c0, count=1000)
idx = struct.unpack("<Q", u.mem_read(RING, 8))[0]; e = struct.unpack("<8Q", u.mem_read(RING + 64 + 5 * 64, 64)); nsp = u.reg_read(UC_ARM64_REG_SP)
stk = struct.unpack("<6Q", u.mem_read(nsp, 48))
print("inner: ring index %d, entry sem %#x lr %#x arg %#x fn %d; sp -0x%x" % (idx, e[0], e[2], e[3], e[5], sp - nsp))
check(idx == 6 and e[0] == 0xfeed and e[2] == 0x4242 and e[3] == DECL and e[5] == 14 and e[6] == 0 and e[7] == 0, "inner: the ring entry")
check(u.reg_read(UC_ARM64_REG_PC) == MB + 0x2d173c0 and sp - nsp == 0x30 and stk[0] == 0x1111 and stk[1] == 0x4242 and stk[2] == 0x2121 and stk[4] == 0x2020 and stk[5] == 0x1919 and u.reg_read(UC_ARM64_REG_X0) == DECL, "inner: the prologue ran, x0 kept")
print("jobs2_loop_check: %s (%d checks)" % ("%d FAILED" % fails if fails else "all passed", checks))
sys.exit(1 if fails else 0)
