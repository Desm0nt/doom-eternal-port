"""[ETERNAL route B] Package 2.2: the expectation table of the state-word decode, generated from the RE table
work/re-native/glstate_bits.tsv (what RB_GL_State 0x32899d4 does, read in the image) - NOT from vkn_pso.c. The host test
(vkn_pso_test.c) decodes every value of every field with vkn_pso.c and compares with these rows: NVN value (what the original
passes to NVN) and the Vulkan value the NVN name stands for.

Usage: python gen_pso_expect.py [path/to/glstate_bits.tsv] > vkn_pso_expect.h   (default: the port's work/re-native copy)
The generated header is checked in; re-run when the TSV changes (the test prints the TSV's row count it was made from).
"""
import re, sys
from pathlib import Path

tsv = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[5] / 'work' / 're-native' / 'glstate_bits.tsv'
rows = [l.rstrip('\n').split('\t') for l in tsv.read_text(encoding='utf-8').splitlines()[1:] if l.strip()]

FACTOR = {'ZERO': 'ZERO', 'ONE': 'ONE', 'SRC_COLOR': 'SRC_COLOR', '1-SRC_COLOR': 'ONE_MINUS_SRC_COLOR', 'DST_COLOR': 'DST_COLOR',
          '1-DST_COLOR': 'ONE_MINUS_DST_COLOR', 'SRC_ALPHA': 'SRC_ALPHA', '1-SRC_ALPHA': 'ONE_MINUS_SRC_ALPHA', 'DST_ALPHA': 'DST_ALPHA',
          '1-DST_ALPHA': 'ONE_MINUS_DST_ALPHA'}
OP = {'ADD': 'ADD', 'SUBTRACT': 'SUBTRACT', 'REVERSE_SUBTRACT': 'REVERSE_SUBTRACT', 'MIN': 'MIN', 'MAX': 'MAX'}
CMP = {'NEVER': 'NEVER', 'LESS': 'LESS', 'EQUAL': 'EQUAL', 'LEQUAL': 'LESS_OR_EQUAL', 'GREATER': 'GREATER', 'NOTEQUAL': 'NOT_EQUAL',
       'GEQUAL': 'GREATER_OR_EQUAL', 'ALWAYS': 'ALWAYS'}
SOP = {'KEEP': 'KEEP', 'ZERO': 'ZERO', 'REPLACE': 'REPLACE', 'INCR': 'INCREMENT_AND_CLAMP', 'DECR': 'DECREMENT_AND_CLAMP', 'INVERT': 'INVERT',
       'INCR_WRAP': 'INCREMENT_AND_WRAP', 'DECR_WRAP': 'DECREMENT_AND_WRAP'}

def family(field):
    if 'factor' in field: return 'VK_BLEND_FACTOR_', FACTOR
    if 'equation' in field: return 'VK_BLEND_OP_', OP
    if 'func' in field: return 'VK_COMPARE_OP_', CMP
    if ' op' in field: return 'VK_STENCIL_OP_', SOP
    raise SystemExit(f'no Vulkan family for {field!r}')

enums, bits, raws, masks, notgpu = [], [], [], [], []
prev_names = ''
for r in rows:
    span, field, dec = r[0], r[1], r[2]
    em = re.search(r'\(word & (0x[0-9a-f]+)\) != 0', dec)
    if em:   # enable rules over several bit groups (stencil test enable, blend enable)
        masks.append((field, int(em.group(1), 16))); continue
    m = re.fullmatch(r'(\d+)(?:-(\d+))?', span)
    lo = int(m.group(1)); hi = int(m.group(2) or m.group(1)); width = hi - lo + 1
    tm = re.search(r'table (0x[0-9a-f]+) = \[([\d,]+)\] \(([^)]*)\)', dec)
    vm = re.search(r'value\+1 \(([^)]*)\)', dec)
    if dec == 'value+1' and enums and enums[-1][5] == 'value+1':   # "value+1" alone: the names of the row above (stencil ops)
        vm = re.search(r'value\+1 \(([^)]*)\)', 'value+1 (' + prev_names + ')')
    em = re.search(r'\(word & (0x[0-9a-f]+)\) != 0', dec)
    if field.startswith('(not read') or ('not read by RB_GL_State' in dec and 'alpha' not in field):
        notgpu.append((lo, hi)); continue
    if 'alpha-to-coverage' in field:
        notgpu.append((lo, hi)); continue   # (bit 17: no GPU state on Switch; a pipeline field only with MSAA)
    if em:
        masks.append((field, int(em.group(1), 16))); continue
    if tm or vm:
        names = (tm.group(3) if tm else vm.group(1)).split(','); prev_names = ','.join(names)
        nvn = [int(x) for x in tm.group(2).split(',')] if tm else [i + 1 for i in range(len(names))]
        pre, fam = family(field)
        vk = [pre + fam[n.strip()] for n in names]
        assert len(nvn) == len(vk) == 1 << width, (field, nvn, vk)
        enums.append((field, lo, width, nvn, vk, tm.group(1) if tm else 'value+1')); continue
    if dec.startswith('raw'):
        raws.append((field, lo, width)); continue
    if width == 1:   # single bits: "set -> X(0)" / "set -> N ... else M" / cull
        sm = re.search(r'set -> \w+\((\d)\)', dec)            # DepthWriteEnable(0) / DepthTestEnable(0)
        em2 = re.search(r'set -> \w+ (\d) \(\w+\) else (\d)', dec)   # PolygonMode 1 (LINE) else 2 / FrontFace 0 (CW) else 1
        cm = re.search(r'set -> CullFace (\d)', dec)
        fm = re.search(r'set \(and bit(\d+) clear\) -> (\d); neither -> (\d)', dec)
        if sm: bits.append((field, lo, int(sm.group(1)), 1 - int(sm.group(1)), -1, -1))
        elif em2: bits.append((field, lo, int(em2.group(1)), int(em2.group(2)), -1, -1))
        elif cm: bits.append((field, lo, int(cm.group(1)), -1, -1, -1))   # set -> 0 (none) whatever bit 16 says
        elif fm: bits.append((field, lo, int(fm.group(2)), int(fm.group(3)), int(fm.group(1)), -1))
        elif dec.startswith('set -> r=0'): bits.append((field, lo, 0, 1, -1, -1))
        elif dec.startswith('set and (factor'): bits.append((field, lo, -2, 0, -1, -1))   # polygon offset: needs the values (separate test)
        elif dec == '' and r[3] == '"': bits.append((field, lo, 0, 1, -1, -1))           # green / blue / alpha write OFF ("same as above")
        else: raise SystemExit(f'unparsed single bit {lo}: {dec!r}')
        continue
    raise SystemExit(f'unparsed row {span} {field!r}: {dec!r}')

o = []
o.append(f'// GENERATED by gen_pso_expect.py from {tsv.name} ({len(rows)} rows). Do not edit: re-run the script.')
o.append('#ifndef VKN_PSO_EXPECT_H\n#define VKN_PSO_EXPECT_H\n#include <stdint.h>\n#include <vulkan/vulkan.h>')
o.append(f'enum {{ PSO_EXP_TSV_ROWS = {len(rows)} }};')
o.append('typedef struct { const char *field; int lo, width; int nvn[8]; int vk[8]; const char *src; } pso_exp_enum;')
o.append('static const pso_exp_enum k_exp_enum[] = {')
for f, lo, w, nvn, vk, src in enums:
    o.append(f'    {{"{f}", {lo}, {w}, {{{", ".join(map(str, nvn))}}}, {{{", ".join(vk)}}}, "{src}"}},')
o.append('};')
o.append('// single bits: NVN value when set / when clear (-1: depends on another bit, `other`; -2: needs more than the word)')
o.append('typedef struct { const char *field; int bit, nvn_set, nvn_clear, other; } pso_exp_bit;')
o.append('static const pso_exp_bit k_exp_bit[] = {')
for f, lo, s, c, oth, _ in bits:
    o.append(f'    {{"{f}", {lo}, {s}, {c}, {oth}}},')
o.append('};')
o.append('typedef struct { const char *field; int lo, width; } pso_exp_raw;')
o.append('static const pso_exp_raw k_exp_raw[] = {' + ', '.join(f'{{"{f}", {lo}, {w}}}' for f, lo, w in raws) + '};')
o.append('typedef struct { const char *field; uint64_t mask; } pso_exp_mask;')
o.append('static const pso_exp_mask k_exp_mask[] = {' + ', '.join(f'{{"{f}", {m:#x}ull}}' for f, m in masks) + '};')
o.append('// bits no pipeline depends on (not GPU state, or alpha to coverage without MSAA)')
o.append('static const int k_exp_not_gpu[][2] = {' + ', '.join(f'{{{a}, {b}}}' for a, b in notgpu) + '};')
o.append('#endif')
print('\n'.join(o))
