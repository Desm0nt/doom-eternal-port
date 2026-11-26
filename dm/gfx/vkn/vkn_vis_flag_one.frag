#version 450
#extension GL_KHR_shader_subgroup_ballot : require
// [ETERNAL route B 3.5] vkn_vis.c, scheme "в" writer kind 2 (DM_VK_NATIVE_VIS_W=2): one store per subgroup - the lowest lane that is not a
// helper invocation stores (a helper's store is discarded, so subgroupElect alone could lose the flag). Needs subgroup ballot in the
// fragment stage (vkn_vis_init: VkPhysicalDeviceSubgroupProperties); the same set layout as vkn_vis_flag.frag.
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
layout(set = 0, binding = 0, std430) writeonly buffer F { uint f[]; };
layout(set = 0, binding = 1) uniform S { uint stamp; };
void main() {
    const bool live = !gl_HelperInvocation;
    const uvec4 b = subgroupBallot(live);
    if (live && gl_SubgroupInvocationID == subgroupBallotFindLSB(b)) f[stamp & ring_mask] = stamp;
}
