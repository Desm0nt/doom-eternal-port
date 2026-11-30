#version 450
// [ETERNAL route B 5.13 30.11] vkn_vis.c, scheme "в" writer with the bracket's stamp in PUSH CONSTANTS (DM_VK_NATIVE_VIS_WPC, roadmap
// 5.13): bytes 16..19 of the draw layout's push range (VS | FS, 0..31; a writer program has no fragment stage of its own, so the FS half
// is free). The writer's set (binding 0 the flag, binding 1 the stamp ring entry) stays the 2.6 layout: at WPC=1 it is bound once with
// dynamic offset 0 and kept while the program set's layout does not change; the shader never reads binding 1 then.
// KIND 0 every fragment stores (vkn_vis_flag.frag), 1 stores only when the flag does not hold the stamp yet (vkn_vis_flag_chk.frag),
// 2 one store a subgroup (vkn_vis_flag_one.frag). VERIFY 1 (WPC=2): the set is bound per bracket as before (binding 1 = the ring entry);
// the flag is written with the PUSHED stamp, and a fragment whose pushed stamp differs from the ring's counts a mismatch into word
// ring_mask + 1 (and keeps the pair in + 2 / + 3): 0 mismatches = the push carries exactly what the old path bound.
#if KIND == 2
#extension GL_KHR_shader_subgroup_ballot : require
#endif
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
#if KIND == 1 || VERIFY
layout(set = 0, binding = 0, std430) buffer F { uint f[]; };
#else
layout(set = 0, binding = 0, std430) writeonly buffer F { uint f[]; };
#endif
#if VERIFY
layout(set = 0, binding = 1) uniform S { uint ring_stamp; };
#endif
layout(push_constant) uniform P { layout(offset = 16) uint stamp; } pc;
void main() {
    const uint stamp = pc.stamp;
#if VERIFY
    if (stamp != ring_stamp && !gl_HelperInvocation) { atomicAdd(f[ring_mask + 1u], 1u); f[ring_mask + 2u] = stamp; f[ring_mask + 3u] = ring_stamp; }
#endif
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
