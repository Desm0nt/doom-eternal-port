#!/bin/bash
# [ETERNAL route B, 4.3 28.11] Regenerates fixtures.inc from the *.frag / *.vert here (Git Bash): glslangValidator -V --target-env vulkan1.1
# (no optimisation: function variables and access chains as the translator writes them), spirv-opt --strip-debug.
set -e
cd "$(dirname "$0")"; SDK=${SDK:-${VULKAN_SDK_BIN:?set SDK to the Bin folder of the Vulkan SDK 1.4.363.1}}
{ echo "// [ETERNAL route B, 4.3] GENERATED from dm/host/tests/post/*.frag, *.vert by gen.sh: glslangValidator -V --target-env vulkan1.1, spirv-opt --strip-debug."
  echo "// Fixtures of etr_vkn_post_spv_test.c. Do not edit by hand."
  for f in down.frag nofc.frag fcload.frag n_discard.frag n_varying.frag n_depth.frag n_implicit.frag n_fcz.frag n_fcw.frag n_two.frag n_deriv.frag pass.vert pass2.vert n_scale.vert n_swap.vert n_vary.vert n_branch.vert n_w1.vert n_index.vert; do
    n=${f%.*}; s=${f##*.}
    $SDK/glslangValidator.exe -V --target-env vulkan1.1 -S $s -o $n.tmp.spv $f > /dev/null
    $SDK/spirv-opt.exe --strip-debug $n.tmp.spv -o $n.spv; rm -f $n.tmp.spv
    python -c "import struct,sys; b=open('$n.spv','rb').read(); w=struct.unpack('<%dI'%(len(b)//4),b); print('static const uint32_t k_post_${n}_$s[%d] = {'%len(w)); [print('    '+', '.join('0x%08x'%x for x in w[i:i+8])+',') for i in range(0,len(w),8)]; print('};')"
    rm -f $n.spv
  done; } > fixtures.inc
echo "fixtures.inc: $(grep -c 'static const' fixtures.inc) fixtures"
