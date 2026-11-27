"""DOOM Eternal compute cull (docs/CSCULL_2026-11-06.md section 4): decompile a Ryujinx-translated VERTEX shader bundle into a scalar
GLSL function (and the same text as C++ for the CPU verify path) that the culling kernel xbg_cscull.comp calls three times per triangle.

    python -I src/dm/gfx/tools/cscull_vs2glsl.py work/shaders-live65k/2d648f247a14270d.xgs [more keys...] \
        --glsl src/dm/gfx/vulkan/engine/xbg_cscull_vs.glsl --cpp src/dm/gfx/vulkan/engine/xbg_cscull_vs_ref.h

Each bundle yields `void vs_<key8>(vec4 a0, int vertex_index, out vec4 pos, out vec4 o0, out vec4 o1)` (o0 = location 0 output, o1 =
location 1 output; the culling GS reads o0.x as (VertexIndex << 16 | outcode) and o1.xy as the screen position). Uniform reads become
`K(k)[comp]`: row k of a compact per-packet constant block that the host gathers at draw time from the rows the shader reads
(table `vs_rows_<key8>`: NVN vertex uniform slot, or 255 = the bundle's constant block, and the row; rows must be constants). The GLSL and the C++ are the same text apart from a shim header: scalar float / int / uint / bool temporaries, fma / floor / min /
max / isnan, bit casts, `?:` for OpSelect, structured if / else. Supported SPIR-V: what Ryujinx emits for these shaders (loads / stores of
Function variables, FAdd / FSub / FMul / FDiv / FNegate, GLSL.std.450 Fma / FMin / FMax / Floor / FAbs / Sqrt / FClamp / Fract / Trunc,
bit casts, shifts, bitwise and logical ops, compares, Select, IsNan, OpSelectionMerge if / else). Anything else (loops, OpPhi, textures,
storage buffers, function calls, vectors in temporaries, dynamic uniform rows are fine) refuses the key: the engine then treats it as
unsupported (identity compaction). The output header lists the keys accepted and the reason for every refused one.
"""
import argparse, struct, sys
from pathlib import Path

# SPIR-V opcodes
OP = dict(Name=5, ExtInstImport=11, ExtInst=12, EntryPoint=15, TypeVoid=19, TypeBool=20, TypeInt=21, TypeFloat=22, TypeVector=23, TypeArray=28,
          TypeRuntimeArray=29, TypeStruct=30, TypePointer=32, TypeFunction=33, ConstantTrue=41, ConstantFalse=42, Constant=43, ConstantComposite=44,
          Function=54, FunctionParameter=55, FunctionEnd=56, FunctionCall=57, Variable=59, Load=61, Store=62, AccessChain=65, Decorate=71,
          MemberDecorate=72, CompositeExtract=81, ConvertFToU=109, ConvertFToS=110, ConvertSToF=111, ConvertUToF=112, Bitcast=124, SNegate=126,
          FNegate=127, IAdd=128, FAdd=129, ISub=130, FSub=131, IMul=132, FMul=133, UDiv=134, SDiv=135, FDiv=136, UMod=137, SRem=138, SMod=139,
          FMod=141, IsNan=156, IsInf=157, LogicalEqual=164, LogicalNotEqual=165, LogicalOr=166, LogicalAnd=167, LogicalNot=168, Select=169,
          IEqual=170, INotEqual=171, UGreaterThan=172, SGreaterThan=173, UGreaterThanEqual=174, SGreaterThanEqual=175, ULessThan=176, SLessThan=177,
          ULessThanEqual=178, SLessThanEqual=179, FOrdEqual=180, FUnordEqual=181, FOrdNotEqual=182, FUnordNotEqual=183, FOrdLessThan=184,
          FUnordLessThan=185, FOrdGreaterThan=186, FUnordGreaterThan=187, FOrdLessThanEqual=188, FUnordLessThanEqual=189, FOrdGreaterThanEqual=190,
          FUnordGreaterThanEqual=191, ShiftRightLogical=194, ShiftRightArithmetic=195, ShiftLeftLogical=196, BitwiseOr=197, BitwiseXor=198,
          BitwiseAnd=199, Not=200, BitFieldInsert=201, BitFieldSExtract=202, BitFieldUExtract=203, BitReverse=204, BitCount=205, LoopMerge=246,
          SelectionMerge=247, Label=248, Branch=249, BranchConditional=250, Return=253, ReturnValue=254)
GLSL450 = {50: 'fma', 37: 'min', 40: 'max', 8: 'floor', 4: 'abs', 31: 'sqrt', 43: 'clamp', 10: 'fract', 3: 'trunc', 32: 'inversesqrt'}
SC_INPUT, SC_UNIFORM, SC_OUTPUT, SC_FUNCTION = 1, 2, 3, 7
DEC_BUILTIN, DEC_LOCATION, DEC_BINDING = 11, 30, 33
BI_VERTEX_INDEX, BI_POSITION, BI_POINT_SIZE = 42, 0, 1
SRC_SUPPORT, SRC_UNIFORM, SRC_C1 = 1, 2, 4


MAX_ATTRS = 4
MAX_LEAVES = 32   # [3.15б finish] affine leaves an epilogue may have (Packet constant rows: nl coefficient rows + ceil(nl / 4) offset rows)


class Refuse(Exception):
    pass


def read_bundle(path):
    b = Path(path).read_bytes()
    magic, ver, stage, nb, ni, c1, spv, _ = struct.unpack('<8I', b[:32])
    if magic != 0x31534758 or ver != 1: raise Refuse('not an XGS1 bundle')
    if stage != 0: raise Refuse('not a vertex shader (stage %d)' % stage)
    off = 32
    binds = [struct.unpack('<8I', b[off + i * 32:off + (i + 1) * 32]) for i in range(nb)]; off += nb * 32
    off += ni * 4
    c1b = b[off:off + c1]; off += c1
    words = list(struct.unpack('<%dI' % (spv // 4), b[off:off + spv]))
    return binds, c1b, words


def insts(w):
    i = 5
    while i < len(w):
        n = w[i] >> 16
        if n == 0: raise Refuse('zero-length instruction')
        yield w[i] & 0xffff, w[i + 1:i + n]
        i += n


class Decompiler:
    def __init__(self, key, binds, words, mode='full'):
        self.key = key; self.words = words
        self.mode = mode     # [3.15б finish] 'full': o0.x / o1.xy / gl_Position (the CPU reference); 'epi': o0.x / o1.xy from gl_Position (the kernel)
        self.rtype = {}
        self.env, self.outs = {}, {}
        self.flat = mode == 'probe'; self.path = []; self.nphi = 0; self.leaf_done = set()   # [3.15б finish] 'probe': straight-line SSA (selects for ifs)   # 'epi': a Function variable's current expression; o0.x / o1.x / o1.y
        self.cls = {}; self.leaves = []        # 'epi': value classes (classify) and the affine leaves; 'probe': the leaves to write
        self.cut_vars, self.cut_ssa = {}, {}
        self.types = {}      # id -> ('float',) | ('int',) | ('uint',) | ('bool',) | ('void',) | ('vec', base_id, n) | ('ptr', sc, pointee) | ('arr', elem, n) | ('struct', [members]) | ('fn',)
        self.consts = {}     # id -> (type_id, python value)
        self.names = {}
        self.decor = {}      # id -> {dec: value}
        self.vars = {}       # id -> (storage class, type id)
        self.ext = {}        # ext inst set id -> name
        self.binding_src = {b[0]: (b[4], b[5]) for b in binds}   # binding -> (source, slot)
        self.ssa = {}        # id -> (expression string, type id)
        self.lvalue = {}     # access chain id -> (lvalue string, type id)
        self.out = []
        self.locals = []
        self.cbs = set()
        self.attrs = [0]     # [3.15б finish] vertex input locations read by the slice, slot order (slot 0 = location 0)
        self.rows = []       # (NVN uniform slot or 255 = the bundle's c1 block, row): the compact constant block's layout, K(k) = rows[k]

    # ---- types ----
    def is_float(self, oid):
        return self.types.get(self.rtype.get(oid)) == ('float',)

    def float_t(self):
        for t, k in self.types.items():
            if k == ('float',): return t
        raise Refuse('no float type')

    def scalar(self, t):
        k = self.types[t]
        if k[0] in ('float', 'int', 'uint', 'bool'): return k[0]
        raise Refuse('non-scalar temporary of type %s' % (k,))

    def tname(self, t):
        k = self.types[t]
        if k[0] in ('float', 'int', 'uint', 'bool'): return k[0]
        if k[0] == 'vec':
            base = self.types[k[1]][0]; n = k[2]
            return {'float': 'vec', 'int': 'ivec', 'uint': 'uvec', 'bool': 'bvec'}[base] + str(n)
        raise Refuse('unsupported temporary type %s' % (k,))

    def const_str(self, cid):
        t, v = self.consts[cid]
        k = self.types[t][0]
        if k == 'bool': return 'true' if v else 'false'
        if k == 'int': return 'int(%d)' % v if v >= 0 else '(%d)' % v
        if k == 'uint': return '%uu' % v
        if k == 'float':
            if v != v: return 'uintBitsToFloat(0x7fc00000u)'
            if v in (float('inf'), float('-inf')): return 'uintBitsToFloat(0x%08xu)' % struct.unpack('<I', struct.pack('<f', v))[0]
            s = '%.9g' % v
            if '.' not in s and 'e' not in s: s += '.0'
            return 'C(%s)' % s
        raise Refuse('constant of type %s' % k)

    def const_int(self, cid):
        if cid not in self.consts: return None
        return self.consts[cid][1]

    # ---- pass 1: declarations ----
    def declare(self):
        for op, a in insts(self.words):
            if op == OP['Name']: self.names[a[0]] = bytes(struct.pack('<%dI' % (len(a) - 1), *a[1:])).split(b'\0')[0].decode()
            elif op == OP['ExtInstImport']: self.ext[a[0]] = bytes(struct.pack('<%dI' % (len(a) - 1), *a[1:])).split(b'\0')[0].decode()
            elif op == OP['Decorate']: self.decor.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else True
            elif op == OP['TypeVoid']: self.types[a[0]] = ('void',)
            elif op == OP['TypeBool']: self.types[a[0]] = ('bool',)
            elif op == OP['TypeInt']: self.types[a[0]] = ('int',) if a[2] else ('uint',)
            elif op == OP['TypeFloat']:
                if a[1] != 32: raise Refuse('non-32-bit float')
                self.types[a[0]] = ('float',)
            elif op == OP['TypeVector']: self.types[a[0]] = ('vec', a[1], a[2])
            elif op == OP['TypeArray']: self.types[a[0]] = ('arr', a[1], self.const_int(a[2]))
            elif op == OP['TypeRuntimeArray']: self.types[a[0]] = ('arr', a[1], None)
            elif op == OP['TypeStruct']: self.types[a[0]] = ('struct', list(a[1:]))
            elif op == OP['TypePointer']: self.types[a[0]] = ('ptr', a[1], a[2])
            elif op == OP['TypeFunction']: self.types[a[0]] = ('fn',)
            elif op == OP['ConstantTrue']: self.consts[a[1]] = (a[0], True)
            elif op == OP['ConstantFalse']: self.consts[a[1]] = (a[0], False)
            elif op == OP['Constant']:
                k = self.types[a[0]][0]
                if k == 'float': v = struct.unpack('<f', struct.pack('<I', a[2]))[0]
                elif k == 'int': v = a[2] - (1 << 32) if a[2] & 0x80000000 else a[2]
                elif k == 'uint': v = a[2]
                else: raise Refuse('constant of type %s' % k)
                self.consts[a[1]] = (a[0], v)
            elif op == OP['ConstantComposite']: raise Refuse('composite constant')
            elif op == OP['Variable']:
                if len(a) > 3: raise Refuse('variable initializer')
                self.vars[a[1]] = (a[2], a[0])
            elif op == OP['LoopMerge']: raise Refuse('loop')
            elif op == OP['FunctionCall']: raise Refuse('function call')
            elif op == OP['ReturnValue']: raise Refuse('function with a return value')

    def var_role(self, vid):
        """What a global variable is: ('in_attr', loc) ('in_vindex',) ('out_loc', loc) ('out_pervertex',) ('cb', 'cbN') or refuse."""
        sc, t = self.vars[vid]
        d = self.decor.get(vid, {})
        if sc == SC_INPUT:
            if DEC_BUILTIN in d:
                if d[DEC_BUILTIN] == BI_VERTEX_INDEX: return ('in_vindex',)
                raise Refuse('input built-in %d' % d[DEC_BUILTIN])
            return ('in_attr', d.get(DEC_LOCATION, 0))
        if sc == SC_OUTPUT:
            if DEC_BUILTIN in d: raise Refuse('output built-in %d' % d[DEC_BUILTIN])
            pt = self.types[self.types[t][2]]
            if pt[0] == 'struct': return ('out_pervertex',)
            return ('out_loc', d.get(DEC_LOCATION, 0))
        if sc == SC_UNIFORM:
            b = d.get(DEC_BINDING)
            if b is None or b not in self.binding_src: raise Refuse('uniform variable without a known binding')
            src, slot = self.binding_src[b]
            if src == SRC_UNIFORM:
                if slot >= 16: raise Refuse('uniform slot %d' % slot)
                return ('cb', slot)
            if src == SRC_C1: return ('cb', 255)
            if src == SRC_SUPPORT: return ('support',)
            raise Refuse('binding %d source %d (storage / texture?)' % (b, src))
        raise Refuse('variable storage class %d' % sc)

    # ---- pass 2: the entry function ----
    def idx(self, cid):
        """An index operand: a constant int or an SSA int expression."""
        v = self.const_int(cid)
        if v is not None: return str(v), True
        if cid in self.ssa: return self.ssa[cid][0], False
        raise Refuse('index operand %d is neither constant nor a known value' % cid)

    def comp(self, cid):
        v = self.const_int(cid)
        if v is None: return '[%s]' % self.ssa[cid][0]
        return '.' + 'xyzw'[v]

    def access(self, res, base, indices, rtype):
        if base in self.vars:
            sc, t = self.vars[base]
            if sc == SC_FUNCTION:
                if indices: raise Refuse('access chain into a function variable')
                self.lvalue[res] = ('v%d' % base, rtype); return
            role = self.var_role(base)
            if role[0] == 'in_attr':
                if self.mode == 'epi': raise Refuse('the outputs after gl_Position read vertex input %d (no affine split)' % role[1])
                if len(indices) != 1: raise Refuse('attribute location %d / %d indices' % (role[1], len(indices)))
                # [3.15б finish] any location: attribute slot k of the kind (a0 = location 0 always; others in first-use order)
                if role[1] not in self.attrs:
                    if len(self.attrs) >= MAX_ATTRS: raise Refuse('more than %d vertex inputs feed the position' % MAX_ATTRS)
                    self.attrs.append(role[1])
                self.lvalue[res] = ('a%d' % self.attrs.index(role[1]) + self.comp(indices[0]), rtype); return
            if role[0] == 'in_vindex':
                raise Refuse('access chain into gl_VertexIndex')
            if role[0] == 'out_loc':
                if role[1] not in (0, 1) or len(indices) != 1: raise Refuse('output location %d' % role[1])
                self.lvalue[res] = ('o%d' % role[1] + self.comp(indices[0]), rtype); return
            if role[0] == 'out_pervertex':
                m = self.const_int(indices[0])
                if m == BI_POSITION and len(indices) == 2: self.lvalue[res] = ('pos' + self.comp(indices[1]), rtype); return
                if m == BI_POINT_SIZE and len(indices) == 1: self.lvalue[res] = ('psize', rtype); return
                raise Refuse('gl_PerVertex member %s' % m)
            if role[0] == 'cb':
                # Ryujinx: struct { vec4 data[4096]; }  ->  chain var 0 row comp
                if len(indices) != 3 or self.const_int(indices[0]) != 0: raise Refuse('uniform access chain shape')
                row = self.const_int(indices[1])
                if row is None or row < 0 or row > 4095: raise Refuse('uniform row is not a constant (the constants are gathered per packet on the CPU)')
                self.cbs.add('c1' if role[1] == 255 else 'slot%d' % role[1])
                key = (role[1], row)
                if key not in self.rows: self.rows.append(key)
                self.lvalue[res] = ('%s(%d)%s' % ('KE' if self.mode == 'epi' else 'K', self.rows.index(key), self.comp(indices[2])), rtype); return
            if role[0] == 'support': raise Refuse('reads the support buffer')
        raise Refuse('access chain base %d' % base)

    def emit(self, s): self.out.append('    ' * self.depth + s)

    def zero_of(self, t):
        k = self.types[t][0]
        return {'float': 'C(0.0)', 'int': 'int(0)', 'uint': '0u', 'bool': 'false'}.get(k, 'C(0.0)')

    def leaf_out(self, res):
        if self.mode != 'probe' or res not in self.leaves or res in self.leaf_done: return
        self.leaf_done.add(res)
        e = 'L[%d] = %s;' % (self.leaves.index(res), self.ssa[res][0])
        self.emit(('if (%s) ' % ' && '.join(self.path) + e) if self.path else e)

    def flat_merge(self, e):
        """The merge label of a flattened if: a variable the two sides left different takes `cond ? then : else`."""
        cond, before, then_env = e[3], e[4], e[5]
        if then_env is None: then_env, else_env = dict(self.env), before
        else: else_env = dict(self.env)
        self.path.pop()
        out = dict(before)
        for v in set(then_env) | set(else_env):
            x, y = then_env.get(v), else_env.get(v)
            if x == y: out[v] = x; continue
            t = (x or y)[1]
            xs = x[0] if x else self.zero_of(t); ys = y[0] if y else self.zero_of(t)
            self.nphi += 1; nm = 'p%d' % self.nphi; tn = self.tname(t)
            if tn == 'float' and self.vcls.get(v, 0) == 1: tn = 'AF'; xs = 'AF(%s)' % xs; ys = 'AF(%s)' % ys
            self.emit('%s%s %s = (%s ? %s : %s);' % ('P ' if tn == 'float' else '', tn, nm, cond, xs, ys))
            out[v] = (nm, t)
        self.env = out

    def define(self, res, rtype, expr):
        if self.mode == 'epi':   # [3.15б finish] inlined: the epilogue is three expressions over the leaves (de-duplicated by text)
            self.tname(rtype); self.ssa[res] = (expr, rtype); return
        self.ssa[res] = ('t%d' % res, rtype)
        tn = self.tname(rtype)
        if self.mode == 'probe' and tn == 'float' and self.cls.get(res, 0) == 1: tn = 'AF'   # (an affine value: the including file's AF type)
        self.emit('%s%s t%d = %s;' % ('P ' if tn == 'float' else '', tn, res, expr))
        self.leaf_out(res)

    def v(self, oid):
        if oid in self.ssa: return self.ssa[oid][0]
        if oid in self.consts: return self.const_str(oid)
        raise Refuse('operand %d undefined' % oid)

    def vt(self, oid):
        if oid in self.ssa: return self.ssa[oid][1]
        if oid in self.consts: return self.consts[oid][0]
        raise Refuse('operand %d undefined' % oid)

    # ---- [3.15б finish 27.11] the slice: only what flows into o0.x / o1.xy (what the culling GS reads) ----
    def fn_insts(self):
        out, in_fn = [], False
        for op, a in insts(self.words):
            if op == OP['Function']:
                if in_fn: raise Refuse('second function')
                in_fn = True; continue
            if not in_fn: continue
            if op == OP['FunctionEnd']: break
            out.append((op, a))
        return out

    def role_soft(self, vid):
        try: return self.var_role(vid)
        except Refuse: return ('?',)

    def classify(self, it, defs, ac_base, regions):
        """[3.15б finish] Per SSA value: 0 = uniform (constants, uniform rows, flags from them), 1 = AFFINE in the position attribute a0
        (sums, differences, negation, products and quotients by uniform values, fma with one uniform factor), 2 = anything else (per-vertex
        and non-linear: 1 / w, compares, bit casts of a0-dependent values, gl_VertexIndex). Function variables join every value stored to them
        (flow-insensitive) and become 2 when stored under a condition that is not uniform. The kernel's epilogue starts where affine values
        meet a non-linear use: those values are its leaves."""
        cls, vcls = {}, {}
        F = OP
        def c(o):
            if o in self.consts: return 0
            return cls.get(o, 0)
        cond_of = []   # (branch index, end index, condition id)
        for (bi, end) in regions: cond_of.append((bi, end, it[bi][1][0]))
        changed = True
        while changed:
            changed = False
            for i, (op, a) in enumerate(it):
                r = None
                if op == F['Load']:
                    ptr = a[2]
                    if ptr in self.vars:
                        sc = self.vars[ptr][0]
                        if sc == SC_FUNCTION: r = vcls.get(ptr, 0)
                        else:
                            role = self.role_soft(ptr)
                            r = 2 if role[0] == 'in_vindex' else 0
                    elif ptr in ac_base:
                        b = ac_base[ptr]
                        if b in self.vars and self.vars[b][0] == SC_FUNCTION: r = vcls.get(b, 0)
                        else:
                            role = self.role_soft(b) if b in self.vars else ('?',)
                            r = 1 if role[0] == 'in_attr' and role[1] == 0 else 0 if role[0] == 'cb' else 2
                    else: r = 2
                    res = a[1]
                elif op == F['Store']:
                    ptr, val = a[0], a[1]
                    v = ac_base.get(ptr, ptr)
                    if v in self.vars and self.vars[v][0] == SC_FUNCTION:
                        k = c(val)
                        for (bi, end, cid) in cond_of:
                            if bi < i < end and c(cid) != 0: k = 2
                        if k > vcls.get(v, 0): vcls[v] = k; changed = True
                    continue
                elif op in (F['FAdd'], F['FSub']):
                    k1, k2 = c(a[2]), c(a[3]); r = 2 if 2 in (k1, k2) else max(k1, k2); res = a[1]
                    if self.types.get(a[0]) != ('float',): r = 2 if max(k1, k2) else 0
                elif op == F['FNegate']:
                    r = c(a[2]); res = a[1]
                elif op == F['FMul']:
                    k1, k2 = c(a[2]), c(a[3]); r = 2 if 2 in (k1, k2) or (k1 == 1 and k2 == 1) else max(k1, k2); res = a[1]
                elif op == F['FDiv']:
                    k1, k2 = c(a[2]), c(a[3]); r = 2 if k2 != 0 or k1 == 2 else k1; res = a[1]
                elif op == F['ExtInst'] and a[3] == 50:   # fma(x, y, z)
                    k1, k2, k3 = c(a[4]), c(a[5]), c(a[6])
                    m = 2 if 2 in (k1, k2) or (k1 == 1 and k2 == 1) else max(k1, k2)
                    r = 2 if 2 in (m, k3) else max(m, k3); res = a[1]
                elif op in (F['AccessChain'], F['Label'], F['Branch'], F['Return'], F['Variable'], F['SelectionMerge'], F['BranchConditional']):
                    continue
                else:
                    if len(a) < 2: continue
                    ins = list(a[4:]) if op == F['ExtInst'] else list(a[2:])
                    k = max([c(o) for o in ins] + [0]); r = 0 if k == 0 else 2; res = a[1]
                if r is not None and r > cls.get(res, -1):
                    if res not in cls or r > cls[res]: cls[res] = r; changed = True
        self.cls = cls; self.vcls = vcls

    def consumer_cls(self, op, a, ac_base):
        if op == OP['Store']:
            v = ac_base.get(a[0], a[0])
            if v in self.vars and self.vars[v][0] == SC_FUNCTION: return self.vcls.get(v, 0)
            return 2   # (an output)
        if op in (OP['Load'], OP['AccessChain'], OP['BranchConditional']) or len(a) < 2: return 0
        return self.cls.get(a[1], 0)

    def slice(self, it):
        """Relevant instruction indices: a backward slice from the stores of o0.x, o1.x, o1.y through SSA operands, Function variables
        (flow-insensitive: every store to a variable a relevant load reads) and the conditions of the ifs that enclose a relevant
        instruction. Everything else (motion vectors, picking ids, other outputs, gl_Position, the inputs only they read) is not emitted,
        so constructs the cull never needs (vector temporaries, storage reads, other attributes) no longer refuse the shader."""
        defs, stores_to, ac_base = {}, {}, {}
        regions = []   # (branch index, end index)
        labels = {a[0]: i for i, (op, a) in enumerate(it) if op == OP['Label']}
        pend = None
        for i, (op, a) in enumerate(it):
            if op == OP['SelectionMerge']: pend = a[0]
            elif op == OP['BranchConditional']:
                if pend is None or pend not in labels: raise Refuse('conditional branch without a selection merge')
                regions.append((i, labels[pend])); pend = None
            elif op == OP['AccessChain']: defs[a[1]] = i; ac_base[a[1]] = a[2]
            elif op == OP['Store']:
                p = a[0]; v = ac_base.get(p, p)
                stores_to.setdefault(v, []).append(i)
            elif op not in (OP['Label'], OP['Branch'], OP['Return'], OP['Variable']) and len(a) > 1:
                defs[a[1]] = i; self.rtype[a[1]] = a[0]
        seeds, pos_st = [], {}
        for i, (op, a) in enumerate(it):
            if op != OP['Store'] or a[0] not in ac_base: continue
            j = defs[a[0]]; base = it[j][1][2]; idx = list(it[j][1][3:])
            if base not in self.vars: continue
            r = self.role_soft(base)
            if r[0] == 'out_loc' and len(idx) == 1 and self.mode != 'pos':
                c = self.const_int(idx[0])
                if (r[1] == 0 and c == 0) or (r[1] == 1 and c in (0, 1)): seeds.append(i)
                elif c is None and r[1] in (0, 1): seeds.append(i)   # (a dynamic component: kept, the emitter decides)
            elif r[0] == 'out_pervertex' and len(idx) == 2 and self.const_int(idx[0]) == BI_POSITION:
                c = self.const_int(idx[1])
                if c is None: raise Refuse('gl_Position with a dynamic component')
                pos_st[c] = (i, a[1])
                if self.mode in ('full', 'pos'): seeds.append(i)
        if self.mode in ('epi', 'probe'):
            self.classify(it, defs, ac_base, regions)   # ('probe': affine values get the type AF, uniform ones stay float)
        if self.mode == 'probe':
            seeds = [defs[l] for l in self.leaves if l in defs]
        rel, rel_vars, work = set(), set(), list(seeds)
        def ops_of(op, a):
            if op == OP['Store']: return [a[0], a[1]]
            if op == OP['Load']: return [a[2]]
            if op == OP['AccessChain']: return [a[2]] + list(a[3:])
            if op == OP['ExtInst']: return list(a[4:])
            if op == OP['BranchConditional']: return [a[0]]
            return list(a[2:])
        while work:
            i = work.pop()
            if i in rel: continue
            rel.add(i)
            op, a = it[i]
            leaf = False
            for o in ops_of(op, a):
                if self.mode == 'epi' and o in defs and (self.cls.get(o) == 1 or (self.cls.get(o) == 0 and self.is_float(o) and self.consumer_cls(op, a, ac_base) == 2)):
                    # an affine value of a0, or a uniform float a per-vertex instruction uses: a leaf (the kernel computes A * a0 + b)
                    if o not in self.leaves: self.leaves.append(o)
                    continue
                if o in defs and defs[o] not in rel: work.append(defs[o])
                if o in self.vars and self.vars[o][0] == SC_FUNCTION and op in (OP['Load'], OP['AccessChain']) and o not in rel_vars:
                    rel_vars.add(o); work.extend(stores_to.get(o, []))
            if not leaf and op == OP['Load'] and a[2] in ac_base:
                b = ac_base[a[2]]
                if b in self.vars and self.vars[b][0] == SC_FUNCTION and b not in rel_vars: rel_vars.add(b); work.extend(stores_to.get(b, []))
            for (bi, end) in regions:
                if bi < i < end and bi not in rel: work.append(bi)
        self.rel_vars = rel_vars
        return rel

    def body(self):
        w = self.words; self.depth = 1
        seen_label = False
        merge_stack = []   # [merge label, false label or None, emitted]
        it = self.fn_insts()
        rel = self.slice(it)
        self.attr_used = set()
        if self.mode == 'epi':
            for n, val in enumerate(self.leaves): self.ssa[val] = ('L(%d)' % n, self.float_t())
        for idx_i, (op, a) in enumerate(it):
            if op == OP['FunctionParameter']: raise Refuse('function parameter')
            if op == OP['Label']:
                lab = a[0]
                if not seen_label: seen_label = True; continue
                # close / else
                while merge_stack and merge_stack[-1][0] == lab:
                    e = merge_stack.pop()
                    if self.flat and e[2]: self.flat_merge(e)
                    elif e[2]: self.depth -= 1; self.emit('}')
                if merge_stack and merge_stack[-1][1] == lab:
                    merge_stack[-1][1] = None
                    if self.flat and merge_stack[-1][2]:
                        e = merge_stack[-1]; e[5] = dict(self.env); self.env = dict(e[4]); self.path[-1] = '(!%s)' % e[3]
                    elif merge_stack[-1][2]: self.depth -= 1; self.emit('} else {'); self.depth += 1
                continue
            if op == OP['Variable']:
                sc, t = a[2], a[0]
                if sc != SC_FUNCTION: raise Refuse('non-function variable inside the function')
                if a[1] not in self.rel_vars or self.flat: continue
                pt = self.types[t][2]
                tn = self.tname(pt)
                self.locals.append('%s%s v%d;' % ('P ' if tn == 'float' else '', tn, a[1])); continue
            if op == OP['SelectionMerge']:
                self.pending_merge = a[0]; continue
            if op == OP['BranchConditional']:
                cond, tl, fl = a[0], a[1], a[2]
                m = getattr(self, 'pending_merge', None)
                if m is None: raise Refuse('conditional branch without a selection merge')
                self.pending_merge = None
                emit = idx_i in rel
                if emit and self.mode == 'epi': raise Refuse('a condition inside the epilogue')
                if tl == m and fl == m: emit = False
                if self.flat:   # [3.15б finish] 'probe': both sides run, the variables they set merge by a select at the merge label
                    c = ('(!%s)' if tl == m else '%s') % self.v(cond) if emit else None
                    merge_stack.append([m, fl if fl != m and tl != m else None, emit, c, dict(self.env), None])
                    if emit: self.path.append(c)
                    continue
                if emit: self.emit(('if (!(%s)) {' if tl == m else 'if (%s) {') % self.v(cond)); self.depth += 1
                merge_stack.append([m, fl if fl != m and tl != m else None, emit])   # (an empty then branch: the else part under !cond)
                continue
            if op in (OP['Branch'], OP['Return']): continue
            if idx_i not in rel: continue
            if op == OP['Branch']:
                continue   # to the merge / the next block: structure comes from the labels
            if op == OP['Return']:
                continue
            if op == OP['AccessChain']:
                self.access(a[1], a[2], list(a[3:]), self.types[a[0]][2]); continue
            if op == OP['Load']:
                ptr = a[2]
                if ptr in self.cut_vars: self.define(a[1], a[0], 'clip.' + 'xyzw'[self.cut_vars[ptr][0]]); continue
                if self.mode == 'epi' or self.flat:
                    fv = ptr if ptr in self.vars and self.vars[ptr][0] == SC_FUNCTION else None
                    if fv is None and ptr in self.lvalue and self.lvalue[ptr][0].startswith('v'): fv = int(self.lvalue[ptr][0][1:])
                    if fv is not None:
                        if fv not in self.env:
                            if self.mode == 'epi': raise Refuse('the epilogue reads variable %d before it is written' % fv)
                            self.env[fv] = (self.zero_of(a[0]), a[0])
                        self.ssa[a[1]] = self.env[fv]; self.leaf_out(a[1]); continue
                if ptr in self.lvalue: self.define(a[1], a[0], self.lvalue[ptr][0]); continue
                if ptr in self.vars:
                    sc, t = self.vars[ptr]
                    if sc == SC_FUNCTION: self.define(a[1], a[0], 'v%d' % ptr); continue
                    role = self.var_role(ptr)
                    if role[0] == 'in_vindex': self.define(a[1], a[0], 'vertex_index'); continue
                    raise Refuse('load of whole variable %s' % (role,))
                raise Refuse('load from %d' % ptr)
            if op == OP['Store']:
                ptr, val = a[0], a[1]
                if self.mode == 'epi' or self.flat:
                    fv = ptr if ptr in self.vars and self.vars[ptr][0] == SC_FUNCTION else None
                    if fv is None and ptr in self.lvalue and self.lvalue[ptr][0].startswith('v'): fv = int(self.lvalue[ptr][0][1:])
                    if fv is not None: self.env[fv] = (self.v(val), self.vt(val)); continue
                    if ptr in self.lvalue: self.outs[self.lvalue[ptr][0]] = self.v(val); continue
                if ptr in self.lvalue: self.emit('%s = %s;' % (self.lvalue[ptr][0], self.v(val))); continue
                if ptr in self.vars and self.vars[ptr][0] == SC_FUNCTION: self.emit('v%d = %s;' % (ptr, self.v(val))); continue
                raise Refuse('store to %d' % ptr)
            if op == OP['ExtInst']:
                rt, res, setid, inst = a[0], a[1], a[2], a[3]
                if self.ext.get(setid) != 'GLSL.std.450' or inst not in GLSL450: raise Refuse('ext inst %d' % inst)
                self.scalar(rt)
                self.define(res, rt, '%s(%s)' % (GLSL450[inst], ', '.join(self.v(x) for x in a[4:]))); continue
            rt, res = a[0], a[1] if len(a) > 1 else None
            if op in (OP['FAdd'], OP['IAdd']):
                self.scalar(rt); k = self.scalar(rt)
                self.define(res, rt, '(%s + %s)' % (self.v(a[2]), self.v(a[3])) if k == 'float' else 'int(uint(%s) + uint(%s))' % (self.v(a[2]), self.v(a[3])) if k == 'int' else '(%s + %s)' % (self.v(a[2]), self.v(a[3]))); continue
            if op in (OP['FSub'], OP['ISub']):
                k = self.scalar(rt)
                self.define(res, rt, '(%s - %s)' % (self.v(a[2]), self.v(a[3])) if k != 'int' else 'int(uint(%s) - uint(%s))' % (self.v(a[2]), self.v(a[3]))); continue
            if op in (OP['FMul'], OP['IMul']):
                k = self.scalar(rt)
                self.define(res, rt, '(%s * %s)' % (self.v(a[2]), self.v(a[3])) if k != 'int' else 'int(uint(%s) * uint(%s))' % (self.v(a[2]), self.v(a[3]))); continue
            if op == OP['FDiv']:
                self.scalar(rt); self.define(res, rt, '(%s / %s)' % (self.v(a[2]), self.v(a[3]))); continue
            if op in (OP['FNegate'], OP['SNegate']):
                k = self.scalar(rt)
                self.define(res, rt, '(-%s)' % self.v(a[2]) if k == 'float' else 'int(0u - uint(%s))' % self.v(a[2])); continue
            if op == OP['Bitcast']:
                src = self.scalar(self.vt(a[2])); dst = self.scalar(rt)
                f = {('float', 'int'): 'floatBitsToInt', ('float', 'uint'): 'floatBitsToUint', ('int', 'float'): 'intBitsToFloat', ('uint', 'float'): 'uintBitsToFloat',
                     ('int', 'uint'): 'uint', ('uint', 'int'): 'int'}.get((src, dst))
                if not f: raise Refuse('bitcast %s -> %s' % (src, dst))
                self.define(res, rt, '%s(%s)' % (f, self.v(a[2]))); continue
            if op in (OP['ConvertFToS'], OP['ConvertFToU'], OP['ConvertSToF'], OP['ConvertUToF']):
                self.define(res, rt, '%s(%s)' % (self.scalar(rt), self.v(a[2]))); continue
            if op == OP['ShiftLeftLogical']:
                k = self.scalar(rt); self.define(res, rt, '%s(uint(%s) << uint(%s))' % (k, self.v(a[2]), self.v(a[3]))); continue
            if op == OP['ShiftRightLogical']:
                k = self.scalar(rt); self.define(res, rt, '%s(uint(%s) >> uint(%s))' % (k, self.v(a[2]), self.v(a[3]))); continue
            if op == OP['ShiftRightArithmetic']:
                k = self.scalar(rt); self.define(res, rt, '%s(int(%s) >> uint(%s))' % (k, self.v(a[2]), self.v(a[3]))); continue
            if op in (OP['BitwiseOr'], OP['BitwiseAnd'], OP['BitwiseXor']):
                sym = {OP['BitwiseOr']: '|', OP['BitwiseAnd']: '&', OP['BitwiseXor']: '^'}[op]
                self.scalar(rt); self.define(res, rt, '(%s %s %s)' % (self.v(a[2]), sym, self.v(a[3]))); continue
            if op == OP['Not']:
                self.scalar(rt); self.define(res, rt, '(~%s)' % self.v(a[2])); continue
            if op in (OP['LogicalOr'], OP['LogicalAnd'], OP['LogicalEqual'], OP['LogicalNotEqual']):
                sym = {OP['LogicalOr']: '||', OP['LogicalAnd']: '&&', OP['LogicalEqual']: '==', OP['LogicalNotEqual']: '!='}[op]
                self.define(res, rt, '(%s %s %s)' % (self.v(a[2]), sym, self.v(a[3]))); continue
            if op == OP['LogicalNot']:
                self.define(res, rt, '(!%s)' % self.v(a[2])); continue
            if op == OP['Select']:
                self.scalar(rt); self.define(res, rt, '(%s ? %s : %s)' % (self.v(a[2]), self.v(a[3]), self.v(a[4]))); continue
            cmp = {OP['IEqual']: '==', OP['INotEqual']: '!=', OP['UGreaterThan']: '>', OP['SGreaterThan']: '>', OP['UGreaterThanEqual']: '>=', OP['SGreaterThanEqual']: '>=',
                   OP['ULessThan']: '<', OP['SLessThan']: '<', OP['ULessThanEqual']: '<=', OP['SLessThanEqual']: '<=', OP['FOrdEqual']: '==', OP['FOrdNotEqual']: '!=',
                   OP['FOrdLessThan']: '<', OP['FOrdGreaterThan']: '>', OP['FOrdLessThanEqual']: '<=', OP['FOrdGreaterThanEqual']: '>='}
            if op in cmp:
                self.define(res, rt, '(%s %s %s)' % (self.v(a[2]), cmp[op], self.v(a[3]))); continue
            if op == OP['FUnordNotEqual']:   # true if unordered or not equal
                self.define(res, rt, '(!(%s == %s))' % (self.v(a[2]), self.v(a[3]))); continue
            if op in (OP['FUnordEqual'], OP['FUnordLessThan'], OP['FUnordGreaterThan'], OP['FUnordLessThanEqual'], OP['FUnordGreaterThanEqual']):
                sym = {OP['FUnordEqual']: '==', OP['FUnordLessThan']: '<', OP['FUnordGreaterThan']: '>', OP['FUnordLessThanEqual']: '<=', OP['FUnordGreaterThanEqual']: '>='}[op]
                x, y = self.v(a[2]), self.v(a[3])
                self.define(res, rt, '(isnan(%s) || isnan(%s) || (%s %s %s))' % (x, y, x, sym, y)); continue
            if op == OP['IsNan']:
                self.define(res, rt, 'isnan(%s)' % self.v(a[2])); continue
            if op == OP['IsInf']:
                self.define(res, rt, 'isinf(%s)' % self.v(a[2])); continue
            if op == OP['BitCount']:
                self.define(res, rt, '%s(bitCount(%s))' % (self.scalar(rt), self.v(a[2]))); continue
            if op == OP['BitReverse']:
                self.define(res, rt, '%s(bitfieldReverse(%s))' % (self.scalar(rt), self.v(a[2]))); continue
            if op == OP['BitFieldUExtract']:
                self.define(res, rt, '%s(bitfieldExtract(uint(%s), int(%s), int(%s)))' % (self.scalar(rt), self.v(a[2]), self.v(a[3]), self.v(a[4]))); continue
            if op == OP['BitFieldSExtract']:
                self.define(res, rt, '%s(bitfieldExtract(int(%s), int(%s), int(%s)))' % (self.scalar(rt), self.v(a[2]), self.v(a[3]), self.v(a[4]))); continue
            if op == OP['BitFieldInsert']:
                self.define(res, rt, '%s(bitfieldInsert(uint(%s), uint(%s), int(%s), int(%s)))' % (self.scalar(rt), self.v(a[2]), self.v(a[3]), self.v(a[4]), self.v(a[5]))); continue
            if op == OP['CompositeExtract']:
                raise Refuse('composite extract (vector temporaries)')
            names = {v: k for k, v in OP.items()}
            raise Refuse('opcode %s (%d)' % (names.get(op, '?'), op))
        if merge_stack: raise Refuse('unterminated if')

    def epi_canon(self):
        """The epilogue as three expressions (o1.x, o1.y, o0.x) with the leaves L(n) and rows KE(j) renumbered in order of first
        appearance: equal texts = one kernel epilogue for several VS. Returns (text, leaf order: canonical -> this VS's leaf, row order)."""
        for o in ('o1.x', 'o1.y', 'o0.x'):
            if o not in self.outs: raise Refuse('the epilogue does not write %s' % o)
        text = '\n'.join('%s = %s;' % (o, self.outs[o]) for o in ('o1.x', 'o1.y', 'o0.x'))
        text, lorder = _renumber(text, 'L')
        text, korder = _renumber(text, 'KE')
        return text, [self.leaves[n] for n in lorder], [self.rows[j] for j in korder]

    def run(self, rows=None, leaves=None):
        """mode 'pos': the position's slice only (checks); 'full': the whole cull-relevant VS (C++ reference); 'epi': the kernel's epilogue
        (o0.x / o1.xy from the affine leaves L(n) and the epilogue rows KE(j)); 'probe': the leaves as a function of a0 (C++, the CPU
        measures each leaf's affine map), `rows` = the full VS's rows (the same K numbering), `leaves` = the epilogue's leaf ids."""
        if rows is not None: self.rows = list(rows)
        if leaves is not None: self.leaves = list(leaves)
        self.declare()
        self.body()   # [3.15б finish] inputs are checked on the slice: an attribute other than location 0 refuses only when the cull needs it
        if self.mode == 'pos':
            return None
        if self.attrs != [0]: raise Refuse('the cull reads vertex inputs %s' % self.attrs)
        k8 = self.key[:8]
        if self.mode == 'epi':
            return self.epi_canon()
        elif self.mode == 'probe':
            if rows is not None and len(self.rows) != len(rows): raise Refuse('the probe reads rows the whole VS does not')
            fn = ['void pr_%s(AV a0, AF *L, const krow_t *KR_) {' % k8]   # (K(k) reads KR_: the including file defines K as a macro over it)
        else:
            fn = ["// %s: scalar decompile of the pre-pass VS; K(k) = row k of the packet's constant block (%d rows from %s, table below)" % (self.key, len(self.rows), ' '.join(sorted(self.cbs))),
                  'void vs_%s(vec4 a0, int vertex_index, VS_OUT(vec4, pos), VS_OUT(vec4, o0), VS_OUT(vec4, o1)) {' % k8,
                  '    float psize = C(0.0); pos = vec4(0.0); o0 = vec4(0.0); o1 = vec4(0.0);']
        fn += ['    ' + l for l in self.locals]
        fn += self.out
        fn += ['}']
        return fn, sorted(self.cbs), list(self.rows)


def _renumber(text, name):
    import re
    order = []
    for m in re.finditer(r'\b%s\((\d+)\)' % name, text):
        n = int(m.group(1))
        if n not in order: order.append(n)
    out = re.sub(r'\b%s\((\d+)\)' % name, lambda m: '%s(%d)' % (name, order.index(int(m.group(1)))), text)
    return out, order


def canon(lines):
    """A function body with its temporaries renumbered in first-use order and its declarations dropped (for de-duplication)."""
    import re
    m = {}
    def r(x):
        if x.group(0) not in m: m[x.group(0)] = 'N%d' % len(m)
        return m[x.group(0)]
    body = [l for l in lines[1:] if not re.match(r'\s*(P )?(float|int|bool|uint) v\d+;$', l)]
    return re.sub(r'\b[vt]\d+\b', r, '\n'.join(body))


def main():
    """[3.15б finish 27.11] Two outputs. --glsl (the kernel's include): the de-duplicated EPILOGUES ep_<n>(clip, vertex_index, o0, o1) - what each
    VS computes for o0.x / o1.xy from its own gl_Position (out-codes, VertexIndex << 16, the screen position), with KE(j) = row j of the
    epilogue's rows - and the dispatcher ep_run(ek, ...). The kernel gets clip = A * a0 + b per vertex (A, b: the packet's affine map of the
    position, which the CPU measures at draw time by running the whole VS on probe positions in double precision). --cpp (C++ only): the whole
    VS per key (vs_<key8>, the reference of the verify mode and of the probes), its rows, the epilogue kind and the epilogue's rows as indices
    into the VS's rows."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('bundles', nargs='+'); ap.add_argument('--glsl', required=True); ap.add_argument('--cpp', required=True); ap.add_argument('--probe', required=True)
    args = ap.parse_args()
    ok, bad, fulls, probes, info, allcbs = [], [], [], [], [], set()
    eps, ep_of = [], {}   # distinct epilogue texts (canonical -> index)
    for b in args.bundles:
        key = Path(b).stem
        try:
            binds, c1b, words = read_bundle(b)
            pd = Decompiler(key, binds, words, 'pos'); pd.run()
            if pd.attrs != [0]: raise Refuse('the position reads vertex inputs %s' % pd.attrs)
            if any('vertex_index' in l for l in pd.out): raise Refuse('the position reads gl_VertexIndex')
            fn, cbs, rows = Decompiler(key, binds, words, 'full').run()
            ed = Decompiler(key, binds, words, 'epi'); etext, eleaves, erows = ed.run()
            nl = len(eleaves)
            if not nl or nl > MAX_LEAVES: raise Refuse('%d affine leaves' % nl)
            pfn, _, _ = Decompiler(key, binds, words, 'probe').run(rows=rows, leaves=eleaves)   # (L[n] in the canonical order)
            emap = [rows.index(r) for r in erows]   # (the epilogue's rows are a subset of the whole slice's)
            c = etext + '|%d' % nl
            if c not in ep_of: ep_of[c] = len(eps); eps.append((key, etext, nl))
            fulls.append(fn); probes.append(pfn); ok.append(key); allcbs |= set(cbs)
            info.append((key, rows, ep_of[c] + 1, emap, nl))
        except Refuse as e:
            bad.append((key, str(e)))
        except ValueError as e:
            bad.append((key, 'epilogue row not in the slice (%s)' % e))
    if len(eps) > 15: raise SystemExit('more than 15 epilogue kinds (Packet.flags bits 4-7)')
    head = ['// Generated by dm/host/tools/ncull_vs2glsl.py (plan 4.7 "[3.15б finish 27.11]"; docs/CSCULL_2026-11-06.md section 4), do not edit.',
            '// Pre-pass vertex shaders accepted (%d): %s' % (len(ok), ' '.join(ok)),
            '// Refused (%d): %s' % (len(bad), '; '.join('%s (%s)' % x for x in bad) or 'none'),
            '// Epilogue kinds (o0.x / o1.xy from the affine leaves): %d, first of each: %s' % (len(eps), ' '.join(e[0] for e in eps))]
    g = head + ['#ifndef CSCULL_CPP', '#define C(x) (x)', '#define VS_OUT(t, n) out t n', '#define P precise', '#endif']
    for n, (key, etext, nl) in enumerate(eps):
        g += ["// epilogue %d (first seen in %s): %d affine leaves L(i) = dot(row i, a0) + row %d + i / 4 [i %% 4]; KE(j) = row %d + j" % (n + 1, key, nl, nl, nl + (nl + 3) // 4),
              'void ep_%d(vec4 a0, int vertex_index, VS_OUT(vec4, o0), VS_OUT(vec4, o1)) {' % (n + 1), '    o0 = vec4(0.0); o1 = vec4(0.0);']
        body = etext.replace('L(', 'LF(%d, ' % nl).replace('KE(', 'KF(%d, ' % (nl + (nl + 3) // 4))
        for k, line in enumerate(body.split('\n')):
            o, e = line.split(' = ', 1)
            g += ['    P float r%d = %s' % (k, e), '    %s = r%d;' % (o, k)]
        g += ['}']
    g += ['', '// ek: 1-based epilogue kind; 0 = identity (the kernel never calls this for it)',
          'void ep_run(int ek, vec4 clip, int vertex_index, VS_OUT(vec4, o0), VS_OUT(vec4, o1)) {']
    for n in range(len(eps)):
        g.append('    %sif (ek == %d) { ep_%d(clip, vertex_index, o0, o1); return; }' % ('' if n == 0 else 'else ', n + 1, n + 1))
    g += ['    o0 = vec4(0.0); o1 = vec4(0.0);', '}', '// leaves of an epilogue kind (the constant block: that many coefficient rows, then ceil(n / 4) offset rows, then KE)',
          'int ep_nleaves(int ek) {'] + ['    if (ek == %d) return %d;' % (n + 1, e[2]) for n, e in enumerate(eps)] + ['    return 0;', '}']
    Path(args.glsl).write_text('\n'.join(g) + '\n', encoding='utf-8', newline='\n')
    c = head + ['// C++ only (hle_etr_vkn_ncull_ref.cpp includes it inside its namespace, after the shim): the whole VS of every accepted key',
                '// (the reference of the verify mode and of the host tests), the tables.']
    for fn in fulls: c += fn
    c += ['', 'void vs_run(int kind, vec4 a0, int vertex_index, VS_OUT(vec4, pos), VS_OUT(vec4, o0), VS_OUT(vec4, o1)) {']
    for i, k in enumerate(ok):
        c.append('    %sif (kind == %d) { vs_%s(a0, vertex_index, pos, o0, o1); return; }' % ('' if i == 0 else 'else ', i + 1, k[:8]))
    c += ['    pos = vec4(0.0); o0 = vec4(0.0); o1 = vec4(0.0);', '}']
    pr = head + ['// C++ only (hle_etr_vkn_ncull_ref.cpp includes it twice: float and double): the leaves L[i] of every accepted key as a function of a0',
                 '// (K(k) = the whole VS\'s rows); the CPU measures their affine maps from probe positions.']
    for fn in probes: pr += fn
    pr += ['', 'void pr_run(int kind, AV a0, AF *L, const krow_t *KR_) {']
    for i, k in enumerate(ok):
        pr.append('    %sif (kind == %d) { pr_%s(a0, L, KR_); return; }' % ('' if i == 0 else 'else ', i + 1, k[:8]))
    pr += ['}']
    Path(args.probe).write_text('\n'.join(pr) + '\n', encoding='utf-8', newline='\n')
    c += ['#ifndef CSCULL_VS_TABLES_DONE', '#define CSCULL_VS_TABLES_DONE']
    for key, rows, ek, emap, nl in info:
        c.append('static const unsigned short vs_rows_%s[%d][2] = {%s};' % (key[:8], len(rows), ', '.join('{%d, %d}' % r for r in rows)))
        c.append('static const unsigned char vs_erows_%s[%d] = {%s};' % (key[:8], max(len(emap), 1), ', '.join(str(x) for x in emap) or '0'))
    c += ['struct VsInfo { const char *key; const unsigned short (*rows)[2]; int nrows; int ek; const unsigned char *erows; int nerows; int nleaves; };',
          'static const VsInfo vs_info[] = {%s};' % ', '.join('{"%s", vs_rows_%s, %d, %d, vs_erows_%s, %d, %d}' % (k, k[:8], len(r), ek, k[:8], len(em), nl) for k, r, ek, em, nl in info),
          'enum { vs_kinds = %d, vs_max_rows = %d, vs_max_erows = %d, ep_kinds = %d, vs_max_leaves = %d };' % (len(ok), max([len(e[1]) for e in info] + [1]), max([len(e[3]) for e in info] + [1]), len(eps), max([e[4] for e in info] + [1])),
          '#endif']
    Path(args.cpp).write_text('\n'.join(c) + '\n', encoding='utf-8', newline='\n')
    print('accepted', ok); print('refused', bad); print('epilogue kinds', len(eps), [(e[0], e[2]) for e in eps]); print('uniform blocks', sorted(allcbs))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
