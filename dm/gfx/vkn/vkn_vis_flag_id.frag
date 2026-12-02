#version 450
// [ETERNAL route B 5.20 V0 1.12] vkn_vis.c, scheme "в" writers of DM_VK_NATIVE_VISBUF=3 (the visibility-buffer study, step V0 (г)): the
// writer of vkn_vis_flag.frag / _chk / _one (STAMP 0: the bracket's stamp from the ring entry, binding 1) or of vkn_vis_flag_pc.frag
// (STAMP 1: push constants bytes 16..19; STAMP 2: pushed and checked against the ring) with ONE more output: colour location 0 (the
// R32UI id target the pre-pass pass gets at VISBUF=3) = stamp << 18 | primitive id & 0x3ffff - what a visibility buffer would store
// (14 bits of the draw, 18 of the triangle). Nobody reads it: the run measures what writing it costs. gl_PrimitiveID needs the device's
// geometryShader (vkn_vis_v_module_kind refuses the kind without it). KIND 0 every fragment stores the flag, 1 only when it differs,
// 2 one store a subgroup - as the writers without the id.
#if KIND == 2
#extension GL_KHR_shader_subgroup_ballot : require
#endif
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
#if KIND == 1 || STAMP == 2
layout(set = 0, binding = 0, std430) buffer F { uint f[]; };
#else
layout(set = 0, binding = 0, std430) writeonly buffer F { uint f[]; };
#endif
#if STAMP != 1
layout(set = 0, binding = 1) uniform S { uint ring_stamp; };
#endif
#if STAMP != 0
layout(push_constant) uniform P { layout(offset = 16) uint stamp; } pc;
#endif
layout(location = 0) out uint o_id;
void main() {
#if STAMP == 0
    const uint stamp = ring_stamp;
#else
    const uint stamp = pc.stamp;
#endif
#if STAMP == 2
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
    o_id = (stamp & 0x7fffu) << 17 | (uint(gl_PrimitiveID) & 0x1ffffu);   // [5.20 V1 2.12] 15 bits of the stamp (the flag ring's index), 17 of the triangle
}
