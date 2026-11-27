#version 450
// [ETERNAL route B 3.6б] hle_etr_vkn_merge.c: the "в" writer fragment shader (vkn_vis_flag.frag) of a MERGED run of pre-pass draws: the
// bracket's stamp comes from the draw's record (x of the flat input the vertex stage forwards: record vector 1), not from the stamp ring
// entry at the draw's dynamic offset. Location and set are patched at module creation. KIND 0 store, 1 check, 2 one store a subgroup.
#if KIND == 2
#extension GL_KHR_shader_subgroup_ballot : require
#endif
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
#if KIND == 1
layout(set = 0, binding = 0, std430) buffer F { uint f[]; };
#else
layout(set = 0, binding = 0, std430) writeonly buffer F { uint f[]; };
#endif
layout(location = 0) flat in uvec4 m;
void main() {
    const uint stamp = m.x;
#if KIND == 0
    f[stamp & ring_mask] = stamp;
#elif KIND == 1
    const uint i = stamp & ring_mask; if (f[i] != stamp) f[i] = stamp;
#else
    const bool live = !gl_HelperInvocation;
    const uvec4 b = subgroupBallot(live);
    if (live && gl_SubgroupInvocationID == subgroupBallotFindLSB(b)) f[stamp & ring_mask] = stamp;
#endif
}
