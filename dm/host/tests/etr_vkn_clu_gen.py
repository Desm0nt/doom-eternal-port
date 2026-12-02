# [ETERNAL route B, roadmap 5.6 2.12] Builds dm/host/hle_etr_vkn_clu_bin.inc from hle_etr_vkn_clu_bin.comp:
#   glslangValidator -V (Vulkan 1.0) -> spirv-opt -O -> every float operation decorated NoContraction (as the translator decorates the
#   game's module: no fma contraction by the driver, the same roundings) -> spirv-opt --strip-debug -> spirv-val -> C words.
# Run from the tree root: python -I dm/host/tests/etr_vkn_clu_gen.py [--sdk <Vulkan SDK Bin dir>] [--out-spv <file>]
import os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.dirname(HERE)
SRC = os.path.join(HOST, 'hle_etr_vkn_clu_bin.comp')
INC = os.path.join(HOST, 'hle_etr_vkn_clu_bin.inc')
FLOAT_OPS = {127, 129, 131, 133, 136, 141, 142, 143, 148}   # FNegate FAdd FSub FMul FDiv FRem VectorTimesScalar MatrixTimesScalar Dot


def tool(sdk, name):
    p = os.path.join(sdk, name + ('.exe' if os.name == 'nt' else ''))
    return p if os.path.exists(p) else name


def nocontract(words):
    """Insert OpDecorate <id> NoContraction for the result of every float arithmetic operation (before the first type / constant)."""
    ids, i, first_type = [], 5, None
    decorated = set()
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        if op == 71 and n >= 3 and words[i + 2] == 42: decorated.add(words[i + 1])
        if first_type is None and 19 <= op <= 39: first_type = i   # OpTypeVoid..OpTypeForwardPointer: annotations end before
        if op in FLOAT_OPS: ids.append(words[i + 2])
        i += n
    new = [w for x in ids if x not in decorated for w in ((3 << 16) | 71, x, 42)]
    return words[:first_type] + new + words[first_type:], len(new) // 3


def main():
    sdk = ''
    out_spv = None
    a = sys.argv[1:]
    while a:
        if a[0] == '--sdk': sdk = a[1]; a = a[2:]
        elif a[0] == '--out-spv': out_spv = a[1]; a = a[2:]
        else: sys.exit('usage: etr_vkn_clu_gen.py [--sdk DIR] [--out-spv FILE]')
    with tempfile.TemporaryDirectory() as td:
        s0, s1, s2, s3 = (os.path.join(td, n) for n in ('a.spv', 'b.spv', 'c.spv', 'd.spv'))
        subprocess.run([tool(sdk, 'glslangValidator'), '-V', '--target-env', 'vulkan1.0', SRC, '-o', s0], check=True, stdout=subprocess.DEVNULL)
        subprocess.run([tool(sdk, 'spirv-opt'), '-O', '--target-env=vulkan1.0', s0, '-o', s1], check=True)
        b = open(s1, 'rb').read()
        w = list(struct.unpack('<%dI' % (len(b) // 4), b))
        w, n = nocontract(w)
        open(s2, 'wb').write(struct.pack('<%dI' % len(w), *w))
        subprocess.run([tool(sdk, 'spirv-opt'), '--strip-debug', '--target-env=vulkan1.0', s2, '-o', s3], check=True)
        subprocess.run([tool(sdk, 'spirv-val'), '--target-env', 'vulkan1.0', s3], check=True)
        b = open(s3, 'rb').read()
        if out_spv: open(out_spv, 'wb').write(b)
    w = struct.unpack('<%dI' % (len(b) // 4), b)
    with open(INC, 'w', newline='\n') as f:
        f.write('// [ETERNAL route B, roadmap 5.6 2.12] GENERATED from hle_etr_vkn_clu_bin.comp by dm/host/tests/etr_vkn_clu_gen.py: glslangValidator -V\n'
                '// --target-env vulkan1.0, spirv-opt -O, NoContraction on %d float operations, spirv-opt --strip-debug (%d words). Do not edit by hand.\n' % (n, len(w)))
        for i in range(0, len(w), 8):
            f.write('    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',\n')
    print('%s: %d words, NoContraction on %d float operations' % (INC, len(w), n))


if __name__ == '__main__':
    main()
