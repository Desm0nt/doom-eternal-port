"""[ETERNAL route B 3.15б] Rebuild dm/host/hle_etr_vkn_ncull_comp.inc from hle_etr_vkn_ncull.comp (+ hle_etr_vkn_ncull_vs.glsl).

    python -I dm/host/tools/ncull_build_spv.py [--out-spv file.spv]

glslc --target-env=vulkan1.1 -fshader-stage=compute -O (NDK r29 shader-tools), then spirv-val --target-env vulkan1.1. The kernel must not
declare the Int64 capability (stock Adreno / Mali drivers without shaderInt64): checked here. NDK=<path> overrides the NDK.
"""
import argparse, os, pathlib, struct, subprocess, sys

HOST = pathlib.Path(__file__).resolve().parent.parent
NDK = pathlib.Path(os.environ.get('NDK') or os.environ.get('ANDROID_NDK_HOME', 'android-ndk-r29'))
TOOLS = NDK / 'shader-tools' / 'windows-x86_64'

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--out-spv'); a = ap.parse_args()
    if True:   # (no system temp directory: the module goes next to the source unless --out-spv names a file)
        spv = pathlib.Path(a.out_spv).resolve() if a.out_spv else HOST / 'hle_etr_vkn_ncull.spv.tmp'
        subprocess.run([str(TOOLS / 'glslc.exe'), '--target-env=vulkan1.1', '-fshader-stage=compute', '-O', str(HOST / 'hle_etr_vkn_ncull.comp'), '-o', str(spv)],
                       check=True, cwd=str(HOST))
        subprocess.run([str(TOOLS / 'spirv-val.exe'), '--target-env', 'vulkan1.1', str(spv)], check=True)
        dis = subprocess.run([str(TOOLS / 'spirv-dis.exe'), str(spv)], check=True, capture_output=True, text=True).stdout
        caps = sorted({l.split()[1] for l in dis.splitlines() if l.strip().startswith('OpCapability')})
        if 'Int64' in caps:
            sys.exit('the kernel declares Int64: it must run without shaderInt64')
        b = spv.read_bytes()
        if not a.out_spv: spv.unlink()
    w = struct.unpack('<%dI' % (len(b) // 4), b)
    lines = ['// [ETERNAL route B 3.15б] GENERATED from hle_etr_vkn_ncull.comp + hle_etr_vkn_ncull_vs.glsl by dm/host/tools/ncull_build_spv.py:',
             '// glslc --target-env=vulkan1.1 -fshader-stage=compute -O (NDK r29 shader-tools), spirv-val passes, no Int64 (%d words; capabilities %s).'
             % (len(w), ' '.join(caps)), '// Do not edit by hand.']
    for i in range(0, len(w), 8):
        lines.append('    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',')
    (HOST / 'hle_etr_vkn_ncull_comp.inc').write_text('\n'.join(lines) + '\n', newline='\n')
    print('%d words, capabilities: %s' % (len(w), ' '.join(caps)))

if __name__ == '__main__':
    main()
