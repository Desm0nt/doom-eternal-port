#!/bin/bash
# [ETERNAL route B, 3.13] Regenerates fixtures.inc from the *.comp here (Git Bash): glslangValidator -V --target-env vulkan1.1 (no
# optimisation: function variables and pointer parameters as the translator writes them), spirv-opt --strip-debug.
set -e
cd "$(dirname "$0")"; SDK=${SDK:-${VULKAN_SDK_BIN:?set SDK to the Bin folder of the Vulkan SDK 1.4.363.1}}
{ echo "// [ETERNAL route B, 3.13] GENERATED from dm/host/tests/sh/*.comp by gen.sh: glslangValidator -V --target-env vulkan1.1, spirv-opt --strip-debug."
  echo "// Fixtures of etr_vkn_sh_test.cpp. Do not edit by hand."
  for f in bfly bflyvar atom flow; do
    $SDK/glslangValidator.exe -V --target-env vulkan1.1 -S comp -o $f.tmp.spv $f.comp > /dev/null
    $SDK/spirv-opt.exe --strip-debug $f.tmp.spv -o $f.spv; rm -f $f.tmp.spv
    python -c "import struct,sys; b=open('$f.spv','rb').read(); w=struct.unpack('<%dI'%(len(b)//4),b); print('static const uint32_t k_sh_$f[%d] = {'%len(w)); [print('    '+', '.join('0x%08x'%x for x in w[i:i+8])+',') for i in range(0,len(w),8)]; print('};')"
    rm -f $f.spv
  done; } > fixtures.inc
echo "fixtures.inc: $(grep -c 'static const' fixtures.inc) fixtures"
