#!/usr/bin/env python3
# [Eternal hangfix] Loop guard for translated shaders (dmsh_vk_eternal.py, XLATE_LOOP_GUARD / _MODE / _CAP).
# Maxwell code from id Tech 7 has loops whose exit comes only from game memory: the ring-slot allocator 1270ae08c5aeffb7 retries
# "idx = atomicAdd(cursor) (+ lane prefix); while ring[base + N-1 - idx] is taken and idx < N-1" with the cursor, N and the ring
# read from the 45 MB GPU heap through offsets in a job table. Our runtime serves that heap through 256 KiB windows, a readback
# copy per written binding and whole-range writebacks (xbg_game.cpp ubo_storage / ssbofix), so the cursor / N / ring flags can be
# stale or clobbered and the retry loop can spin for seconds or forever (two device hangs at that dispatch, then an ANR kill).
#
# Modes (guard(..., mode=)):
#   'retry' (default): only INNERMOST loops that contain an atomic whose result reaches the loop's exit condition (through SSA
#            values, Function variables, access chains, loads and calls: a conservative taint) - the atomic retry / allocation
#            pattern. Each such loop gets its own Function-scope counter, reset to 0 on every entry edge (preheader), +1 per back
#            edge; at `cap` the back edge leaves the loop. Counted loops (exit on i < count read once) and compare-exchange
#            sub-word-store loops are left alone.
#   'all':   every loop, per-loop counters as above.
#   'shared': the first version: one Private budget over all loops of the invocation (too low for legit long loops: on the
#            device it tripped in the dissolve / particle chain and corpses vanished in a white flash; kept for experiments).
# Below the cap the program is unchanged. Structured control flow is kept: a back-edge block either already is
# "cond ? header : merge" (Ryujinx's do-while form; cond becomes cond && ok) or an unconditional branch to the header
# (becomes ok ? header : merge; skipped when the merge block starts with OpPhi, Ryujinx emits none).
# guard(words, cap, mode) -> (new words, number of guarded back edges, [notes]); words = list of u32 (SPIR-V module).
import struct

OpName, OpTypeBool, OpTypeInt, OpTypePointer, OpConstant, OpFunction, OpFunctionEnd = 5, 20, 21, 32, 43, 54, 56
OpVariable, OpLoad, OpStore, OpLabel, OpBranch, OpBranchConditional, OpSwitch = 59, 61, 62, 248, 249, 250, 251
OpLoopMerge, OpSelectionMerge, OpPhi, OpIAdd, OpULessThan, OpLogicalAnd, OpLogicalOr, OpLogicalNot = 246, 247, 245, 128, 176, 167, 166, 168
SC_FUNCTION, SC_PRIVATE = 7, 6
TERMINATORS = (OpBranch, OpBranchConditional, OpSwitch, 252, 253, 254, 255, 4416)   # + Kill / Return / ReturnValue / Unreachable / Terminate
ATOMICS = set(range(227, 243)) | {5614, 5615, 6035}   # OpAtomicLoad .. OpAtomicXor, float min / max / add
ATOMIC_NO_RESULT = {228}                              # OpAtomicStore
# opcodes whose word 1 / 2 are result type / result id (enough for the taint: anything with a result in a function body)
NO_RESULT = {OpStore, 63, OpLoopMerge, OpSelectionMerge, OpLabel, OpBranch, OpBranchConditional, OpSwitch, 252, 253, 254, 255, 4416,
             99, 228, 224, 225, 8, 317, 71, 72}


def _insts(w):
    i = 5
    while i < len(w):
        n = w[i] >> 16
        if n == 0 or i + n > len(w): raise ValueError('bad SPIR-V instruction stream at word %d' % i)
        yield i, w[i] & 0xffff, n
        i += n


def guard(words, cap=1 << 20, mode='retry'):
    w = list(words)
    if len(w) < 5 or w[0] != 0x07230203: raise ValueError('not a SPIR-V module')
    bound = w[3]
    t_uint = t_bool = p_priv = p_func = None; consts = {}; first_func = None
    for i, op, n in _insts(w):
        if op == OpFunction and first_func is None: first_func = i
        if first_func is None:
            if op == OpTypeInt and n == 4 and w[i + 2] == 32 and w[i + 3] == 0 and t_uint is None: t_uint = w[i + 1]
            elif op == OpTypeBool and n == 2 and t_bool is None: t_bool = w[i + 1]
            elif op == OpTypePointer and n == 4 and t_uint is not None and w[i + 3] == t_uint:
                if w[i + 2] == SC_PRIVATE and p_priv is None: p_priv = w[i + 1]
                if w[i + 2] == SC_FUNCTION and p_func is None: p_func = w[i + 1]
            elif op == OpConstant and n == 4 and t_uint is not None and w[i + 1] == t_uint: consts.setdefault(w[i + 3], w[i + 2])
    if first_func is None: return w, 0, ['no function']
    # blocks in layout order: label -> (start, end, terminator index, merge-instruction index or None, function index)
    blocks = {}; order = []; loops = {}; func_label_end = {}; cur = None; merge_at = None; fn = -1; insts_of = {}
    for i, op, n in _insts(w):
        if i < first_func: continue
        if op == OpFunction: fn += 1; first_label = True
        if op == OpLabel:
            cur = w[i + 1]; start = i; merge_at = None; insts_of[cur] = []
            if first_label: func_label_end[fn] = i + n; first_label = False
            continue
        if cur is None: continue
        insts_of[cur].append(i)
        if op in (OpLoopMerge, OpSelectionMerge): merge_at = i
        if op == OpLoopMerge: loops[cur] = (w[i + 1], w[i + 2], fn)
        if op in TERMINATORS: blocks[cur] = (start, i + n, i, merge_at, fn); order.append(cur); cur = None
    if not loops: return w, 0, []
    pos = {l: k for k, l in enumerate(order)}   # structured layout: blocks dominated by a loop header follow it, before its merge
    def back(l, h): return h in loops and h in pos and pos[l] >= pos[h]
    def region(h):
        m = loops[h][0]; e = pos.get(m, len(order))
        return [l for l in order[pos[h]:e] if blocks[l][4] == loops[h][2]]
    phi_blocks = {l for l in order if w[blocks[l][0] + 2] & 0xffff == OpPhi}
    notes = []

    def tainted_cond(h):
        """the loop's exit decisions depend on an atomic result inside it"""
        reg = region(h); regset = set(reg); f = loops[h][2]
        seeds = set(); ops = set()
        for l in reg:
            for i in insts_of[l]:
                op = w[i] & 0xffff
                if op in ATOMICS and op not in ATOMIC_NO_RESULT: seeds.add(w[i + 2]); ops.add(op)
        # only compare-exchange: Ryujinx's sub-word store (load, insert, CAS until the old word matches) - lock-free, a failure
        # means another invocation stored; not the unbounded retry pattern
        if not seeds or ops <= {230, 231}: return False
        t = set(seeds); fb = [l for l in order if blocks[l][4] == f]
        changed = True
        while changed:
            changed = False
            for l in fb:
                for i in insts_of[l]:
                    op = w[i] & 0xffff; n = w[i] >> 16
                    if op == OpStore:
                        if w[i + 2] in t and w[i + 1] not in t: t.add(w[i + 1]); changed = True
                    elif op not in NO_RESULT and n >= 3 and w[i + 2] not in t and any(x in t for x in w[i + 3:i + n]):
                        t.add(w[i + 2]); changed = True
        merge = loops[h][0]
        for l in reg:   # back-edge conditions and conditional exits to the merge
            tt = blocks[l][2]
            if w[tt] & 0xffff == OpBranchConditional and (back(l, w[tt + 2]) or back(l, w[tt + 3]) or merge in (w[tt + 2], w[tt + 3])) and w[tt + 1] in t:
                return True
        return False

    if mode == 'shared': chosen = set(loops)
    elif mode == 'all': chosen = set(loops)
    elif mode == 'retry':
        chosen = set()
        for h in loops:
            inner = not any(h2 != h and h2 in set(region(h)) for h2 in loops)
            if inner and tainted_cond(h): chosen.add(h)
            elif not inner: pass
        notes += ['loop %d: %s' % (h, 'retry, guarded' if h in chosen else 'not guarded') for h in sorted(loops, key=lambda x: pos[x])]
    else: raise ValueError('mode ' + mode)
    if not chosen: return w, 0, notes

    new_types = []
    def nid():
        nonlocal bound
        bound += 1; return bound - 1
    if t_uint is None: t_uint = nid(); new_types += [(4 << 16) | OpTypeInt, t_uint, 32, 0]
    if t_bool is None: t_bool = nid(); new_types += [(2 << 16) | OpTypeBool, t_bool]
    def const(v):
        if v not in consts:
            c = nid(); consts[v] = c; new_types.extend([(4 << 16) | OpConstant, t_uint, c, v])
        return consts[v]
    c0, c1, ccap = const(0), const(1), const(cap)
    counter = {}; func_vars = {}
    if mode == 'shared':
        if p_priv is None: p_priv = nid(); new_types += [(4 << 16) | OpTypePointer, p_priv, SC_PRIVATE, t_uint]
        budget = nid(); new_types += [(5 << 16) | OpVariable, p_priv, budget, SC_PRIVATE, c0]
        for h in chosen: counter[h] = budget
    else:
        if p_func is None: p_func = nid(); new_types += [(4 << 16) | OpTypePointer, p_func, SC_FUNCTION, t_uint]
        for h in sorted(chosen, key=lambda x: pos[x]):
            v = nid(); counter[h] = v; func_vars.setdefault(loops[h][2], []).extend([(4 << 16) | OpVariable, p_func, v, SC_FUNCTION])
    pre = {}; term_of = {}   # block -> words inserted before its merge instruction / terminator; block -> new terminator
    guarded = 0
    for lbl in order:
        s, e, t, m, f = blocks[lbl]; op = w[t] & 0xffff
        targets = [w[t + 1]] if op == OpBranch else [w[t + 2], w[t + 3]] if op == OpBranchConditional else w[t + 2:t + (w[t] >> 16)][1::2] if op == OpSwitch else []
        if mode != 'shared':   # entry edges reset the loop's counter
            for h in set(targets):
                if h in chosen and not back(lbl, h): pre.setdefault(lbl, []).extend([(3 << 16) | OpStore, counter[h], c0])
        if op == OpBranch:
            h = w[t + 1]
            if not back(lbl, h) or h not in chosen: continue
            merge = loops[h][0]
            if merge in phi_blocks: notes.append('back edge %d -> %d: merge %d has OpPhi, not guarded' % (lbl, h, merge)); continue
            ld, inc, ok = nid(), nid(), nid(); cnt = counter[h]
            seq = [(4 << 16) | OpLoad, t_uint, ld, cnt, (5 << 16) | OpIAdd, t_uint, inc, ld, c1, (3 << 16) | OpStore, cnt, inc,
                   (5 << 16) | OpULessThan, t_bool, ok, inc, ccap]
            term = [(4 << 16) | OpBranchConditional, ok, h, merge]
        elif op == OpBranchConditional:
            cond, a, b = w[t + 1], w[t + 2], w[t + 3]
            h = a if back(lbl, a) else b if back(lbl, b) else None
            if h is None or h not in chosen: continue
            if a == b: notes.append('back edge %d: both targets %d, not guarded' % (lbl, h)); continue
            other = b if h == a else a; merge = loops[h][0]
            if other != merge: notes.append('back edge %d -> %d: exit %d is not the merge %d, not guarded' % (lbl, h, other, merge)); continue
            ld, inc, ok, nc = nid(), nid(), nid(), nid(); cnt = counter[h]
            seq = [(4 << 16) | OpLoad, t_uint, ld, cnt, (5 << 16) | OpIAdd, t_uint, inc, ld, c1, (3 << 16) | OpStore, cnt, inc,
                   (5 << 16) | OpULessThan, t_bool, ok, inc, ccap]
            if h == a: seq += [(5 << 16) | OpLogicalAnd, t_bool, nc, cond, ok]; term = [(4 << 16) | OpBranchConditional, nc, h, merge]
            else:
                nk = nid(); seq += [(4 << 16) | OpLogicalNot, t_bool, nk, ok, (5 << 16) | OpLogicalOr, t_bool, nc, cond, nk]
                term = [(4 << 16) | OpBranchConditional, nc, merge, h]
            term += w[t + 4:t + (w[t] >> 16)]   # branch weights, if any
            if len(term) > 4: term[0] = (len(term) << 16) | OpBranchConditional
        elif op == OpSwitch:
            if any(back(lbl, x) and x in chosen for x in targets): notes.append('back edge %d: OpSwitch, not guarded' % lbl)
            continue
        else: continue
        pre.setdefault(lbl, []).extend(seq); term_of[lbl] = term; guarded += 1
    if not guarded: return w, 0, notes
    ins_at = {}   # word index -> (end index to skip to, replacement words)
    for lbl, words_ in pre.items():
        s, e, t, m, f = blocks[lbl]
        ins = m if m is not None else t   # the merge instruction must stay second to last
        new_term = term_of.get(lbl, w[t:e])
        ins_at[ins] = (e, words_ + w[ins:t] + new_term)
    var_at = {func_label_end[f]: v for f, v in func_vars.items()}
    out = w[:5]; i = 5
    while i < len(w):
        if i == first_func: out += new_types
        if i in var_at: out += var_at[i]
        if i in ins_at:
            end, repl = ins_at[i]; out += repl; i = end; continue
        n = w[i] >> 16; out += w[i:i + n]; i += n
    out[3] = bound
    return out, guarded, notes


def guard_bytes(spv, cap=1 << 20, mode='retry'):
    w = list(struct.unpack('<%dI' % (len(spv) // 4), spv))
    out, n, notes = guard(w, cap, mode)
    return struct.pack('<%dI' % len(out), *out), n, notes


if __name__ == '__main__':   # spv_loop_guard.py in.spv out.spv [cap] [mode]
    import sys
    data, n, notes = guard_bytes(open(sys.argv[1], 'rb').read(), int(sys.argv[3], 0) if len(sys.argv) > 3 else 1 << 20,
                                 sys.argv[4] if len(sys.argv) > 4 else 'retry')
    open(sys.argv[2], 'wb').write(data)
    print('guarded back edges:', n, notes)
